# Bridge Gateway Setup

`bridge_service/bridge.py` prefers the local OpenClaw installation.

## What it reuses

- `~/.openclaw/openclaw.json`
- Local Gateway port
- Local Gateway auth when needed
- A dedicated session key: `cardputer`

## Typical flow

```text
Cardputer -> bridge.py -> OpenClaw Gateway -> session "cardputer"
```

## Requirements

- Local `openclaw` CLI
- A running OpenClaw Gateway
- Optional `DASHSCOPE_API_KEY` if you want to use Aliyun `fun-asr-realtime` for Chinese speech recognition
- Optional `OPENAI_API_KEY` only if you use the compatibility endpoints in `bridge.py`

## Health check

```bash
curl -s http://127.0.0.1:8767/health
```

Important fields:

- `gatewayConfigured`
- `gatewayTransport`
- `gatewayUrl`
- `sessionKey`

## Start order

1. Start OpenClaw Gateway
2. Start `bridge.py`
3. Boot or reboot Cardputer

```bash
cd /path/to/cardputer-agent-adv-fix
source .venv/bin/activate
DASHSCOPE_API_KEY=<your-key> ALIYUN_ASR_MODEL=fun-asr-realtime python bridge_service/bridge.py
```

## Override session key

```bash
export OPENCLAW_SESSION_KEY=cardputer
```
