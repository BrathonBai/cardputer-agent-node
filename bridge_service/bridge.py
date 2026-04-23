#!/usr/bin/env python3
"""
Cardputer Agent Bridge Service v2
Bridge: Cardputer ↔ OpenClaw

核心改动 v2：
  - TTS 返回 MP3 → 用 ffmpeg 转 PCM → 发给 Cardputer（省掉设备端 MP3 解码）
  - 简化协议：设备只收 PCM 二进制帧，无需 base64

职责:
  1. 接收 Cardputer 的 PCM 音频流 (TCP)
  2. Whisper API 转写
  3. sessions_send → host agent
  4. host agent reply → TTS → push to device
"""

import asyncio
import base64
import json
import os
import platform
import uuid
import logging
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

import websockets
import aiohttp
from fastapi import FastAPI, HTTPException, Query, Request, Response
import uvicorn

# --- 配置 ---
BRIDGE_TCP_PORT = 8766
BRIDGE_HTTP_PORT = 8767

OPENCLAW_CONFIG_PATH = Path(
    os.environ.get("OPENCLAW_CONFIG_PATH", str(Path.home() / ".openclaw" / "openclaw.json"))
)
OPENCLAW_CLI = shutil.which("openclaw")
GATEWAY_CALL_TIMEOUT_MS = 90000
SESSION_KEY = os.environ.get("OPENCLAW_SESSION_KEY", "cardputer").strip() or "cardputer"

OPENAI_API_KEY = os.environ.get("OPENAI_API_KEY", "")
WHISPER_MODEL = "gpt-4o-mini-transcribe"
TTS_MODEL = "tts-1"
TTS_VOICE = "alloy"
LOCAL_WHISPER_CLI = shutil.which("whisper")
LOCAL_WHISPER_MODEL = os.environ.get("LOCAL_WHISPER_MODEL", "large-v3-turbo").strip() or "large-v3-turbo"
LOCAL_WHISPER_LANGUAGE = os.environ.get("LOCAL_WHISPER_LANGUAGE", "zh").strip() or "zh"
LOCAL_WHISPER_INITIAL_PROMPT = os.environ.get(
    "LOCAL_WHISPER_INITIAL_PROMPT",
    "以下是中文口语对话，请逐字转写，不要脑补字幕、歌词、片尾或人名名单。",
).strip()
OPENCLAW_AUDIO_MODEL = os.environ.get("OPENCLAW_AUDIO_MODEL", "").strip()
OPENCLAW_AUDIO_CAPABILITY_AVAILABLE: bool | None = None if OPENCLAW_CLI else False
DASHSCOPE_API_KEY = (
    os.environ.get("DASHSCOPE_API_KEY", "").strip()
    or os.environ.get("ALIYUN_DASHSCOPE_API_KEY", "").strip()
)
DASHSCOPE_WORKSPACE = (
    os.environ.get("DASHSCOPE_WORKSPACE", "").strip()
    or os.environ.get("ALIYUN_DASHSCOPE_WORKSPACE", "").strip()
)
ALIYUN_ASR_MODEL = os.environ.get("ALIYUN_ASR_MODEL", "fun-asr-realtime").strip() or "fun-asr-realtime"
ALIYUN_ASR_WS_URL = (
    os.environ.get("ALIYUN_ASR_WS_URL", "wss://dashscope.aliyuncs.com/api-ws/v1/inference").strip()
    or "wss://dashscope.aliyuncs.com/api-ws/v1/inference"
)
ALIYUN_ASR_SAMPLE_RATE = int(os.environ.get("ALIYUN_ASR_SAMPLE_RATE", "16000"))
ALIYUN_ASR_CHUNK_BYTES = int(os.environ.get("ALIYUN_ASR_CHUNK_BYTES", "4096"))
LATEST_SENSOR_STATE: dict[str, dict] = {}
ACTIVE_CARDPUTER_WRITER: asyncio.StreamWriter | None = None
ACTIVE_CARDPUTER_ADDR: str | None = None
PENDING_SENSOR_REQUESTS: dict[str, asyncio.Future] = {}

logging.basicConfig(level=logging.INFO)
logger = logging.getLogger("bridge")

def load_openclaw_gateway_settings() -> tuple[str, str, str | None]:
    gateway_url = os.environ.get("OPENCLAW_GATEWAY_URL", "").strip()
    gateway_token = os.environ.get("OPENCLAW_GATEWAY_TOKEN", "").strip()
    config_path_str: str | None = str(OPENCLAW_CONFIG_PATH) if OPENCLAW_CONFIG_PATH.exists() else None

    if OPENCLAW_CONFIG_PATH.exists():
        try:
            cfg = json.loads(OPENCLAW_CONFIG_PATH.read_text(encoding="utf-8"))
            gateway_cfg = cfg.get("gateway", {})

            if not gateway_url:
                remote_url = gateway_cfg.get("remote", {}).get("url", "")
                port = gateway_cfg.get("port", 18789)
                gateway_url = str(remote_url).strip() or f"ws://127.0.0.1:{port}"

            if not gateway_token:
                auth_cfg = gateway_cfg.get("auth", {})
                gateway_token = str(auth_cfg.get("token", "")).strip()
        except Exception as exc:
            logger.warning("Failed to read OpenClaw config %s: %s", OPENCLAW_CONFIG_PATH, exc)

    if not gateway_url:
        gateway_url = "ws://127.0.0.1:18789"

    return gateway_url, gateway_token, config_path_str


GATEWAY_URL, GATEWAY_TOKEN, OPENCLAW_CONFIG_PATH_STR = load_openclaw_gateway_settings()
GATEWAY_TRANSPORT = "cli" if OPENCLAW_CLI else "websocket"
DEFAULT_LOOPBACK_GATEWAY_URLS = {
    "",
    "ws://127.0.0.1:18789",
    "ws://localhost:18789",
}
DEFAULT_OPERATOR_SCOPES = ["operator.write"]

# --- 检查 ffmpeg ---
FFMPEG_AVAILABLE = False
try:
    subprocess.run(["ffmpeg", "-version"], capture_output=True, check=True)
    FFMPEG_AVAILABLE = True
    logger.info("ffmpeg available - MP3→PCM conversion enabled")
except (subprocess.CalledProcessError, FileNotFoundError):
    logger.warning("ffmpeg not found - TTS will send MP3 as base64 (device must decode)")


# --- FastAPI App ---
app = FastAPI(title="Cardputer Agent Bridge v2")


@app.get("/health")
async def health():
    return {
        "status": "ok",
        "ffmpeg": FFMPEG_AVAILABLE,
        "bridge": "running",
        "openaiConfigured": bool(OPENAI_API_KEY),
        "gatewayConfigured": bool(GATEWAY_TOKEN) or bool(OPENCLAW_CLI),
        "gatewayUrl": GATEWAY_URL,
        "gatewayTransport": GATEWAY_TRANSPORT,
        "openclawCli": OPENCLAW_CLI or "",
        "openclawConfigPath": OPENCLAW_CONFIG_PATH_STR or "",
        "sessionKey": SESSION_KEY,
        "cardputerConnected": ACTIVE_CARDPUTER_WRITER is not None,
        "cardputerAddr": ACTIVE_CARDPUTER_ADDR or "",
        "localWhisperCli": LOCAL_WHISPER_CLI or "",
        "localWhisperModel": LOCAL_WHISPER_MODEL,
        "openclawAudioCapabilityAvailable": OPENCLAW_AUDIO_CAPABILITY_AVAILABLE,
        "aliyunDashscopeConfigured": bool(DASHSCOPE_API_KEY),
        "aliyunAsrModel": ALIYUN_ASR_MODEL,
        "latestSensorState": LATEST_SENSOR_STATE,
    }


async def request_sensor_snapshot(sensor: str, timeout_ms: int = 5000) -> dict:
    global ACTIVE_CARDPUTER_WRITER

    writer = ACTIVE_CARDPUTER_WRITER
    if writer is None:
        raise RuntimeError("Cardputer not connected")

    request_id = str(uuid.uuid4())
    loop = asyncio.get_running_loop()
    future = loop.create_future()
    PENDING_SENSOR_REQUESTS[request_id] = future

    try:
        payload = {
            "type": "sensor_request",
            "sensor": sensor,
            "requestId": request_id,
        }
        writer.write((json.dumps(payload, ensure_ascii=False) + "\n").encode("utf-8"))
        await writer.drain()
        return await asyncio.wait_for(future, timeout=timeout_ms / 1000.0)
    finally:
        PENDING_SENSOR_REQUESTS.pop(request_id, None)


@app.post("/v1/sensors/{sensor}")
async def fetch_sensor(sensor: str, refresh: bool = Query(default=True), timeoutMs: int = Query(default=5000, ge=500, le=15000)):
    normalized_sensor = (sensor or "").strip().lower()
    if normalized_sensor != "imu":
        raise HTTPException(status_code=404, detail=f"Unsupported sensor: {sensor}")

    if refresh:
        try:
            snapshot = await request_sensor_snapshot(normalized_sensor, timeout_ms=timeoutMs)
            return {
                "ok": True,
                "sensor": normalized_sensor,
                "source": "cardputer-live",
                "data": snapshot,
            }
        except asyncio.TimeoutError as exc:
            raise HTTPException(status_code=504, detail="Timed out waiting for Cardputer sensor snapshot") from exc
        except RuntimeError as exc:
            raise HTTPException(status_code=409, detail=str(exc)) from exc
        except Exception as exc:
            logger.exception("Sensor request failed: %s", exc)
            raise HTTPException(status_code=500, detail="Sensor request failed") from exc

    cached = LATEST_SENSOR_STATE.get(normalized_sensor)
    if cached is None:
        raise HTTPException(status_code=404, detail=f"No cached data for sensor: {sensor}")

    return {
        "ok": True,
        "sensor": normalized_sensor,
        "source": "bridge-cache",
        "data": cached,
    }


@app.post("/v1/audio/transcriptions")
async def transcribe(request: Request):
    """Whisper 转写"""
    if not OPENAI_API_KEY:
        return Response(content="OPENAI_API_KEY not set", status_code=500)
    
    body = await request.json()
    audio_b64 = body.get("audio", "")
    
    if not audio_b64:
        return Response(content="No audio data", status_code=400)
    
    audio_data = base64.b64decode(audio_b64)
    
    async with aiohttp.ClientSession() as session:
        form = aiohttp.FormData()
        form.add_field("model", WHISPER_MODEL)
        form.add_field("file", audio_data, filename="audio.wav", content_type="audio/wav")
        
        async with session.post(
            "https://api.openai.com/v1/audio/transcriptions",
            headers={"Authorization": f"Bearer {OPENAI_API_KEY}"},
            data=form,
            timeout=aiohttp.ClientTimeout(total=30),
        ) as resp:
            result = await resp.json()
            if resp.status != 200:
                return Response(content=json.dumps(result), status_code=resp.status)
            return Response(content=json.dumps(result), media_type="application/json")


@app.post("/v1/audio/speech")
async def tts(request: Request):
    """TTS 端点"""
    if not OPENAI_API_KEY:
        return Response(content="OPENAI_API_KEY not set", status_code=500)
    
    body = await request.json()
    input_text = body.get("input", "")
    voice = body.get("voice", TTS_VOICE)
    
    async with aiohttp.ClientSession() as session:
        async with session.post(
            "https://api.openai.com/v1/audio/speech",
            headers={"Authorization": f"Bearer {OPENAI_API_KEY}"},
            json={"model": TTS_MODEL, "input": input_text, "voice": voice, "response_format": "mp3"},
            timeout=aiohttp.ClientTimeout(total=30),
        ) as resp:
            if resp.status != 200:
                return Response(content=await resp.text(), status_code=resp.status)
            mp3_data = await resp.read()
            
            # MP3 → PCM 转换
            if FFMPEG_AVAILABLE:
                with tempfile.NamedTemporaryFile(suffix=".mp3", delete=False) as mp3_f:
                    mp3_f.write(mp3_data)
                    mp3_path = mp3_f.name
                
                pcm_path = mp3_path + ".pcm"
                try:
                    # ffmpeg: MP3 → signed 16-bit PCM, 16kHz, mono
                    subprocess.run([
                        "ffmpeg", "-y", "-i", mp3_path,
                        "-acodec", "pcm_s16le",
                        "-ar", "16000",
                        "-ac", "1",
                        pcm_path
                    ], capture_output=True, check=True)
                    
                    with open(pcm_path, "rb") as pcm_f:
                        pcm_data = pcm_f.read()
                    
                    return Response(
                        content=pcm_data,
                        media_type="audio/x-raw",
                        headers={
                            "Content-Disposition": "inline",
                            "X-Audio-Format": "pcm_s16le",
                            "X-Sample-Rate": "16000",
                            "X-Channels": "1",
                        },
                    )
                finally:
                    os.unlink(mp3_path)
                    if os.path.exists(pcm_path):
                        os.unlink(pcm_path)
            else:
                # 无 ffmpeg，发 base64 MP3
                b64 = base64.b64encode(mp3_data).decode()
                return Response(
                    content=json.dumps({"format": "mp3", "data": b64}),
                    media_type="application/json",
                )


def extract_text_result(payload) -> str | None:
    if isinstance(payload, str):
        text = payload.strip()
        return text or None

    if isinstance(payload, list):
        for item in reversed(payload):
            text = extract_text_result(item)
            if text:
                return text
        return None

    if isinstance(payload, dict):
        for key in ("output", "body", "text", "message", "content", "result"):
            if key in payload:
                text = extract_text_result(payload[key])
                if text:
                    return text

        for key in ("payload", "data", "response", "final", "item"):
            if key in payload:
                text = extract_text_result(payload[key])
                if text:
                    return text

        for key in ("events", "items", "messages", "responses", "outputs"):
            if key in payload:
                text = extract_text_result(payload[key])
                if text:
                    return text

    return None


def extract_json_tail(text: str) -> object | None:
    text = (text or "").strip()
    if not text:
        return None

    for idx in range(len(text)):
        ch = text[idx]
        if ch not in "[{":
            continue
        candidate = text[idx:].strip()
        try:
            return json.loads(candidate)
        except json.JSONDecodeError:
            continue
    return None


async def invoke_openclaw_gateway_cli(
    method: str,
    *,
    params: dict | None = None,
    timeout_ms: int = GATEWAY_CALL_TIMEOUT_MS,
    expect_final: bool = False,
) -> object | str | None:
    if not OPENCLAW_CLI:
        return None

    cmd = [
        OPENCLAW_CLI,
        "gateway",
        "call",
        method,
        "--json",
        "--timeout",
        str(timeout_ms),
        "--params",
        json.dumps(params or {}, ensure_ascii=False),
    ]
    if expect_final:
        cmd.insert(4, "--expect-final")
    if GATEWAY_URL and GATEWAY_URL not in DEFAULT_LOOPBACK_GATEWAY_URLS:
        cmd.extend(["--url", GATEWAY_URL])
    if GATEWAY_TOKEN and GATEWAY_URL not in DEFAULT_LOOPBACK_GATEWAY_URLS:
        cmd.extend(["--token", GATEWAY_TOKEN])

    try:
        proc = await asyncio.create_subprocess_exec(
            *cmd,
            stdout=asyncio.subprocess.PIPE,
            stderr=asyncio.subprocess.PIPE,
        )
        stdout, stderr = await proc.communicate()
    except Exception as exc:
        logger.error("Failed to invoke openclaw gateway call %s: %s", method, exc)
        return None

    stdout_text = stdout.decode("utf-8", errors="replace").strip()
    stderr_text = stderr.decode("utf-8", errors="replace").strip()

    if proc.returncode != 0:
        logger.error("openclaw gateway call %s failed: %s", method, stderr_text or stdout_text)
        return None

    if not stdout_text:
        return None

    try:
        return json.loads(stdout_text)
    except json.JSONDecodeError:
        return stdout_text


def extract_session_preview_items(payload: object) -> list[dict]:
    if not isinstance(payload, dict):
        return []

    previews = payload.get("previews")
    if not isinstance(previews, list):
        return []

    for preview in previews:
        if not isinstance(preview, dict):
            continue
        if preview.get("key") != SESSION_KEY:
            continue
        items = preview.get("items")
        if isinstance(items, list):
            return [item for item in items if isinstance(item, dict)]

    return []


async def ensure_cardputer_session() -> bool:
    preview_payload = await invoke_openclaw_gateway_cli(
        "sessions.preview",
        params={
            "keys": [SESSION_KEY],
            "limit": 1,
            "maxChars": 80,
        },
        timeout_ms=10_000,
    )
    if isinstance(preview_payload, dict):
        previews = preview_payload.get("previews")
        if isinstance(previews, list):
            for preview in previews:
                if not isinstance(preview, dict):
                    continue
                if preview.get("key") != SESSION_KEY:
                    continue
                if preview.get("status") != "missing":
                    return True

    created = await invoke_openclaw_gateway_cli(
        "sessions.create",
        params={
            "key": SESSION_KEY,
            "message": "Cardputer bridge session initialized.",
        },
        timeout_ms=15_000,
    )
    if created is None:
        logger.error("Failed to create OpenClaw session: %s", SESSION_KEY)
        return False

    logger.info("Created OpenClaw session: %s", SESSION_KEY)
    return True


async def fetch_session_preview_items(limit: int = 8, max_chars: int = 1200) -> list[dict]:
    payload = await invoke_openclaw_gateway_cli(
        "sessions.preview",
        params={
            "keys": [SESSION_KEY],
            "limit": limit,
            "maxChars": max_chars,
        },
        timeout_ms=10_000,
    )
    return extract_session_preview_items(payload)


async def wait_for_session_reply(sent_text: str, *, timeout_ms: int = GATEWAY_CALL_TIMEOUT_MS) -> str | None:
    deadline = asyncio.get_running_loop().time() + (timeout_ms / 1000.0)
    baseline_items = await fetch_session_preview_items()
    baseline_serialized = json.dumps(baseline_items, ensure_ascii=False, sort_keys=True)

    while asyncio.get_running_loop().time() < deadline:
        await asyncio.sleep(1.0)
        items = await fetch_session_preview_items(limit=10, max_chars=2000)
        if not items:
            continue

        for idx in range(len(items) - 1):
            user_item = items[idx]
            assistant_item = items[idx + 1]
            if user_item.get("role") != "user" or assistant_item.get("role") != "assistant":
                continue

            user_text = str(user_item.get("text", "") or "")
            assistant_text = str(assistant_item.get("text", "") or "").strip()
            if sent_text in user_text and assistant_text:
                return assistant_text

        current_serialized = json.dumps(items, ensure_ascii=False, sort_keys=True)
        if current_serialized == baseline_serialized:
            continue

        if items[-1].get("role") == "assistant":
            assistant_text = str(items[-1].get("text", "") or "").strip()
            if assistant_text:
                return assistant_text

    return None


async def transcribe_via_openclaw_cli(audio_data: bytes) -> str | None:
    global OPENCLAW_AUDIO_CAPABILITY_AVAILABLE

    if not OPENCLAW_CLI or OPENCLAW_AUDIO_CAPABILITY_AVAILABLE is False:
        return None

    with tempfile.TemporaryDirectory(prefix="cardputer-openclaw-audio-") as tmp_dir:
        wav_path = Path(tmp_dir) / "input.wav"
        wav_path.write_bytes(audio_data)

        cmd = [
            OPENCLAW_CLI,
            "capability",
            "audio",
            "transcribe",
            "--file",
            str(wav_path),
            "--language",
            LOCAL_WHISPER_LANGUAGE,
            "--json",
        ]
        if LOCAL_WHISPER_INITIAL_PROMPT:
            cmd.extend(["--prompt", LOCAL_WHISPER_INITIAL_PROMPT])
        if OPENCLAW_AUDIO_MODEL:
            cmd.extend(["--model", OPENCLAW_AUDIO_MODEL])

        try:
            proc = await asyncio.create_subprocess_exec(
                *cmd,
                stdout=asyncio.subprocess.PIPE,
                stderr=asyncio.subprocess.PIPE,
            )
            stdout, stderr = await asyncio.wait_for(proc.communicate(), timeout=180)
        except asyncio.TimeoutError:
            logger.error("OpenClaw audio transcription timed out")
            OPENCLAW_AUDIO_CAPABILITY_AVAILABLE = False
            return None
        except Exception as exc:
            logger.error("Failed to invoke OpenClaw audio transcription: %s", exc)
            return None

        stdout_text = stdout.decode("utf-8", errors="replace").strip()
        stderr_text = stderr.decode("utf-8", errors="replace").strip()

        if proc.returncode != 0:
            logger.warning("OpenClaw audio transcription failed: %s", stderr_text or stdout_text)
            lowered = f"{stdout_text}\n{stderr_text}".lower()
            if "command is unavailable" in lowered or "plugins.allow" in lowered:
                OPENCLAW_AUDIO_CAPABILITY_AVAILABLE = False
            return None

        OPENCLAW_AUDIO_CAPABILITY_AVAILABLE = True
        if not stdout_text:
            return None

        try:
            parsed = json.loads(stdout_text)
        except json.JSONDecodeError:
            parsed = extract_json_tail(stdout_text)
            if parsed is None:
                return stdout_text or None

        return extract_text_result(parsed)


async def transcribe_via_aliyun_dashscope(audio_data: bytes) -> str | None:
    if not DASHSCOPE_API_KEY:
        return None

    task_id = uuid.uuid4().hex
    headers = {
        "Authorization": f"bearer {DASHSCOPE_API_KEY}",
        "X-DashScope-DataInspection": "enable",
        "user-agent": f"cardputer-bridge/{sys.version_info.major}.{sys.version_info.minor} ({platform.system()} {platform.release()})",
    }
    if DASHSCOPE_WORKSPACE:
        headers["X-DashScope-WorkSpace"] = DASHSCOPE_WORKSPACE

    run_task = {
        "header": {
            "action": "run-task",
            "task_id": task_id,
            "streaming": "duplex",
        },
        "payload": {
            "task_group": "audio",
            "task": "asr",
            "function": "recognition",
            "model": ALIYUN_ASR_MODEL,
            "parameters": {
                "format": "wav",
                "sample_rate": ALIYUN_ASR_SAMPLE_RATE,
            },
            "input": {},
        },
    }
    finish_task = {
        "header": {
            "action": "finish-task",
            "task_id": task_id,
            "streaming": "duplex",
        },
        "payload": {
            "input": {},
        },
    }

    transcripts: list[str] = []
    last_text = ""

    try:
        async with websockets.connect(
            ALIYUN_ASR_WS_URL,
            additional_headers=headers,
            open_timeout=15,
            close_timeout=5,
            max_size=16 * 1024 * 1024,
        ) as ws:
            await ws.send(json.dumps(run_task, ensure_ascii=False))

            started = False
            while True:
                raw = await asyncio.wait_for(ws.recv(), timeout=90)
                if isinstance(raw, bytes):
                    continue

                message = json.loads(raw)
                header = message.get("header", {}) or {}
                event = str(header.get("event", "") or "")

                if event == "task-started":
                    started = True
                    for offset in range(0, len(audio_data), ALIYUN_ASR_CHUNK_BYTES):
                        await ws.send(audio_data[offset : offset + ALIYUN_ASR_CHUNK_BYTES])
                    await ws.send(json.dumps(finish_task, ensure_ascii=False))
                    continue

                if event == "result-generated":
                    sentence = (((message.get("payload", {}) or {}).get("output", {}) or {}).get("sentence", {}) or {})
                    if sentence.get("heartbeat"):
                        continue
                    text = str(sentence.get("text", "") or "").strip()
                    if text:
                        last_text = text
                        if bool(sentence.get("sentence_end")):
                            transcripts.append(text)
                    continue

                if event == "task-finished":
                    break

                if event == "task-failed":
                    logger.error(
                        "Aliyun DashScope ASR failed: %s %s",
                        header.get("error_code", "UNKNOWN"),
                        header.get("error_message", "unknown error"),
                    )
                    return None

            if not started:
                logger.error("Aliyun DashScope ASR did not acknowledge task-started")
                return None

    except asyncio.TimeoutError:
        logger.error("Aliyun DashScope ASR timed out")
        return None
    except Exception as exc:
        logger.error("Aliyun DashScope ASR failed: %s", exc)
        return None

    transcript = "".join(part for part in transcripts if part).strip()
    if transcript:
        return transcript
    return last_text or None


async def transcribe_via_local_whisper(audio_data: bytes) -> str | None:
    if not LOCAL_WHISPER_CLI:
        return None

    with tempfile.TemporaryDirectory(prefix="cardputer-local-whisper-") as tmp_dir:
        wav_path = Path(tmp_dir) / "input.wav"
        txt_path = Path(tmp_dir) / "input.txt"
        wav_path.write_bytes(audio_data)

        cmd = [
            LOCAL_WHISPER_CLI,
            "--model",
            LOCAL_WHISPER_MODEL,
            "--output_format",
            "txt",
            "--output_dir",
            tmp_dir,
            "--verbose",
            "False",
            "--task",
            "transcribe",
            "--condition_on_previous_text",
            "False",
            "--fp16",
            "False",
            "--language",
            LOCAL_WHISPER_LANGUAGE,
            str(wav_path),
        ]
        if LOCAL_WHISPER_INITIAL_PROMPT:
            cmd.extend(["--initial_prompt", LOCAL_WHISPER_INITIAL_PROMPT])

        try:
            proc = await asyncio.create_subprocess_exec(
                *cmd,
                stdout=asyncio.subprocess.PIPE,
                stderr=asyncio.subprocess.PIPE,
            )
            stdout, stderr = await asyncio.wait_for(proc.communicate(), timeout=180)
        except asyncio.TimeoutError:
            logger.error("Local whisper transcription timed out")
            return None
        except Exception as exc:
            logger.error("Failed to invoke local whisper transcription: %s", exc)
            return None

        stdout_text = stdout.decode("utf-8", errors="replace").strip()
        stderr_text = stderr.decode("utf-8", errors="replace").strip()

        if proc.returncode != 0:
            logger.error("Local whisper transcription failed: %s", stderr_text or stdout_text)
            return None

        if txt_path.exists():
            transcript = txt_path.read_text(encoding="utf-8", errors="replace").strip()
            if transcript:
                return transcript

        return stdout_text or None


async def transcribe_audio(audio_data: bytes) -> tuple[str | None, str | None]:
    transcript = await transcribe_via_aliyun_dashscope(audio_data)
    if transcript:
        return transcript, "aliyun-dashscope"

    transcript = await transcribe_via_openclaw_cli(audio_data)
    if transcript:
        return transcript, "openclaw-capability"

    transcript = await transcribe_via_local_whisper(audio_data)
    if transcript:
        return transcript, "local-whisper"

    return None, None


async def send_to_agent_via_cli(text: str) -> str | None:
    if not OPENCLAW_CLI:
        return None

    if not await ensure_cardputer_session():
        return None

    parsed = await invoke_openclaw_gateway_cli(
        "sessions.send",
        params={
            "key": SESSION_KEY,
            "message": text,
        },
        timeout_ms=GATEWAY_CALL_TIMEOUT_MS,
        expect_final=True,
    )
    if parsed is None:
        return None

    direct_reply = extract_text_result(parsed)
    if direct_reply:
        return direct_reply

    return await wait_for_session_reply(text, timeout_ms=GATEWAY_CALL_TIMEOUT_MS)


async def send_to_agent_via_websocket(text: str) -> str | None:
    if not GATEWAY_TOKEN:
        logger.warning("OPENCLAW_GATEWAY_TOKEN not set")
        return None

    connect_id = str(uuid.uuid4())
    request_id = str(uuid.uuid4())

    try:
        async with websockets.connect(GATEWAY_URL, open_timeout=10, close_timeout=5) as ws:
            await ws.send(json.dumps({
                "type": "req",
                "id": connect_id,
                "method": "connect",
                "params": {
                    "minProtocol": 3,
                    "maxProtocol": 3,
                    "client": {
                        "id": "gateway-client",
                        "displayName": "Cardputer Bridge",
                        "version": "bridge-v2",
                        "platform": f"{platform.system()} {platform.release()}",
                        "deviceFamily": "desktop",
                        "mode": "backend",
                        "instanceId": f"cardputer-bridge-{os.getpid()}",
                    },
                    "role": "operator",
                    "scopes": DEFAULT_OPERATOR_SCOPES,
                    "auth": {
                        "token": GATEWAY_TOKEN,
                    },
                    "userAgent": f"cardputer-bridge/{sys.version_info.major}.{sys.version_info.minor}",
                },
            }))

            while True:
                connect_resp = json.loads(await ws.recv())
                if connect_resp.get("type") == "res" and connect_resp.get("id") == connect_id:
                    if not connect_resp.get("ok"):
                        message = connect_resp.get("error", {}).get("message", "connect failed")
                        logger.error("Gateway connect failed: %s", message)
                        return None
                    break

            await ws.send(json.dumps({
                "type": "req",
                "id": request_id,
                "method": "sessions.send",
                "params": {
                    "key": SESSION_KEY,
                    "message": text,
                },
            }))

            while True:
                raw = await ws.recv()
                data = json.loads(raw)

                if data.get("type") == "res" and data.get("id") == request_id:
                    if not data.get("ok"):
                        return f"[Error: {data.get('error', {}).get('message', 'unknown')}]"

                    text_result = extract_text_result(data)
                    if text_result:
                        return text_result
                    continue

                if data.get("type") == "event":
                    event_name = data.get("event", "")
                    payload = data.get("payload", {})

                    if event_name == "agent.done":
                        output = extract_text_result(payload)
                        logger.info("Agent done: %s", str(output)[:60] if output else "<empty>")
                        return output

                    if event_name == "agent.error":
                        err_msg = payload.get("error", "Unknown")
                        return f"[Agent error: {err_msg}]"

    except Exception as exc:
        logger.error("Failed to send to host agent via websocket: %s", exc)
        return None


async def send_to_agent(text: str) -> str | None:
    """Prefer OpenClaw CLI; fall back to direct Gateway WS when needed."""
    if OPENCLAW_CLI:
        result = await send_to_agent_via_cli(text)
        if result is not None:
            return result
        logger.warning("Falling back to raw Gateway WebSocket transport")

    return await send_to_agent_via_websocket(text)


# --- 音频转写 ---
async def whisper_transcribe(audio_data: bytes) -> str | None:
    if not OPENAI_API_KEY:
        return None
    
    async with aiohttp.ClientSession() as session:
        form = aiohttp.FormData()
        form.add_field("model", WHISPER_MODEL)
        form.add_field("file", audio_data, filename="audio.wav", content_type="audio/wav")
        
        try:
            async with session.post(
                "https://api.openai.com/v1/audio/transcriptions",
                headers={"Authorization": f"Bearer {OPENAI_API_KEY}"},
                data=form,
                timeout=aiohttp.ClientTimeout(total=30),
            ) as resp:
                if resp.status == 200:
                    result = await resp.json()
                    return result.get("text", "")
                return None
        except Exception as e:
            logger.error(f"Whisper error: {e}")
            return None


# --- TTS ---
async def tts_speak(text: str) -> tuple[bytes | None, bool]:
    """
    返回 (pcm_data, is_raw_pcm)
    is_raw_pcm=True 表示已转为 PCM，设备可直接播放
    is_raw_pcm=False 表示 base64 MP3，需设备解码
    """
    if not OPENAI_API_KEY:
        return None, False
    
    async with aiohttp.ClientSession() as session:
        try:
            async with session.post(
                "https://api.openai.com/v1/audio/speech",
                headers={"Authorization": f"Bearer {OPENAI_API_KEY}"},
                json={
                    "model": TTS_MODEL,
                    "input": text,
                    "voice": TTS_VOICE,
                    "response_format": "mp3",
                },
                timeout=aiohttp.ClientTimeout(total=30),
            ) as resp:
                if resp.status != 200:
                    return None, False
                mp3_data = await resp.read()
        except Exception as e:
            logger.error(f"TTS request failed: {e}")
            return None, False
    
    # MP3 → PCM
    if FFMPEG_AVAILABLE:
        with tempfile.NamedTemporaryFile(suffix=".mp3", delete=False) as mp3_f:
            mp3_f.write(mp3_data)
            mp3_path = mp3_f.name
        
        pcm_path = mp3_path + ".pcm"
        try:
            subprocess.run([
                "ffmpeg", "-y", "-i", mp3_path,
                "-acodec", "pcm_s16le",
                "-ar", "16000",
                "-ac", "1",
                pcm_path
            ], capture_output=True, check=True, timeout=30)
            
            with open(pcm_path, "rb") as pcm_f:
                return pcm_f.read(), True
        except Exception as e:
            logger.error(f"ffmpeg conversion failed: {e}")
            return None, False
        finally:
            os.unlink(mp3_path)
            if os.path.exists(pcm_path):
                os.unlink(pcm_path)
    else:
        return base64.b64encode(mp3_data).decode(), False


# --- Cardputer TCP 处理 ---
async def handle_cardputer(reader: asyncio.StreamReader, writer: asyncio.StreamWriter):
    global ACTIVE_CARDPUTER_WRITER, ACTIVE_CARDPUTER_ADDR
    addr = writer.get_extra_info("peername")
    logger.info(f"Cardputer connected: {addr}")
    ACTIVE_CARDPUTER_WRITER = writer
    ACTIVE_CARDPUTER_ADDR = str(addr)
    
    buffer = b""
    pending_binary_len = 0
    pending_binary_meta: dict | None = None
    
    try:
        while True:
            data = await reader.read(4096)
            if not data:
                break
            buffer += data

            while True:
                if pending_binary_len > 0:
                    if len(buffer) < pending_binary_len:
                        break

                    audio_bytes = buffer[:pending_binary_len]
                    buffer = buffer[pending_binary_len:]
                    msg = dict(pending_binary_meta or {})
                    msg["type"] = "audio_raw"
                    msg["audio_bytes"] = audio_bytes
                    logger.info("Cardputer message: type=audio_raw len=%s", len(audio_bytes))
                    pending_binary_len = 0
                    pending_binary_meta = None
                    await process_message(msg, writer)
                    continue

                if b"\n" not in buffer:
                    break

                line, buffer = buffer.split(b"\n", 1)
                try:
                    msg = json.loads(line.decode("utf-8"))
                    msg_type = msg.get("type", "unknown")
                    logger.info("Cardputer message: type=%s", msg_type)
                    if msg_type == "audio_raw":
                        pending_binary_len = int(msg.get("len", 0) or 0)
                        pending_binary_meta = msg
                        if pending_binary_len <= 0:
                            logger.warning("Invalid audio_raw length: %s", pending_binary_len)
                            pending_binary_len = 0
                            pending_binary_meta = None
                        continue
                    await process_message(msg, writer)
                except json.JSONDecodeError:
                    logger.warning("Cardputer JSON parse failed: %s bytes", len(line))
    except asyncio.CancelledError:
        pass
    except Exception as e:
        logger.exception("Connection error %s: %s", addr, e)
    finally:
        if ACTIVE_CARDPUTER_WRITER is writer:
            ACTIVE_CARDPUTER_WRITER = None
            ACTIVE_CARDPUTER_ADDR = None
        writer.close()
        try:
            await writer.wait_closed()
        except Exception:
            logger.debug("wait_closed ignored for %s", addr)


async def process_message(msg: dict, writer: asyncio.StreamWriter):
    msg_type = msg.get("type")
    logger.info("Processing message type=%s", msg_type)
    
    if msg_type == "audio" or msg_type == "audio_raw":
        if not OPENCLAW_CLI and not GATEWAY_TOKEN:
            await send_error(writer, "OpenClaw gateway not configured")
            return

        await send_status(writer, listening=True, thinking=True)

        if msg_type == "audio_raw":
            audio_data = msg.get("audio_bytes", b"")
            if not isinstance(audio_data, (bytes, bytearray)) or not audio_data:
                await send_error(writer, "No audio data")
                return
        else:
            audio_b64 = msg.get("data", "")
            if not audio_b64:
                await send_error(writer, "No audio data")
                return

            try:
                audio_data = base64.b64decode(audio_b64)
            except Exception:
                await send_error(writer, "Base64 decode error")
                return

        transcript, transcript_backend = await transcribe_audio(audio_data)

        if not transcript:
            await send_error(writer, "Transcription failed")
            return
        
        logger.info("Transcript (%s): %s", transcript_backend or "unknown", transcript)
        await send_status(writer, thinking=True)
        
        reply = await send_to_agent(transcript)

        if reply is None:
            await send_error(writer, "Failed to reach host agent")
            return
        
        if reply and reply.strip():
            logger.info(f"Agent reply: {reply[:80]}...")
            writer.write(
                (json.dumps({"type": "text", "text": reply}, ensure_ascii=False) + "\n").encode(
                    "utf-8"
                )
            )
            await writer.drain()
            await send_status(writer, listening=True)
        else:
            await send_status(writer, listening=True)

    elif msg_type == "text_input":
        text = str(msg.get("text", "") or "").strip()
        if not text:
            await send_error(writer, "No text input")
            return

        await send_status(writer, listening=True, thinking=True)
        reply = await send_to_agent(text)
        if reply is None:
            await send_error(writer, "Failed to reach host agent")
            return

        if reply and reply.strip():
            writer.write(
                (json.dumps({"type": "text", "text": reply}, ensure_ascii=False) + "\n").encode("utf-8")
            )
            await writer.drain()
        await send_status(writer, listening=True)

    elif msg_type in {"sensor_state", "sensor_event"}:
        sensor = str(msg.get("sensor", "unknown") or "unknown")
        LATEST_SENSOR_STATE[sensor] = {
            "type": msg_type,
            "sensor": sensor,
            "requested": bool(msg.get("requested", False)),
            "requestId": msg.get("requestId"),
            "motion": msg.get("motion"),
            "event": msg.get("event"),
            "confidence": msg.get("confidence"),
            "accelNorm": msg.get("accelNorm"),
            "gyroNorm": msg.get("gyroNorm"),
            "ax": msg.get("ax"),
            "ay": msg.get("ay"),
            "az": msg.get("az"),
            "gx": msg.get("gx"),
            "gy": msg.get("gy"),
            "gz": msg.get("gz"),
        }
        request_id = str(msg.get("requestId", "") or "").strip()
        if request_id:
            future = PENDING_SENSOR_REQUESTS.get(request_id)
            if future is not None and not future.done():
                future.set_result(LATEST_SENSOR_STATE[sensor])
        logger.info("Sensor %s snapshot updated payload=%s", sensor, LATEST_SENSOR_STATE[sensor])
    
    elif msg_type == "status":
        await send_status(writer, listening=True, speaking=False)
    
    elif msg_type == "played":
        await send_status(writer, listening=True, speaking=False)


async def send_status(writer: asyncio.StreamWriter, **kwargs):
    msg = json.dumps({"type": "status", **kwargs}, ensure_ascii=False) + "\n"
    writer.write(msg.encode("utf-8"))
    await writer.drain()


async def send_error(writer: asyncio.StreamWriter, message: str):
    msg = json.dumps({"type": "error", "message": message}, ensure_ascii=False) + "\n"
    writer.write(msg.encode("utf-8"))
    await writer.drain()


# --- 主程序 ---
async def main():
    server = await asyncio.start_server(handle_cardputer, "0.0.0.0", BRIDGE_TCP_PORT)
    logger.info(f"TCP server listening on :{BRIDGE_TCP_PORT}")
    
    config = uvicorn.Config(app, host="0.0.0.0", port=BRIDGE_HTTP_PORT, log_level="info")
    server_http = uvicorn.Server(config)
    
    await asyncio.gather(
        server.serve_forever(),
        server_http.serve(),
    )


if __name__ == "__main__":
    print(f"""
╔══════════════════════════════════════╗
║  Cardputer Agent Bridge v2         ║
║  Portable Agent Relay             ║
╠══════════════════════════════════════╣
║  TCP Server : 0.0.0.0:{BRIDGE_TCP_PORT}           ║
║  HTTP API   : 0.0.0.0:{BRIDGE_HTTP_PORT}           ║
║  ffmpeg     : {'available' if FFMPEG_AVAILABLE else 'NOT found - MP3 fallback'}          ║
╚══════════════════════════════════════╝
    """)
    asyncio.run(main())
