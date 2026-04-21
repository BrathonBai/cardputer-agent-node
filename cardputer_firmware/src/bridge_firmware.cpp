/**
 * Cardputer Agent - ESP32-S3 固件主程序
 *
 * 针对 Cardputer ADV 修正点：
 *   1. 使用 M5Cardputer 官方初始化路径，确保屏幕/键盘/音频编解码器正确上电
 *   2. 录音改为单次缓存后发送，和当前 bridge_service 协议对齐
 *   3. 播放改为接收 bridge 发送的 JSON 头 + 原始 PCM 数据流
 */

#include <M5Cardputer.h>
#include <WiFi.h>
#include <nvs_flash.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <string.h>

#include "gui.h"
#include "WiFiProv.h"
#include "PDMMic.h"
#include "AudioPlayer.h"
#include "sd_card.h"

#define DEFAULT_BRIDGE_HOST "bridge.local"
#define DEFAULT_BRIDGE_PORT 8766
#define AUDIO_SAMPLE_RATE 16000
#define PCM_CHUNK_SIZE 2048
#define WAV_HEADER_SIZE 44
#define MAX_RECORDING_MS 6000
#define MAX_RECORDING_BYTES ((AUDIO_SAMPLE_RATE * 2 * MAX_RECORDING_MS) / 1000)

WiFiProv wifiProv;
PDMMic mic;
AudioPlayer player;

AgentState currentState = AGENT_BOOT;

WiFiClient tcp_client;
bool serverConnected = false;
String bridgeHost = DEFAULT_BRIDGE_HOST;
uint16_t bridgePort = DEFAULT_BRIDGE_PORT;
Preferences bridgePrefs;

uint8_t* recordingBuffer = nullptr;
size_t recordingBytes = 0;
uint8_t playbackBuffer[PCM_CHUNK_SIZE];
size_t pendingPcmBytes = 0;
size_t pendingDiscardBytes = 0;

bool keyWasPressed = false;
uint32_t keyReleaseSinceMs = 0;
uint32_t speakingStartMs = 0;
static constexpr uint32_t SPEAKING_TIMEOUT_MS = 20000;
static constexpr uint32_t KEY_RELEASE_DEBOUNCE_MS = 120;
uint32_t replyShowMs = 0;
uint32_t nextBridgeRetryMs = 0;
bool audioReady = false;
static constexpr uint32_t BRIDGE_RETRY_MS = 3000;
uint8_t bridgeRetryCount = 0;
static constexpr uint8_t MAX_BRIDGE_RETRIES = 3;

void updateState(AgentState newState);
bool connectBridge();
bool sendAudio(const uint8_t* pcmData, size_t pcmLen);
void parseMessage(const String& msg);
void loadBridgeConfig();
void handleSerialCommand(const String& cmd);
void writeWavHeader(uint8_t* header, size_t pcmLen);
void b64EncodeStream(const uint8_t* src, size_t srcLen, Stream& out, uint32_t& sextet, int& bits, size_t& written);
void b64FinishStream(Stream& out, uint32_t& sextet, int& bits, size_t& written);
void ensureAudioReady();
void enterBridgeReconnectMode(const char* reason, bool immediateRetry);
void failBridgeReconnects();

static const char _b64_table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

void loadBridgeConfig() {
    bridgePrefs.begin("bridge", false);
    String savedHost = bridgePrefs.getString("host", "");
    if (savedHost.length() > 0) {
        bridgeHost = savedHost;
        bridgePort = bridgePrefs.getUShort("port", DEFAULT_BRIDGE_PORT);
        Serial.println("Bridge config loaded: " + bridgeHost + ":" + String(bridgePort));
    } else {
        bridgeHost = DEFAULT_BRIDGE_HOST;
        bridgePort = DEFAULT_BRIDGE_PORT;
        Serial.println("Bridge using default: " + bridgeHost + ":" + String(bridgePort));
    }
    bridgePrefs.end();
}

void handleSerialCommand(const String& cmd) {
    if (cmd.startsWith("wifi,")) {
        int first = cmd.indexOf(',', 5);
        if (first > 4) {
            String ssid = cmd.substring(5, first);
            String pass = cmd.substring(first + 1);
            pass.trim();
            wifiProv.saveCredentials(ssid, pass);
            Serial.println("WiFi saved: " + ssid);
            if (wifiProv.connect()) {
                Serial.println("WiFi connected: " + wifiProv.getIP());
                ensureAudioReady();
                updateState(AGENT_CONNECTING_SERVER);
                if (!connectBridge()) {
                    enterBridgeReconnectMode("Bridge unavailable, waiting for retry", false);
                } else {
                    updateState(AGENT_IDLE);
                }
            } else {
                Serial.println("WiFi connect failed after save");
            }
        } else {
            Serial.println("Format: wifi,<ssid>,<password>");
        }
    } else if (cmd == "scan") {
        wifiProv.scanNetworks(true);
    } else if (cmd == "wifi_saved") {
        wifiProv.printSavedNetworks();
    } else if (cmd.startsWith("wifi_pick,")) {
        int first = cmd.indexOf(',', 10);
        if (first > 9) {
            int index = cmd.substring(10, first).toInt();
            String pass = cmd.substring(first + 1);
            pass.trim();
            if (wifiProv.saveScannedNetwork(index, pass)) {
                Serial.println("Saved scanned WiFi index: " + String(index));
                if (wifiProv.connect()) {
                    Serial.println("WiFi connected: " + wifiProv.getIP());
                    ensureAudioReady();
                    updateState(AGENT_CONNECTING_SERVER);
                    if (!connectBridge()) {
                        enterBridgeReconnectMode("Bridge unavailable, waiting for retry", false);
                    } else {
                        updateState(AGENT_IDLE);
                    }
                } else {
                    Serial.println("WiFi connect failed after selection");
                }
            } else {
                Serial.println("Invalid WiFi scan index. Run scan first.");
            }
        } else {
            Serial.println("Format: wifi_pick,<index>,<password>");
        }
    } else if (cmd.startsWith("bridge,")) {
        int separator = cmd.indexOf(',', 7);
        if (separator > 6) {
            String host = cmd.substring(7, separator);
            host.trim();
            uint16_t port = static_cast<uint16_t>(cmd.substring(separator + 1).toInt());
            if (port > 0) {
                bridgePrefs.begin("bridge", false);
                bridgePrefs.putString("host", host);
                bridgePrefs.putUShort("port", port);
                bridgePrefs.end();
                bridgeHost = host;
                bridgePort = port;
                Serial.println("Bridge config saved: " + host + ":" + String(port));
                if (wifiProv.isConnected()) {
                    updateState(AGENT_CONNECTING_SERVER);
                    if (!connectBridge()) {
                        enterBridgeReconnectMode("Bridge unavailable, waiting for retry", false);
                    } else {
                        updateState(AGENT_IDLE);
                    }
                }
            } else {
                Serial.println("Invalid port");
            }
        } else {
            Serial.println("Format: bridge,<host>,<port>");
        }
    } else if (cmd == "reset") {
        wifiProv.clearCredentials();
        bridgePrefs.begin("bridge", false);
        bridgePrefs.clear();
        bridgePrefs.end();
        Serial.println("All settings cleared - restart to re-provision");
    } else if (cmd == "status") {
        Serial.println("WiFi: " + String(wifiProv.isConnected() ? "connected" : "not connected"));
        Serial.println("Bridge: " + bridgeHost + ":" + String(bridgePort));
        Serial.println("Server: " + String(serverConnected ? "connected" : "not connected"));
        Serial.println("SD: " + String(sdCard.isInitialized() ? "OK" : "not initialized"));
        Serial.println("Audio buffer: " + String(recordingBytes) + "/" + String(MAX_RECORDING_BYTES));
    } else if (cmd == "sd_status") {
        sdCard.printInfo();
    } else if (cmd.length() > 0) {
        Serial.println("Unknown command. Options:");
        Serial.println("  wifi,<ssid>,<password>");
        Serial.println("  scan");
        Serial.println("  wifi_pick,<index>,<password>");
        Serial.println("  wifi_saved");
        Serial.println("  bridge,<host>,<port>");
        Serial.println("  status");
        Serial.println("  sd_status");
        Serial.println("  reset");
    }
}

void b64EncodeStream(const uint8_t* src, size_t srcLen, Stream& out,
                     uint32_t& sextet, int& bits, size_t& written) {
    for (size_t i = 0; i < srcLen; ++i) {
        sextet = (sextet << 8) | src[i];
        bits += 8;
        while (bits >= 6) {
            out.write(_b64_table[(sextet >> (bits - 6)) & 0x3F]);
            bits -= 6;
            ++written;
        }
    }
}

void b64FinishStream(Stream& out, uint32_t& sextet, int& bits, size_t& written) {
    if (bits > 0) {
        out.write(_b64_table[(sextet << (6 - bits)) & 0x3F]);
        ++written;
    }
    while (written % 4) {
        out.write('=');
        ++written;
    }
}

void writeWavHeader(uint8_t* header, size_t pcmLen) {
    const uint32_t byteRate = AUDIO_SAMPLE_RATE * 2;
    const uint16_t blockAlign = 2;
    const uint32_t riffSize = pcmLen + WAV_HEADER_SIZE - 8;

    memset(header, 0, WAV_HEADER_SIZE);
    memcpy(header + 0, "RIFF", 4);
    header[4] = riffSize & 0xFF;
    header[5] = (riffSize >> 8) & 0xFF;
    header[6] = (riffSize >> 16) & 0xFF;
    header[7] = (riffSize >> 24) & 0xFF;
    memcpy(header + 8, "WAVEfmt ", 8);
    header[16] = 16;
    header[20] = 1;
    header[22] = 1;
    header[24] = AUDIO_SAMPLE_RATE & 0xFF;
    header[25] = (AUDIO_SAMPLE_RATE >> 8) & 0xFF;
    header[26] = (AUDIO_SAMPLE_RATE >> 16) & 0xFF;
    header[27] = (AUDIO_SAMPLE_RATE >> 24) & 0xFF;
    header[28] = byteRate & 0xFF;
    header[29] = (byteRate >> 8) & 0xFF;
    header[30] = (byteRate >> 16) & 0xFF;
    header[31] = (byteRate >> 24) & 0xFF;
    header[32] = blockAlign & 0xFF;
    header[33] = (blockAlign >> 8) & 0xFF;
    header[34] = 16;
    header[35] = 0;
    memcpy(header + 36, "data", 4);
    header[40] = pcmLen & 0xFF;
    header[41] = (pcmLen >> 8) & 0xFF;
    header[42] = (pcmLen >> 16) & 0xFF;
    header[43] = (pcmLen >> 24) & 0xFF;
}

void ensureAudioReady() {
    if (audioReady) {
        return;
    }
    M5Cardputer.Speaker.stop();
    M5Cardputer.Speaker.end();
    mic.begin();
    mic.stop();
    audioReady = true;
}

void enterBridgeReconnectMode(const char* reason, bool immediateRetry) {
    if (reason && reason[0] != '\0') {
        Serial.println(reason);
    }

    serverConnected = false;
    pendingPcmBytes = 0;
    pendingDiscardBytes = 0;
    speakingStartMs = 0;
    tcp_client.stop();
    player.stop();
    bridgeRetryCount = 0;

    nextBridgeRetryMs = millis() + (immediateRetry ? 0 : BRIDGE_RETRY_MS);
    if (wifiProv.isConnected() && currentState != AGENT_CONNECTING_SERVER) {
        updateState(AGENT_CONNECTING_SERVER);
    }
}

void failBridgeReconnects() {
    serverConnected = false;
    nextBridgeRetryMs = 0;
    gui->showError("Bridge unavailable");
    updateState(AGENT_ERROR);
}

void setup() {
    auto cfg = M5.config();
    cfg.serial_baudrate = 115200;
    cfg.clear_display = true;
    cfg.internal_mic = true;
    cfg.internal_spk = false;
    cfg.fallback_board = m5::board_t::board_M5CardputerADV;
    M5Cardputer.begin(cfg, true);
    M5Cardputer.Display.setRotation(1);
    M5Cardputer.Display.setBrightness(255);
    M5Cardputer.Display.fillScreen(TFT_BLACK);
    M5Cardputer.Display.setTextColor(TFT_GREEN);
    M5Cardputer.Display.drawString("Agent booting...", 8, 8);

    gui = new AgentGUI();
    gui->begin();
    gui->setState(AGENT_BOOT);

    Serial.printf("Cardputer Agent Node v0.3 starting... board=%d screen=%dx%d\n",
                  (int)M5.getBoard(),
                  M5Cardputer.Display.width(),
                  M5Cardputer.Display.height());

    recordingBuffer = static_cast<uint8_t*>(malloc(MAX_RECORDING_BYTES));
    if (!recordingBuffer) {
        gui->showError("No audio buffer");
        updateState(AGENT_ERROR);
        return;
    }

    if (sdCard.begin()) {
        Serial.println("[SD] Card initialized OK");
        sdCard.printInfo();
    } else {
        Serial.println("[SD] Card init FAILED - continuing without SD");
    }

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }

    loadBridgeConfig();

    if (wifiProv.hasCredentials()) {
        gui->setState(AGENT_CONNECTING_WIFI);
        if (!wifiProv.connect()) {
            Serial.println("WiFi connect failed, starting provisioning");
            updateState(AGENT_PROVISIONING);
            wifiProv.startProvisioning();
        } else {
            Serial.println("WiFi connected: " + wifiProv.getIP());
            ensureAudioReady();
            updateState(AGENT_CONNECTING_SERVER);
            if (!connectBridge()) {
                enterBridgeReconnectMode("Bridge unavailable, waiting for retry", false);
            } else {
                updateState(AGENT_IDLE);
            }
        }
    } else {
        Serial.println("No WiFi credentials, starting provisioning");
        updateState(AGENT_PROVISIONING);
        wifiProv.startProvisioning();
    }

    Serial.println("Agent node ready");
}

void loop() {
    M5Cardputer.update();

    if (Serial.available() > 0) {
        String cmd = Serial.readStringUntil('\n');
        cmd.trim();
        if (cmd.length() > 0) {
            handleSerialCommand(cmd);
        }
    }

    if (currentState == AGENT_PROVISIONING) {
        return;
    }

    if (!serverConnected && wifiProv.isConnected() && currentState == AGENT_CONNECTING_SERVER) {
        uint32_t now = millis();
        if (static_cast<int32_t>(now - nextBridgeRetryMs) >= 0) {
            if (connectBridge()) {
                bridgeRetryCount = 0;
                updateState(AGENT_IDLE);
            } else if (bridgeRetryCount >= MAX_BRIDGE_RETRIES) {
                Serial.println("Bridge retry limit reached");
                failBridgeReconnects();
            } else {
                nextBridgeRetryMs = millis() + BRIDGE_RETRY_MS;
            }
        }
    }

    gui->update();

    bool keyDown = !M5Cardputer.Keyboard.keyList().empty();

    if (keyDown && !keyWasPressed && currentState == AGENT_IDLE) {
        recordingBytes = 0;
        pendingPcmBytes = 0;
        keyReleaseSinceMs = 0;
        mic.start();
        updateState(AGENT_LISTENING);
    }
    keyWasPressed = keyDown;

    if (currentState == AGENT_LISTENING) {
        if (keyDown) {
            keyReleaseSinceMs = 0;
        }

        size_t remaining = 0;
        if (recordingBytes < MAX_RECORDING_BYTES) {
            remaining = MAX_RECORDING_BYTES - recordingBytes;
            if (remaining > PCM_CHUNK_SIZE) {
                remaining = PCM_CHUNK_SIZE;
            }
        }

        size_t bytes = mic.read(recordingBuffer + recordingBytes,
                                remaining,
                                10 / portTICK_PERIOD_MS);
        if (bytes > 0) {
            recordingBytes += bytes;
        }

        if (recordingBytes >= MAX_RECORDING_BYTES) {
            mic.stop();
            updateState(AGENT_THINKING);
            if (!sendAudio(recordingBuffer, recordingBytes)) {
                enterBridgeReconnectMode("Audio send failed, reconnecting bridge", true);
            }
            recordingBytes = 0;
            keyReleaseSinceMs = 0;
        }
    }

    if (!keyDown && currentState == AGENT_LISTENING) {
        if (keyReleaseSinceMs == 0) {
            keyReleaseSinceMs = millis();
        } else if (millis() - keyReleaseSinceMs >= KEY_RELEASE_DEBOUNCE_MS) {
            mic.stop();
            if (recordingBytes > 0) {
                updateState(AGENT_THINKING);
                if (!sendAudio(recordingBuffer, recordingBytes)) {
                    enterBridgeReconnectMode("Audio send failed, reconnecting bridge", true);
                }
            } else {
                updateState(AGENT_IDLE);
            }
            recordingBytes = 0;
            keyReleaseSinceMs = 0;
        }
    }

    if (serverConnected) {
        if (pendingDiscardBytes > 0 && tcp_client.available()) {
            size_t available = static_cast<size_t>(tcp_client.available());
            size_t toRead = available;
            if (toRead > sizeof(playbackBuffer)) {
                toRead = sizeof(playbackBuffer);
            }
            if (toRead > pendingDiscardBytes) {
                toRead = pendingDiscardBytes;
            }

            size_t got = tcp_client.read(playbackBuffer, toRead);
            if (got > 0) {
                pendingDiscardBytes -= got;
                if (pendingDiscardBytes == 0) {
                    tcp_client.print("{\"type\":\"played\"}\n");
                    tcp_client.flush();
                    updateState(AGENT_IDLE);
                }
            }
        } else if (pendingPcmBytes > 0 && tcp_client.available()) {
            size_t available = static_cast<size_t>(tcp_client.available());
            size_t toRead = available;
            if (toRead > sizeof(playbackBuffer)) {
                toRead = sizeof(playbackBuffer);
            }
            if (toRead > pendingPcmBytes) {
                toRead = pendingPcmBytes;
            }

            size_t got = tcp_client.read(playbackBuffer, toRead);
            if (got > 0) {
                player.write(playbackBuffer, got);
                pendingPcmBytes -= got;
                speakingStartMs = millis();
                if (pendingPcmBytes == 0) {
                    tcp_client.print("{\"type\":\"played\"}\n");
                    tcp_client.flush();
                }
            }
        } else if (tcp_client.available()) {
            String line = tcp_client.readStringUntil('\n');
            line.trim();
            if (line.length() > 0) {
                parseMessage(line);
            }
        }
    }

    if (serverConnected && !tcp_client.connected()) {
        enterBridgeReconnectMode("Bridge connection lost", true);
    }

    if (currentState == AGENT_SPEAKING && speakingStartMs > 0) {
        if (millis() - speakingStartMs > SPEAKING_TIMEOUT_MS) {
            Serial.println("Speaking timeout, back to IDLE");
            speakingStartMs = 0;
            pendingPcmBytes = 0;
            pendingDiscardBytes = 0;
            player.stop();
            updateState(AGENT_IDLE);
        }
    }

    delay(20);
}

void updateState(AgentState newState) {
    currentState = newState;
    gui->setState(newState);
    Serial.println("State: " + String((int)newState));
}

bool connectBridge() {
    Serial.println("Connecting to bridge: " + bridgeHost + ":" + String(bridgePort));
    tcp_client.stop();
    if (!tcp_client.connect(bridgeHost.c_str(), bridgePort, 5000)) {
        Serial.println("Bridge connection failed");
        serverConnected = false;
        if (bridgeRetryCount < 255) {
            ++bridgeRetryCount;
        }
        Serial.println("Bridge retry count: " + String(bridgeRetryCount) + "/" + String(MAX_BRIDGE_RETRIES));
        return false;
    }
    serverConnected = true;
    nextBridgeRetryMs = 0;
    bridgeRetryCount = 0;
    Serial.println("Bridge connected");
    return true;
}

bool sendAudio(const uint8_t* pcmData, size_t pcmLen) {
    if (!serverConnected || !pcmData || pcmLen == 0) {
        return false;
    }

    uint8_t wavHeader[WAV_HEADER_SIZE];
    writeWavHeader(wavHeader, pcmLen);
    const size_t wavLen = WAV_HEADER_SIZE + pcmLen;

    String header = "{\"type\":\"audio_raw\",\"len\":";
    header += String(static_cast<unsigned>(wavLen));
    header += ",\"sampleRate\":";
    header += String(AUDIO_SAMPLE_RATE);
    header += "}\n";

    if (tcp_client.print(header) == 0) {
        serverConnected = false;
        return false;
    }

    size_t headerWritten = tcp_client.write(wavHeader, sizeof(wavHeader));
    if (headerWritten != sizeof(wavHeader)) {
        serverConnected = false;
        return false;
    }

    size_t sent = 0;
    while (sent < pcmLen) {
        size_t chunk = pcmLen - sent;
        if (chunk > PCM_CHUNK_SIZE) {
            chunk = PCM_CHUNK_SIZE;
        }
        size_t wrote = tcp_client.write(pcmData + sent, chunk);
        if (wrote == 0) {
            serverConnected = false;
            return false;
        }
        sent += wrote;
        delay(2);
    }

    tcp_client.flush();

    if (!tcp_client.connected()) {
        serverConnected = false;
        return false;
    }

    Serial.printf("Sent audio raw: %u bytes WAV (%u bytes PCM)\n",
                  (unsigned)wavLen, (unsigned)pcmLen);
    return true;
}

void parseMessage(const String& msg) {
    size_t capacity = msg.length() * 2 + 256;
    if (capacity < 2048) {
        capacity = 2048;
    }
    DynamicJsonDocument doc(capacity);
    DeserializationError err = deserializeJson(doc, msg);

    if (err) {
        Serial.print("JSON parse error: ");
        Serial.println(msg);
        return;
    }

    const char* type = doc["type"] | "unknown";

    if (strcmp(type, "status") == 0) {
        bool thinking = doc["thinking"] | false;

        if (thinking) {
            updateState(AGENT_THINKING);
        } else {
            updateState(AGENT_IDLE);
        }
    }
    else if (strcmp(type, "pcm") == 0) {
        mic.stop();
        player.stop();
        speakingStartMs = 0;
        pendingPcmBytes = 0;
        pendingDiscardBytes = doc["len"] | 0;
        updateState(AGENT_IDLE);
    }
    else if (strcmp(type, "text") == 0) {
        String text = doc["text"].as<String>();
        gui->showReply(text);
        replyShowMs = 0;
    }
    else if (strcmp(type, "done") == 0) {
        speakingStartMs = 0;
        replyShowMs = 0;
        pendingPcmBytes = 0;
        pendingDiscardBytes = 0;
        player.stop();
        updateState(AGENT_IDLE);
    }
    else if (strcmp(type, "error") == 0) {
        const char* errMsg = doc["message"] | "Unknown error";
        gui->showError(errMsg);
        updateState(AGENT_ERROR);
    }
    else if (strcmp(type, "thinking") == 0) {
        updateState(AGENT_THINKING);
    }
}
