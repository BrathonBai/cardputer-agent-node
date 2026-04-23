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
#include <Update.h>
#include <math.h>
#include <string.h>

#include "gui.h"
#include "WiFiProv.h"
#include "NodeConfig.h"
#include "PDMMic.h"
#include "AudioPlayer.h"
#include "sd_card.h"

#define DEFAULT_BRIDGE_HOST "bridge.local"
#define DEFAULT_BRIDGE_PORT 8766
#define AUDIO_SAMPLE_RATE 16000
#define PCM_CHUNK_SIZE 2048
#define WAV_HEADER_SIZE 44
#define DEFAULT_GATEWAY_NAME "default"
#define DEFAULT_NODE_PACKAGE_ID "cardputer-agent"
#define MAX_RECORDING_MS_CAP NodeConfig::MAX_RECORDING_MS
#define MAX_RECORDING_BYTES ((AUDIO_SAMPLE_RATE * 2 * MAX_RECORDING_MS_CAP) / 1000)

WiFiProv wifiProv;
NodeConfig nodeConfig;
PDMMic mic;
AudioPlayer player;

AgentState currentState = AGENT_BOOT;

WiFiClient tcp_client;
bool serverConnected = false;
String bridgeHost = DEFAULT_BRIDGE_HOST;
String bridgeName = DEFAULT_GATEWAY_NAME;
uint16_t bridgePort = DEFAULT_BRIDGE_PORT;
String configuredNodePackageId = "";
String activeNodePackageName = "";
bool nodePackageApplied = false;

uint8_t* recordingBuffer = nullptr;
size_t recordingBytes = 0;
size_t recordingLimitBytes = MAX_RECORDING_BYTES;
uint32_t recordingLimitMs = NodeConfig::MAX_RECORDING_MS;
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

enum MotionState {
    MOTION_UNKNOWN = 0,
    MOTION_STILL,
    MOTION_MOVING,
    MOTION_SHAKING,
};

struct ImuTelemetryState {
    bool available = false;
    MotionState currentMotion = MOTION_UNKNOWN;
    MotionState lastReportedMotion = MOTION_UNKNOWN;
    float ax = 0.0f;
    float ay = 0.0f;
    float az = 0.0f;
    float gx = 0.0f;
    float gy = 0.0f;
    float gz = 0.0f;
    float accelNorm = 0.0f;
    float gyroNorm = 0.0f;
    float confidence = 0.0f;
    uint32_t lastSampleMs = 0;
    uint32_t lastStateSentMs = 0;
    uint32_t lastEventSentMs = 0;
};

ImuTelemetryState imuState;
static constexpr uint32_t IMU_SAMPLE_INTERVAL_MS = 250;
String textInputBuffer = "";
static constexpr size_t MAX_TEXT_INPUT_CHARS = 96;
static constexpr size_t MAX_SD_FIRMWARE_IMAGES = 9;

struct FirmwareInstallerState {
    bool active = false;
    bool installArmed = false;
    bool installing = false;
    uint8_t selectedIndex = 0;
    uint8_t count = 0;
    FirmwareBinaryEntry entries[MAX_SD_FIRMWARE_IMAGES];
    String status = "";
};

FirmwareInstallerState firmwareInstaller;

enum WifiProvisionMode {
    WIFI_PROV_SCAN_LIST = 0,
    WIFI_PROV_PASSWORD,
    WIFI_PROV_MANUAL_SSID,
    WIFI_PROV_MANUAL_PASSWORD,
};

struct WifiProvisionUiState {
    bool active = false;
    WifiProvisionMode mode = WIFI_PROV_SCAN_LIST;
    uint8_t selectedIndex = 0;
    uint8_t scanCount = 0;
    String targetSsid = "";
    String inputBuffer = "";
    String status = "";
};

WifiProvisionUiState wifiProvisionUi;

void updateState(AgentState newState);
bool connectBridge();
bool sendAudio(const uint8_t* pcmData, size_t pcmLen);
bool sendTextInput(const String& text);
bool sendJsonMessage(const JsonDocument& doc);
void parseMessage(const String& msg);
void loadNodeConfig();
void handleSerialCommand(const String& cmd);
void writeWavHeader(uint8_t* header, size_t pcmLen);
void b64EncodeStream(const uint8_t* src, size_t srcLen, Stream& out, uint32_t& sextet, int& bits, size_t& written);
void b64FinishStream(Stream& out, uint32_t& sextet, int& bits, size_t& written);
void ensureAudioReady();
void enterBridgeReconnectMode(const char* reason, bool immediateRetry);
void failBridgeReconnects();
bool activateGatewaySlot(int slot, bool reconnectNow);
bool activateNextGatewayProfile();
void migrateLegacyBridgeConfig();
bool activateNodePackage(const String& packageId, bool reconnectNow);
void setupImuTelemetry();
void updateImuTelemetry();
void handleKeyboardComposer();
void refreshComposerUi();
void importWifiProfilesFromActiveNodePackage();
void autoSelectDefaultNodePackage();
void openWifiProvisioningUi(const String& reason);
void drawWifiProvisioningScreen();
void refreshWifiProvisioningScan(const String& reason);
bool connectUsingCurrentWifiProfiles();
bool connectUsingSelectedScannedNetwork();
bool connectUsingManualWifiCredentials();
void handleWifiProvisioningInput(const Keyboard_Class::KeysState& status);
bool loadFirmwareInstallerEntries();
void drawFirmwareInstallerScreen();
void openFirmwareInstaller();
void closeFirmwareInstaller();
void handleFirmwareInstallerInput(const Keyboard_Class::KeysState& status);
bool installFirmwareBinary(const FirmwareBinaryEntry& entry, String& error);
String firmwareDisplayName(const FirmwareBinaryEntry& entry);
bool sendImuSnapshot(const char* requestId = nullptr);
MotionState classifyMotion(float accelNorm, float gyroNorm, float* confidenceOut);
const char* motionStateLabel(MotionState state);

bool containsNonAsciiUtf8(const String& text) {
    for (size_t i = 0; i < text.length(); ++i) {
        if (static_cast<uint8_t>(text[i]) & 0x80) {
            return true;
        }
    }
    return false;
}

size_t utf8CharLen(uint8_t lead) {
    if ((lead & 0x80) == 0x00) return 1;
    if ((lead & 0xE0) == 0xC0) return 2;
    if ((lead & 0xF0) == 0xE0) return 3;
    if ((lead & 0xF8) == 0xF0) return 4;
    return 1;
}

String trimAsciiSpacesCopy(String value) {
    value.trim();
    return value;
}

String clipUtf8Text(const String& text, size_t maxGlyphs) {
    String out;
    size_t glyphCount = 0;
    for (size_t idx = 0; idx < text.length() && glyphCount < maxGlyphs;) {
        const uint8_t lead = static_cast<uint8_t>(text[idx]);
        const size_t charLen = std::min(utf8CharLen(lead), text.length() - idx);
        out += text.substring(idx, idx + charLen);
        idx += charLen;
        ++glyphCount;
    }
    if (out.length() < text.length()) {
        out += "..";
    }
    return out;
}

void drawUiTextLine(const String& text, int x, int y, uint16_t color, bool preferCnFont = false) {
    const bool useCnFont = preferCnFont || containsNonAsciiUtf8(text);
    M5Cardputer.Display.setTextColor(color);
    if (useCnFont) {
        M5Cardputer.Display.setFont(&fonts::efontCN_10);
        M5Cardputer.Display.setTextSize(1);
    } else {
        M5Cardputer.Display.setFont(nullptr);
        M5Cardputer.Display.setTextSize(1);
    }
    M5Cardputer.Display.drawString(text, x, y);
    if (useCnFont) {
        M5Cardputer.Display.setFont(nullptr);
        M5Cardputer.Display.setTextSize(1);
    }
}

bool readDigitSelection(const Keyboard_Class::KeysState& status, uint8_t maxCount, uint8_t& outIndex) {
    for (char c : status.word) {
        if (c >= '1' && c <= '9') {
            const uint8_t index = static_cast<uint8_t>(c - '1');
            if (index < maxCount) {
                outIndex = index;
                return true;
            }
        }
    }
    for (char c = '1'; c <= '9'; ++c) {
        if (M5Cardputer.Keyboard.isKeyPressed(c)) {
            const uint8_t index = static_cast<uint8_t>(c - '1');
            if (index < maxCount) {
                outIndex = index;
                return true;
            }
        }
    }
    return false;
}

size_t recordingBytesForMs(uint32_t ms) {
    return (AUDIO_SAMPLE_RATE * 2 * ms) / 1000;
}

uint32_t normalizeRecordingLimitMs(uint32_t ms) {
    if (ms < NodeConfig::MIN_RECORDING_MS) {
        return NodeConfig::MIN_RECORDING_MS;
    }
    if (ms > NodeConfig::MAX_RECORDING_MS) {
        return NodeConfig::MAX_RECORDING_MS;
    }
    return ms;
}

const char* motionStateLabel(MotionState state) {
    switch (state) {
        case MOTION_STILL:   return "still";
        case MOTION_MOVING:  return "moving";
        case MOTION_SHAKING: return "shaking";
        default:             return "unknown";
    }
}

MotionState classifyMotion(float accelNorm, float gyroNorm, float* confidenceOut) {
    const float linearAccel = fabsf(accelNorm - 1.0f);
    MotionState motion = MOTION_MOVING;
    float confidence = 0.65f;

    if (gyroNorm > 120.0f || linearAccel > 0.55f) {
        motion = MOTION_SHAKING;
        confidence = 0.78f + fminf(0.2f, fmaxf(gyroNorm / 400.0f, linearAccel / 2.0f));
    } else if (gyroNorm < 10.0f && linearAccel < 0.12f) {
        motion = MOTION_STILL;
        confidence = 0.80f + fminf(0.18f, (0.12f - linearAccel) * 0.8f);
    } else {
        motion = MOTION_MOVING;
        confidence = 0.60f + fminf(0.25f, fmaxf(gyroNorm / 160.0f, linearAccel));
    }

    if (confidenceOut) {
        if (confidence > 0.99f) {
            confidence = 0.99f;
        }
        *confidenceOut = confidence;
    }
    return motion;
}

static const char _b64_table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

void migrateLegacyBridgeConfig() {
    if (nodeConfig.hasGatewayProfiles()) {
        return;
    }

    Preferences legacyBridgePrefs;
    if (!legacyBridgePrefs.begin("bridge", true)) {
        return;
    }

    String savedHost = legacyBridgePrefs.getString("host", "");
    uint16_t savedPort = legacyBridgePrefs.getUShort("port", DEFAULT_BRIDGE_PORT);
    legacyBridgePrefs.end();

    savedHost.trim();
    if (savedHost.length() == 0) {
        return;
    }

    GatewayProfile profile;
    profile.name = "legacy";
    profile.host = savedHost;
    profile.port = savedPort > 0 ? savedPort : DEFAULT_BRIDGE_PORT;
    if (nodeConfig.setGatewayProfile(0, profile)) {
        nodeConfig.setActiveGatewaySlot(0);
        Serial.println("Migrated legacy bridge config into gateway slot 0");
    }
}

void loadNodeConfig() {
    nodeConfig.begin();
    migrateLegacyBridgeConfig();
    nodeConfig.ensureDefaults(DEFAULT_BRIDGE_HOST, DEFAULT_BRIDGE_PORT);
    configuredNodePackageId = nodeConfig.getActiveNodePackageId();
    activeNodePackageName = "";
    nodePackageApplied = false;

    GatewayProfile activeProfile;
    int activeSlot = 0;
    if (nodeConfig.getActiveGatewayProfile(activeProfile, &activeSlot)) {
        bridgeName = activeProfile.name;
        bridgeHost = activeProfile.host;
        bridgePort = activeProfile.port;
        Serial.println("Active gateway [" + String(activeSlot) + "]: " +
                       bridgeName + " -> " + bridgeHost + ":" + String(bridgePort));
    } else {
        bridgeName = DEFAULT_GATEWAY_NAME;
        bridgeHost = DEFAULT_BRIDGE_HOST;
        bridgePort = DEFAULT_BRIDGE_PORT;
        Serial.println("Using fallback gateway: " + bridgeHost + ":" + String(bridgePort));
    }

    recordingLimitMs = normalizeRecordingLimitMs(nodeConfig.getRecordingLimitMs());

    if (sdCard.isInitialized() && configuredNodePackageId.length() > 0) {
        NodePackageManifest manifest;
        if (sdCard.readNodePackage(configuredNodePackageId, manifest)) {
            nodePackageApplied = true;
            configuredNodePackageId = manifest.id;
            activeNodePackageName = manifest.name;
            bridgeName = manifest.gateway.name.length() > 0 ? manifest.gateway.name : manifest.name;
            bridgeHost = manifest.gateway.host;
            bridgePort = manifest.gateway.port;
            if (manifest.recordingLimitMs > 0) {
                recordingLimitMs = normalizeRecordingLimitMs(manifest.recordingLimitMs);
            }
            Serial.println("Active node package: " + manifest.id + " (" + manifest.name + ")");
        } else {
            Serial.println("Configured node package missing on SD: " + configuredNodePackageId);
        }
    }

    recordingLimitBytes = recordingBytesForMs(recordingLimitMs);
    Serial.println("Recording limit: " + String(recordingLimitMs) + " ms (" +
                   String(recordingLimitBytes) + " bytes)");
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
                updateState(AGENT_CONNECTING_BRIDGE);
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
                    updateState(AGENT_CONNECTING_BRIDGE);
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
    } else if (cmd == "gateway_list") {
        nodeConfig.printGatewayProfiles(Serial);
    } else if (cmd == "node_list") {
        sdCard.printNodePackages(Serial, configuredNodePackageId);
    } else if (cmd == "node_show") {
        if (configuredNodePackageId.length() == 0) {
            Serial.println("Node package: (disabled)");
        } else if (!sdCard.isInitialized()) {
            Serial.println("Node package configured but SD is not initialized: " + configuredNodePackageId);
        } else {
            NodePackageManifest manifest;
            if (sdCard.readNodePackage(configuredNodePackageId, manifest)) {
                Serial.println("Node package: " + manifest.id + " (" + manifest.name + ")");
                Serial.println("Gateway override: " + manifest.gateway.name + " -> " +
                               manifest.gateway.host + ":" + String(manifest.gateway.port));
                if (manifest.recordingLimitMs > 0) {
                    Serial.println("record_ms: " + String(manifest.recordingLimitMs));
                }
            } else {
                Serial.println("Node package missing on SD: " + configuredNodePackageId);
            }
        }
    } else if (cmd.startsWith("node_use,")) {
        String packageId = cmd.substring(strlen("node_use,"));
        packageId.trim();
        if (!activateNodePackage(packageId, true)) {
            Serial.println("Invalid node package. Use node_list first.");
        }
    } else if (cmd.startsWith("node_export,")) {
        int separator = cmd.indexOf(',', strlen("node_export,"));
        if (separator > static_cast<int>(strlen("node_export,"))) {
            if (!sdCard.isInitialized()) {
                Serial.println("SD not initialized");
            } else {
                NodePackageManifest manifest;
                manifest.id = cmd.substring(strlen("node_export,"), separator);
                manifest.name = cmd.substring(separator + 1);
                manifest.id.trim();
                manifest.name.trim();
                manifest.gateway.name = bridgeName;
                manifest.gateway.host = bridgeHost;
                manifest.gateway.port = bridgePort;
                manifest.recordingLimitMs = recordingLimitMs;

                if (sdCard.writeNodePackage(manifest)) {
                    Serial.println("Node package exported to SD: " + manifest.id);
                } else {
                    Serial.println("Failed to export node package");
                }
            }
        } else {
            Serial.println("Format: node_export,<id>,<name>");
        }
    } else if (cmd == "fw_list") {
        sdCard.printFirmwareBinaries(Serial);
    } else if (cmd == "fw_open") {
        openFirmwareInstaller();
    } else if (cmd.startsWith("fw_install,")) {
        int index = cmd.substring(strlen("fw_install,")).toInt() - 1;
        FirmwareBinaryEntry entries[MAX_SD_FIRMWARE_IMAGES];
        const size_t count = sdCard.listFirmwareBinaries(entries, MAX_SD_FIRMWARE_IMAGES);
        if (index < 0 || static_cast<size_t>(index) >= count) {
            Serial.println("Invalid firmware index. Use fw_list first.");
        } else {
            String error;
            Serial.println("Installing firmware: " + entries[index].path);
            if (!installFirmwareBinary(entries[index], error)) {
                Serial.println("Firmware install failed: " + error);
            }
        }
    } else if (cmd.startsWith("gateway_use,")) {
        int slot = cmd.substring(strlen("gateway_use,")).toInt();
        if (!activateGatewaySlot(slot, true)) {
            Serial.println("Invalid gateway slot. Use gateway_list first.");
        }
    } else if (cmd.startsWith("gateway_clear,")) {
        int slot = cmd.substring(strlen("gateway_clear,")).toInt();
        if (nodeConfig.clearGatewayProfile(slot)) {
            loadNodeConfig();
            Serial.println("Gateway slot cleared: " + String(slot));
        } else {
            Serial.println("Failed to clear gateway slot");
        }
    } else if (cmd.startsWith("gateway,")) {
        int p1 = cmd.indexOf(',', 8);
        int p2 = p1 > 0 ? cmd.indexOf(',', p1 + 1) : -1;
        int p3 = p2 > 0 ? cmd.indexOf(',', p2 + 1) : -1;
        if (p1 > 8 && p2 > p1 && p3 > p2) {
            int slot = cmd.substring(8, p1).toInt();
            GatewayProfile profile;
            profile.name = cmd.substring(p1 + 1, p2);
            profile.host = cmd.substring(p2 + 1, p3);
            profile.port = static_cast<uint16_t>(cmd.substring(p3 + 1).toInt());
            profile.name.trim();
            profile.host.trim();

            if (slot >= 0 && slot < NodeConfig::MAX_GATEWAY_PROFILES &&
                nodeConfig.setGatewayProfile(slot, profile)) {
                Serial.println("Gateway profile saved: slot " + String(slot) + " -> " +
                               profile.name + " (" + profile.host + ":" + String(profile.port) + ")");
                loadNodeConfig();
            } else {
                Serial.println("Invalid gateway profile");
            }
        } else {
            Serial.println("Format: gateway,<slot>,<name>,<host>,<port>");
        }
    } else if (cmd.startsWith("bridge,")) {
        int separator = cmd.indexOf(',', 7);
        if (separator > 6) {
            String host = cmd.substring(7, separator);
            host.trim();
            uint16_t port = static_cast<uint16_t>(cmd.substring(separator + 1).toInt());
            if (port > 0) {
                int activeSlot = nodeConfig.getActiveGatewaySlot();
                GatewayProfile profile;
                if (!nodeConfig.getGatewayProfile(activeSlot, profile)) {
                    activeSlot = 0;
                    profile.name = "custom";
                }
                profile.host = host;
                profile.port = port;
                if (profile.name.length() == 0) {
                    profile.name = "custom";
                }
                nodeConfig.setGatewayProfile(activeSlot, profile);
                nodeConfig.setActiveGatewaySlot(activeSlot);
                loadNodeConfig();
                Serial.println("Active gateway updated: " + bridgeName + " -> " +
                               bridgeHost + ":" + String(bridgePort));
                if (wifiProv.isConnected()) {
                    updateState(AGENT_CONNECTING_BRIDGE);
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
    } else if (cmd.startsWith("record_ms,")) {
        uint32_t ms = static_cast<uint32_t>(cmd.substring(strlen("record_ms,")).toInt());
        nodeConfig.setRecordingLimitMs(ms);
        loadNodeConfig();
        Serial.println("Recording limit updated");
    } else if (cmd == "reset") {
        wifiProv.clearCredentials();
        nodeConfig.clearAll();
        Preferences legacyBridgePrefs;
        if (legacyBridgePrefs.begin("bridge", false)) {
            legacyBridgePrefs.clear();
            legacyBridgePrefs.end();
        }
        loadNodeConfig();
        Serial.println("All settings cleared - restart to re-provision");
    } else if (cmd == "status") {
        Serial.println("WiFi: " + String(wifiProv.isConnected() ? "connected" : "not connected"));
        Serial.println("Node package: " +
                       String(configuredNodePackageId.length() > 0 ? configuredNodePackageId : "(disabled)") +
                       String(nodePackageApplied ? " (active)" : ""));
        Serial.println("Gateway: " + bridgeName + " -> " + bridgeHost + ":" + String(bridgePort));
        Serial.println("Bridge link: " + String(serverConnected ? "connected" : "not connected"));
        Serial.println("SD: " + String(sdCard.isInitialized() ? "OK" : "not initialized"));
        Serial.println("Audio buffer: " + String(recordingBytes) + "/" + String(recordingLimitBytes));
        Serial.println("IMU: " + String(imuState.available ? motionStateLabel(imuState.currentMotion) : "not available"));
        nodeConfig.printGatewayProfiles(Serial);
    } else if (cmd == "sd_status") {
        sdCard.printInfo();
    } else if (cmd.length() > 0) {
        Serial.println("Unknown command. Options:");
        Serial.println("  wifi,<ssid>,<password>");
        Serial.println("  scan");
        Serial.println("  wifi_pick,<index>,<password>");
        Serial.println("  wifi_saved");
        Serial.println("  node_list");
        Serial.println("  node_show");
        Serial.println("  node_use,<id|off>");
        Serial.println("  node_export,<id>,<name>");
        Serial.println("  fw_list");
        Serial.println("  fw_open");
        Serial.println("  fw_install,<1-9>");
        Serial.println("  gateway_list");
        Serial.println("  gateway,<slot>,<name>,<host>,<port>");
        Serial.println("  gateway_use,<slot>");
        Serial.println("  gateway_clear,<slot>");
        Serial.println("  bridge,<host>,<port>");
        Serial.println("  record_ms,<1500-6000>");
        Serial.println("  status");
        Serial.println("  sd_status");
        Serial.println("  reset");
    }
}

bool sendJsonMessage(const JsonDocument& doc) {
    if (!serverConnected) {
        return false;
    }
    if (serializeJson(doc, tcp_client) == 0) {
        serverConnected = false;
        return false;
    }
    if (tcp_client.write('\n') != 1) {
        serverConnected = false;
        return false;
    }
    tcp_client.flush();
    if (!tcp_client.connected()) {
        serverConnected = false;
        return false;
    }
    return true;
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
    if (wifiProv.isConnected() && currentState != AGENT_CONNECTING_BRIDGE) {
        updateState(AGENT_CONNECTING_BRIDGE);
    }
}

void failBridgeReconnects() {
    serverConnected = false;
    nextBridgeRetryMs = 0;
    gui->showError("Bridge unavailable");
    updateState(AGENT_ERROR);
}

bool activateGatewaySlot(int slot, bool reconnectNow) {
    if (!nodeConfig.setActiveGatewaySlot(slot)) {
        return false;
    }

    loadNodeConfig();
    Serial.println("Active gateway switched to slot " + String(slot));
    if (configuredNodePackageId.length() > 0 && nodePackageApplied) {
        Serial.println("Runtime is still overridden by node package: " + configuredNodePackageId);
    }

    if (reconnectNow && wifiProv.isConnected()) {
        updateState(AGENT_CONNECTING_BRIDGE);
        if (!connectBridge()) {
            enterBridgeReconnectMode("Bridge unavailable, waiting for retry", false);
        } else {
            updateState(gui->isReplyVisible() ? AGENT_REPLY : AGENT_IDLE);
        }
    }
    return true;
}

bool activateNextGatewayProfile() {
    if (configuredNodePackageId.length() > 0 && nodePackageApplied) {
        Serial.println("Skipping gateway failover because node package is controlling runtime");
        return false;
    }

    const int currentSlot = nodeConfig.getActiveGatewaySlot();
    GatewayProfile profile;

    for (int offset = 1; offset < NodeConfig::MAX_GATEWAY_PROFILES; ++offset) {
        const int slot = (currentSlot + offset) % NodeConfig::MAX_GATEWAY_PROFILES;
        if (!nodeConfig.getGatewayProfile(slot, profile)) {
            continue;
        }
        Serial.println("Switching to backup gateway slot " + String(slot) + ": " +
                       profile.name + " -> " + profile.host + ":" + String(profile.port));
        return activateGatewaySlot(slot, false);
    }

    return false;
}

bool activateNodePackage(const String& packageId, bool reconnectNow) {
    String trimmed = packageId;
    trimmed.trim();

    if (trimmed.length() == 0 || trimmed.equalsIgnoreCase("off") ||
        trimmed.equalsIgnoreCase("none") || trimmed.equalsIgnoreCase("clear")) {
        nodeConfig.clearActiveNodePackageId();
        loadNodeConfig();
        Serial.println("Node package disabled");
    } else {
        if (!sdCard.isInitialized()) {
            return false;
        }

        NodePackageManifest manifest;
        if (!sdCard.readNodePackage(trimmed, manifest)) {
            return false;
        }

        nodeConfig.setActiveNodePackageId(manifest.id);
        loadNodeConfig();
        Serial.println("Node package activated: " + manifest.id + " (" + manifest.name + ")");
    }

    if (reconnectNow && wifiProv.isConnected()) {
        updateState(AGENT_CONNECTING_BRIDGE);
        if (!connectBridge()) {
            enterBridgeReconnectMode("Bridge unavailable, waiting for retry", false);
        } else {
            updateState(gui->isReplyVisible() ? AGENT_REPLY : AGENT_IDLE);
        }
    }

    return true;
}

void setupImuTelemetry() {
    auto imuType = M5.Imu.getType();
    imuState.available = imuType != m5::imu_none;
    if (!imuState.available) {
        Serial.println("IMU not available on this node");
        return;
    }

    const char* imuName = "unknown";
    switch (imuType) {
        case m5::imu_sh200q:  imuName = "sh200q"; break;
        case m5::imu_mpu6050: imuName = "mpu6050"; break;
        case m5::imu_mpu6886: imuName = "mpu6886"; break;
        case m5::imu_mpu9250: imuName = "mpu9250"; break;
        case m5::imu_bmi270:  imuName = "bmi270"; break;
        default: break;
    }
    Serial.println("IMU ready: " + String(imuName));
}

void updateImuTelemetry() {
    if (!imuState.available) {
        return;
    }

    const uint32_t now = millis();
    if (now - imuState.lastSampleMs < IMU_SAMPLE_INTERVAL_MS) {
        return;
    }
    imuState.lastSampleMs = now;

    if (!M5.Imu.update()) {
        return;
    }

    auto data = M5.Imu.getImuData();
    imuState.ax = data.accel.x;
    imuState.ay = data.accel.y;
    imuState.az = data.accel.z;
    imuState.gx = data.gyro.x;
    imuState.gy = data.gyro.y;
    imuState.gz = data.gyro.z;
    imuState.accelNorm = sqrtf((imuState.ax * imuState.ax) +
                               (imuState.ay * imuState.ay) +
                               (imuState.az * imuState.az));
    imuState.gyroNorm = sqrtf((imuState.gx * imuState.gx) +
                              (imuState.gy * imuState.gy) +
                              (imuState.gz * imuState.gz));

    float confidence = 0.0f;
    MotionState motion = classifyMotion(imuState.accelNorm, imuState.gyroNorm, &confidence);
    imuState.currentMotion = motion;
    imuState.confidence = confidence;
    imuState.lastReportedMotion = motion;
}

bool sendImuSnapshot(const char* requestId) {
    if (!imuState.available || !serverConnected) {
        return false;
    }

    DynamicJsonDocument stateDoc(448);
    stateDoc["type"] = "sensor_state";
    stateDoc["sensor"] = "imu";
    stateDoc["requested"] = true;
    if (requestId && requestId[0] != '\0') {
        stateDoc["requestId"] = requestId;
    }
    stateDoc["motion"] = motionStateLabel(imuState.currentMotion);
    stateDoc["confidence"] = imuState.confidence;
    stateDoc["accelNorm"] = imuState.accelNorm;
    stateDoc["gyroNorm"] = imuState.gyroNorm;
    stateDoc["ax"] = imuState.ax;
    stateDoc["ay"] = imuState.ay;
    stateDoc["az"] = imuState.az;
    stateDoc["gx"] = imuState.gx;
    stateDoc["gy"] = imuState.gy;
    stateDoc["gz"] = imuState.gz;
    if (!sendJsonMessage(stateDoc)) {
        return false;
    }

    Serial.println("IMU snapshot sent on request");
    return true;
}

void importWifiProfilesFromActiveNodePackage() {
    if (!sdCard.isInitialized()) {
        return;
    }
    if (configuredNodePackageId.length() == 0) {
        return;
    }

    NodePackageManifest manifest;
    if (!sdCard.readNodePackage(configuredNodePackageId, manifest)) {
        return;
    }
    if (manifest.wifiProfileCount == 0) {
        return;
    }

    // Active node package should own the runtime WiFi set, so stale saved profiles
    // don't keep the device stuck cycling through unrelated networks.
    wifiProv.importProfiles(manifest.wifiProfiles, manifest.wifiProfileCount, true);
    Serial.println("Imported WiFi profiles from node package: " +
                   manifest.id + " (" + String(manifest.wifiProfileCount) + ")");
}

void autoSelectDefaultNodePackage() {
    if (!sdCard.isInitialized()) {
        return;
    }
    if (configuredNodePackageId.length() > 0) {
        return;
    }

    NodePackageManifest manifest;
    if (!sdCard.readNodePackage(DEFAULT_NODE_PACKAGE_ID, manifest)) {
        return;
    }

    nodeConfig.setActiveNodePackageId(manifest.id);
    loadNodeConfig();
    Serial.println("Auto-activated default node package: " + manifest.id);
}

void drawWifiProvisioningScreen() {
    M5Cardputer.Display.fillScreen(TFT_BLACK);
    drawUiTextLine("WiFi Setup", 5, 4, TFT_YELLOW);

    if (wifiProvisionUi.mode == WIFI_PROV_SCAN_LIST) {
        drawUiTextLine("1-9 pick  Enter connect", 6, 20, TFT_DARKGREY);

        if (wifiProvisionUi.scanCount == 0) {
            drawUiTextLine("No SSID found nearby", 6, 46, TFT_WHITE);
        } else {
            const int visibleRows = 4;
            int start = 0;
            if (wifiProvisionUi.selectedIndex >= visibleRows) {
                start = wifiProvisionUi.selectedIndex - visibleRows + 1;
            }

            for (int row = 0; row < visibleRows; ++row) {
                const int index = start + row;
                if (index >= wifiProvisionUi.scanCount) {
                    break;
                }

                String ssid;
                int32_t rssi = 0;
                bool open = false;
                bool saved = false;
                if (!wifiProv.getScannedNetwork(index, ssid, rssi, open, saved)) {
                    continue;
                }

                const bool selected = index == wifiProvisionUi.selectedIndex;
                String line = String(index + 1) + ". " + ssid;
                if (saved) {
                    line += " [saved]";
                } else if (open) {
                    line += " [open]";
                }
                line = clipUtf8Text(line, 18);

                const int y = 36 + row * 14;
                drawUiTextLine(selected ? ">" : " ", 4, y, selected ? TFT_CYAN : TFT_WHITE);
                drawUiTextLine(line, 12, y, selected ? TFT_CYAN : TFT_WHITE, true);
            }
        }

        drawUiTextLine("m manual  Del rescan", 6, 104, TFT_DARKGREY);
        drawUiTextLine("Tab cancel", 6, 116, TFT_DARKGREY);
    } else {
        const bool enteringSsid = wifiProvisionUi.mode == WIFI_PROV_MANUAL_SSID;
        const String title = enteringSsid ? "Manual SSID" :
                             (wifiProvisionUi.mode == WIFI_PROV_MANUAL_PASSWORD ? "Manual Password" : "WiFi Password");
        drawUiTextLine(title, 6, 22, TFT_CYAN);

        String target = wifiProvisionUi.targetSsid;
        target = clipUtf8Text(target, 18);
        if (!enteringSsid && target.length() > 0) {
            drawUiTextLine(target, 6, 38, TFT_WHITE, true);
        }

        String shown = wifiProvisionUi.inputBuffer;
        if (!enteringSsid) {
            String masked;
            masked.reserve(shown.length());
            for (size_t i = 0; i < shown.length(); ++i) {
                masked += '*';
            }
            shown = masked;
        }
        if (shown.length() == 0) {
            shown = enteringSsid ? "Type SSID" : "Type password";
        } else {
            shown += "_";
        }
        shown = clipUtf8Text(shown, 22);
        drawUiTextLine(shown, 6, 60, TFT_GREEN, enteringSsid);
        drawUiTextLine("Enter save/connect", 6, 104, TFT_DARKGREY);
        drawUiTextLine("Tab back  Del erase", 6, 116, TFT_DARKGREY);
    }

    String status = wifiProvisionUi.status;
    status = clipUtf8Text(status, 20);
    drawUiTextLine(status, 6, 88, TFT_YELLOW, true);
}

void refreshWifiProvisioningScan(const String& reason) {
    wifiProvisionUi.scanCount = static_cast<uint8_t>(wifiProv.scanNetworks(false));
    if (wifiProvisionUi.selectedIndex >= wifiProvisionUi.scanCount) {
        wifiProvisionUi.selectedIndex = 0;
    }
    wifiProvisionUi.status = reason.length() > 0 ? reason :
                             (wifiProvisionUi.scanCount > 0 ? "Choose WiFi or press m" : "No nearby WiFi");
    drawWifiProvisioningScreen();
}

void openWifiProvisioningUi(const String& reason) {
    wifiProvisionUi.active = true;
    wifiProvisionUi.mode = WIFI_PROV_SCAN_LIST;
    wifiProvisionUi.selectedIndex = 0;
    wifiProvisionUi.targetSsid = "";
    wifiProvisionUi.inputBuffer = "";
    updateState(AGENT_PROVISIONING);
    wifiProv.startProvisioning();
    wifiProvisionUi.scanCount = wifiProv.getScannedCount();
    wifiProvisionUi.status = reason.length() > 0 ? reason :
                             (wifiProvisionUi.scanCount > 0 ? "Choose WiFi or press m" : "No nearby WiFi");
    drawWifiProvisioningScreen();
}

bool connectUsingCurrentWifiProfiles() {
    gui->setState(AGENT_CONNECTING_WIFI);
    if (!wifiProv.connect()) {
        wifiProvisionUi.active = true;
        wifiProvisionUi.mode = WIFI_PROV_SCAN_LIST;
        refreshWifiProvisioningScan("Saved WiFi failed");
        return false;
    }

    wifiProvisionUi.active = false;
    wifiProvisionUi.inputBuffer = "";
    wifiProvisionUi.targetSsid = "";
    Serial.println("WiFi connected: " + wifiProv.getIP());
    ensureAudioReady();
    updateState(AGENT_CONNECTING_BRIDGE);
    if (!connectBridge()) {
        enterBridgeReconnectMode("Bridge unavailable, waiting for retry", false);
    } else {
        updateState(AGENT_IDLE);
    }
    return true;
}

bool connectUsingSelectedScannedNetwork() {
    if (wifiProvisionUi.scanCount == 0) {
        wifiProvisionUi.status = "No SSID to connect";
        drawWifiProvisioningScreen();
        return false;
    }

    String ssid;
    int32_t rssi = 0;
    bool open = false;
    bool saved = false;
    if (!wifiProv.getScannedNetwork(wifiProvisionUi.selectedIndex, ssid, rssi, open, saved)) {
        wifiProvisionUi.status = "Invalid SSID";
        drawWifiProvisioningScreen();
        return false;
    }

    if (saved) {
        gui->setState(AGENT_CONNECTING_WIFI);
        if (wifiProv.connectSavedSsid(ssid)) {
            wifiProvisionUi.active = false;
            ensureAudioReady();
            updateState(AGENT_CONNECTING_BRIDGE);
            if (!connectBridge()) {
                enterBridgeReconnectMode("Bridge unavailable, waiting for retry", false);
            } else {
                updateState(AGENT_IDLE);
            }
            return true;
        }
        wifiProvisionUi.mode = WIFI_PROV_PASSWORD;
        wifiProvisionUi.targetSsid = ssid;
        wifiProvisionUi.inputBuffer = "";
        wifiProvisionUi.status = "Saved password failed, re-enter";
        updateState(AGENT_PROVISIONING);
        drawWifiProvisioningScreen();
        return false;
    }

    if (open) {
        gui->setState(AGENT_CONNECTING_WIFI);
        if (wifiProv.connectWithCredentials(ssid, "", true)) {
            wifiProvisionUi.active = false;
            ensureAudioReady();
            updateState(AGENT_CONNECTING_BRIDGE);
            if (!connectBridge()) {
                enterBridgeReconnectMode("Bridge unavailable, waiting for retry", false);
            } else {
                updateState(AGENT_IDLE);
            }
            return true;
        }
        wifiProvisionUi.status = "Open WiFi connect failed";
        updateState(AGENT_PROVISIONING);
        drawWifiProvisioningScreen();
        return false;
    }

    wifiProvisionUi.mode = WIFI_PROV_PASSWORD;
    wifiProvisionUi.targetSsid = ssid;
    wifiProvisionUi.inputBuffer = "";
    wifiProvisionUi.status = "Enter password";
    drawWifiProvisioningScreen();
    return false;
}

bool connectUsingManualWifiCredentials() {
    String ssid = wifiProvisionUi.targetSsid;
    ssid.trim();
    if (ssid.length() == 0) {
        wifiProvisionUi.status = "SSID required";
        drawWifiProvisioningScreen();
        return false;
    }

    gui->setState(AGENT_CONNECTING_WIFI);
    if (wifiProv.connectWithCredentials(ssid, wifiProvisionUi.inputBuffer, true)) {
        wifiProvisionUi.active = false;
        wifiProvisionUi.inputBuffer = "";
        wifiProvisionUi.targetSsid = "";
        ensureAudioReady();
        updateState(AGENT_CONNECTING_BRIDGE);
        if (!connectBridge()) {
            enterBridgeReconnectMode("Bridge unavailable, waiting for retry", false);
        } else {
            updateState(AGENT_IDLE);
        }
        return true;
    }

    wifiProvisionUi.mode = WIFI_PROV_SCAN_LIST;
    wifiProvisionUi.inputBuffer = "";
    wifiProvisionUi.status = "WiFi connect failed";
    updateState(AGENT_PROVISIONING);
    drawWifiProvisioningScreen();
    return false;
}

void handleWifiProvisioningInput(const Keyboard_Class::KeysState& status) {
    if (!wifiProvisionUi.active) {
        return;
    }
    bool redraw = false;

    if (wifiProvisionUi.mode == WIFI_PROV_SCAN_LIST) {
        uint8_t chosenIndex = 0;
        if (readDigitSelection(status, wifiProvisionUi.scanCount, chosenIndex)) {
            wifiProvisionUi.selectedIndex = chosenIndex;
            wifiProvisionUi.status = "Selected " + String(chosenIndex + 1);
            redraw = true;
        }

        if (status.tab) {
            wifiProvisionUi.status = "Waiting for WiFi setup";
            drawWifiProvisioningScreen();
            return;
        }

        if (status.del) {
            refreshWifiProvisioningScan("Rescanned");
            return;
        }

        for (char c : status.word) {
            if (c == 'm' || c == 'M') {
                wifiProvisionUi.mode = WIFI_PROV_MANUAL_SSID;
                wifiProvisionUi.targetSsid = "";
                wifiProvisionUi.inputBuffer = "";
                wifiProvisionUi.status = "Type SSID";
                redraw = true;
            } else if ((c == ',' || c == 'j' || c == 'J') && wifiProvisionUi.scanCount > 0) {
                wifiProvisionUi.selectedIndex =
                    wifiProvisionUi.selectedIndex == 0 ? wifiProvisionUi.scanCount - 1 : wifiProvisionUi.selectedIndex - 1;
                redraw = true;
            } else if ((c == '.' || c == 'k' || c == 'K') && wifiProvisionUi.scanCount > 0) {
                wifiProvisionUi.selectedIndex =
                    static_cast<uint8_t>((wifiProvisionUi.selectedIndex + 1) % wifiProvisionUi.scanCount);
                redraw = true;
            }
        }

        if (M5Cardputer.Keyboard.isKeyPressed('m') || M5Cardputer.Keyboard.isKeyPressed('M')) {
            wifiProvisionUi.mode = WIFI_PROV_MANUAL_SSID;
            wifiProvisionUi.targetSsid = "";
            wifiProvisionUi.inputBuffer = "";
            wifiProvisionUi.status = "Type SSID";
            redraw = true;
        }

        if (status.enter) {
            connectUsingSelectedScannedNetwork();
            return;
        }
    } else {
        if (status.tab) {
            if (wifiProvisionUi.mode == WIFI_PROV_MANUAL_PASSWORD) {
                wifiProvisionUi.mode = WIFI_PROV_MANUAL_SSID;
                wifiProvisionUi.inputBuffer = wifiProvisionUi.targetSsid;
                wifiProvisionUi.targetSsid = "";
                wifiProvisionUi.status = "Edit SSID";
            } else {
                wifiProvisionUi.mode = WIFI_PROV_SCAN_LIST;
                wifiProvisionUi.inputBuffer = "";
                wifiProvisionUi.status = "Back to WiFi list";
            }
            redraw = true;
        } else {
            if (status.del && !wifiProvisionUi.inputBuffer.isEmpty()) {
                wifiProvisionUi.inputBuffer.remove(wifiProvisionUi.inputBuffer.length() - 1);
                redraw = true;
            }

            for (char c : status.word) {
                if (c < 32 || c > 126) {
                    continue;
                }
                if (wifiProvisionUi.inputBuffer.length() >= 64) {
                    break;
                }
                wifiProvisionUi.inputBuffer += c;
                redraw = true;
            }

            if (status.enter) {
                if (wifiProvisionUi.mode == WIFI_PROV_MANUAL_SSID) {
                    String ssid = wifiProvisionUi.inputBuffer;
                    ssid.trim();
                    if (ssid.length() == 0) {
                        wifiProvisionUi.status = "SSID required";
                    } else {
                        wifiProvisionUi.targetSsid = ssid;
                        wifiProvisionUi.inputBuffer = "";
                        wifiProvisionUi.mode = WIFI_PROV_MANUAL_PASSWORD;
                        wifiProvisionUi.status = "Type password, Enter connect";
                    }
                    redraw = true;
                } else {
                    connectUsingManualWifiCredentials();
                    return;
                }
            }
        }
    }

    if (redraw) {
        drawWifiProvisioningScreen();
    }
}

String firmwareDisplayName(const FirmwareBinaryEntry& entry) {
    String label = entry.name.length() > 0 ? entry.name : entry.path;
    if (entry.projectName.length() > 0 && entry.projectName != entry.name) {
        label += " ";
        label += entry.projectName;
    }
    if (entry.version.length() > 0) {
        label += " v";
        label += entry.version;
    }
    if (label.length() > 32) {
        label = label.substring(0, 30) + "..";
    }
    return label;
}

bool loadFirmwareInstallerEntries() {
    firmwareInstaller.count = static_cast<uint8_t>(
        sdCard.listFirmwareBinaries(firmwareInstaller.entries, MAX_SD_FIRMWARE_IMAGES));
    if (firmwareInstaller.count == 0) {
        firmwareInstaller.selectedIndex = 0;
        firmwareInstaller.installArmed = false;
        firmwareInstaller.status = "No OTA firmware on SD";
        return false;
    }

    if (firmwareInstaller.selectedIndex >= firmwareInstaller.count) {
        firmwareInstaller.selectedIndex = 0;
    }
    firmwareInstaller.installArmed = false;
    firmwareInstaller.status = "Select 1-9, Enter confirm";
    return true;
}

void drawFirmwareInstallerScreen() {
    M5Cardputer.Display.fillScreen(TFT_BLACK);
    M5Cardputer.Display.setTextColor(TFT_GREEN);
    M5Cardputer.Display.setTextSize(2);
    M5Cardputer.Display.drawString("FW Installer", 5, 4);

    M5Cardputer.Display.setTextSize(1);
    M5Cardputer.Display.setTextColor(TFT_DARKGREY);
    M5Cardputer.Display.drawString("TF OTA app images", 6, 24);

    if (firmwareInstaller.count == 0) {
        M5Cardputer.Display.setTextColor(TFT_YELLOW);
        M5Cardputer.Display.drawString("No compatible .bin found", 6, 46);
        M5Cardputer.Display.setTextColor(TFT_DARKGREY);
        M5Cardputer.Display.drawString("Tab exit / Del rescan", 6, 114);
        return;
    }

    const int visibleRows = 5;
    int start = 0;
    if (firmwareInstaller.selectedIndex >= visibleRows) {
        start = firmwareInstaller.selectedIndex - visibleRows + 1;
    }

    for (int row = 0; row < visibleRows; ++row) {
        const int index = start + row;
        if (index >= firmwareInstaller.count) {
            break;
        }

        const bool selected = index == firmwareInstaller.selectedIndex;
        const int y = 40 + row * 13;
        String line = String(index + 1) + ". " + firmwareDisplayName(firmwareInstaller.entries[index]);
        M5Cardputer.Display.setTextColor(selected ? TFT_CYAN : TFT_WHITE);
        M5Cardputer.Display.drawString(selected ? ">" : " ", 4, y);
        M5Cardputer.Display.drawString(line, 12, y);
    }

    const FirmwareBinaryEntry& selected = firmwareInstaller.entries[firmwareInstaller.selectedIndex];
    String meta = "[" + String((selected.sizeBytes + 1023) / 1024) + "KB]";
    if (selected.projectName.length() > 0) {
        meta += " ";
        meta += selected.projectName;
    }
    if (meta.length() > 34) {
        meta = meta.substring(0, 32) + "..";
    }
    M5Cardputer.Display.setTextColor(TFT_YELLOW);
    M5Cardputer.Display.drawString(meta, 6, 108);

    String status = firmwareInstaller.status;
    if (status.length() > 34) {
        status = status.substring(0, 32) + "..";
    }
    M5Cardputer.Display.setTextColor(TFT_DARKGREY);
    M5Cardputer.Display.drawString(status, 6, 118);
}

void openFirmwareInstaller() {
    if (!sdCard.isInitialized()) {
        gui->showError("TF card not ready");
        updateState(AGENT_ERROR);
        return;
    }

    firmwareInstaller.active = true;
    firmwareInstaller.installing = false;
    firmwareInstaller.installArmed = false;
    loadFirmwareInstallerEntries();
    updateState(AGENT_INSTALLER);
    drawFirmwareInstallerScreen();
    Serial.println("Firmware installer opened");
}

void closeFirmwareInstaller() {
    if (!firmwareInstaller.active) {
        return;
    }
    firmwareInstaller.active = false;
    firmwareInstaller.installArmed = false;
    firmwareInstaller.installing = false;
    firmwareInstaller.status = "";
    updateState(gui->isReplyVisible() ? AGENT_REPLY : AGENT_IDLE);
    Serial.println("Firmware installer closed");
}

bool installFirmwareBinary(const FirmwareBinaryEntry& entry, String& error) {
    if (!sdCard.isInitialized()) {
        error = "TF card not ready";
        return false;
    }

    FirmwareBinaryEntry verified;
    if (!sdCard.readFirmwareBinaryInfo(entry.path, verified)) {
        error = "Unsupported .bin";
        return false;
    }

    File f = SD.open(entry.path.c_str(), FILE_READ);
    if (!f || f.isDirectory()) {
        if (f) {
            f.close();
        }
        error = "Cannot open .bin";
        return false;
    }

    tcp_client.stop();
    serverConnected = false;
    pendingPcmBytes = 0;
    pendingDiscardBytes = 0;
    mic.stop();
    player.stop();

    if (!Update.begin(f.size(), U_FLASH)) {
        error = Update.errorString();
        f.close();
        return false;
    }

    const size_t expected = f.size();
    const size_t written = Update.writeStream(f);
    f.close();
    if (written != expected) {
        Update.abort();
        error = "Write incomplete";
        return false;
    }
    if (!Update.end(true)) {
        error = Update.errorString();
        return false;
    }

    firmwareInstaller.status = "Flash done, rebooting";
    drawFirmwareInstallerScreen();
    delay(800);
    ESP.restart();
    return true;
}

void handleFirmwareInstallerInput(const Keyboard_Class::KeysState& status) {
    if (!firmwareInstaller.active) {
        return;
    }
    bool redraw = false;

    if (status.tab) {
        closeFirmwareInstaller();
        return;
    }

    if (status.del) {
        loadFirmwareInstallerEntries();
        redraw = true;
    }

    for (char c : status.word) {
        if (c >= '1' && c <= '9') {
            const uint8_t index = static_cast<uint8_t>(c - '1');
            if (index < firmwareInstaller.count) {
                firmwareInstaller.selectedIndex = index;
                firmwareInstaller.installArmed = false;
                firmwareInstaller.status = "Press Enter twice to flash";
                redraw = true;
            }
        } else if ((c == ',' || c == 'j' || c == 'J') && firmwareInstaller.count > 0) {
            firmwareInstaller.selectedIndex =
                firmwareInstaller.selectedIndex == 0 ? firmwareInstaller.count - 1 : firmwareInstaller.selectedIndex - 1;
            firmwareInstaller.installArmed = false;
            firmwareInstaller.status = "Selection moved";
            redraw = true;
        } else if ((c == '.' || c == 'k' || c == 'K') && firmwareInstaller.count > 0) {
            firmwareInstaller.selectedIndex =
                static_cast<uint8_t>((firmwareInstaller.selectedIndex + 1) % firmwareInstaller.count);
            firmwareInstaller.installArmed = false;
            firmwareInstaller.status = "Selection moved";
            redraw = true;
        }
    }

    if (status.enter) {
        if (firmwareInstaller.count == 0) {
            firmwareInstaller.status = "No installable firmware";
            redraw = true;
        } else if (!firmwareInstaller.installArmed) {
            firmwareInstaller.installArmed = true;
            firmwareInstaller.status = "Press Enter again to flash";
            redraw = true;
        } else {
            firmwareInstaller.installing = true;
            firmwareInstaller.status = "Flashing " +
                                       firmwareInstaller.entries[firmwareInstaller.selectedIndex].name;
            drawFirmwareInstallerScreen();
            String error;
            if (!installFirmwareBinary(firmwareInstaller.entries[firmwareInstaller.selectedIndex], error)) {
                firmwareInstaller.installing = false;
                firmwareInstaller.installArmed = false;
                firmwareInstaller.status = "Flash failed: " + error;
                redraw = true;
            }
        }
    }

    if (redraw) {
        drawFirmwareInstallerScreen();
    }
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
    setupImuTelemetry();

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

    loadNodeConfig();
    autoSelectDefaultNodePackage();
    importWifiProfilesFromActiveNodePackage();

    if (wifiProv.hasCredentials()) {
        if (!connectUsingCurrentWifiProfiles()) {
            Serial.println("WiFi connect failed, opening provisioning UI");
            openWifiProvisioningUi("Saved WiFi failed");
        }
    } else {
        Serial.println("No WiFi credentials, opening provisioning UI");
        openWifiProvisioningUi("No saved WiFi");
    }

    Serial.println("Agent node ready");
}

void loop() {
    M5Cardputer.update();
    updateImuTelemetry();

    if (Serial.available() > 0) {
        String cmd = Serial.readStringUntil('\n');
        cmd.trim();
        if (cmd.length() > 0) {
            handleSerialCommand(cmd);
        }
    }

    gui->update();
    handleKeyboardComposer();

    if (currentState == AGENT_PROVISIONING) {
        delay(20);
        return;
    }

    if (!serverConnected && wifiProv.isConnected() && currentState == AGENT_CONNECTING_BRIDGE) {
        uint32_t now = millis();
        if (static_cast<int32_t>(now - nextBridgeRetryMs) >= 0) {
            if (connectBridge()) {
                bridgeRetryCount = 0;
                updateState(gui->isReplyVisible() ? AGENT_REPLY : AGENT_IDLE);
            } else if (bridgeRetryCount >= MAX_BRIDGE_RETRIES) {
                if (activateNextGatewayProfile()) {
                    bridgeRetryCount = 0;
                    nextBridgeRetryMs = millis();
                } else {
                    Serial.println("Bridge retry limit reached");
                    failBridgeReconnects();
                }
            } else {
                nextBridgeRetryMs = millis() + BRIDGE_RETRY_MS;
            }
        }
    }

    bool keyDown = M5Cardputer.BtnA.isPressed();

    if (M5Cardputer.BtnA.wasPressed() &&
        (currentState == AGENT_IDLE || currentState == AGENT_REPLY) &&
        !gui->isComposerVisible()) {
        recordingBytes = 0;
        pendingPcmBytes = 0;
        keyReleaseSinceMs = 0;
        gui->hideReply();
        mic.start();
        updateState(AGENT_LISTENING);
    }
    keyWasPressed = keyDown;

    if (currentState == AGENT_LISTENING) {
        if (keyDown) {
            keyReleaseSinceMs = 0;
        }

        size_t remaining = 0;
        if (recordingBytes < recordingLimitBytes) {
            remaining = recordingLimitBytes - recordingBytes;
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

        if (recordingBytes >= recordingLimitBytes) {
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
    Serial.println("Connecting to gateway [" + bridgeName + "]: " +
                   bridgeHost + ":" + String(bridgePort));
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
    Serial.println("Gateway connected");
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

bool sendTextInput(const String& text) {
    if (!serverConnected) {
        return false;
    }

    String trimmed = text;
    trimmed.trim();
    if (trimmed.length() == 0) {
        return false;
    }

    DynamicJsonDocument doc(256 + trimmed.length() * 2);
    doc["type"] = "text_input";
    doc["text"] = trimmed;
    const bool ok = sendJsonMessage(doc);
    if (ok) {
        Serial.println("Sent text input: " + trimmed);
    }
    return ok;
}

void refreshComposerUi() {
    if (textInputBuffer.length() == 0) {
        gui->hideComposer();
        return;
    }
    gui->showComposer(textInputBuffer);
}

void handleKeyboardComposer() {
    if (!M5Cardputer.Keyboard.isChange() || !M5Cardputer.Keyboard.isPressed()) {
        return;
    }

    auto& status = M5Cardputer.Keyboard.keysState();

    if (firmwareInstaller.active) {
        handleFirmwareInstallerInput(status);
        return;
    }

    if (currentState == AGENT_PROVISIONING || wifiProvisionUi.active) {
        handleWifiProvisioningInput(status);
        return;
    }
    if ((currentState == AGENT_IDLE || currentState == AGENT_REPLY) &&
        !gui->isComposerVisible() &&
        status.fn) {
        for (char c : status.word) {
            if (c == 'i' || c == 'I') {
                openFirmwareInstaller();
                return;
            }
        }
    }

    if (!(currentState == AGENT_IDLE || currentState == AGENT_REPLY)) {
        return;
    }
    bool changed = false;

    if (status.tab) {
        textInputBuffer = "";
        gui->hideComposer();
        return;
    }

    if (status.del && !textInputBuffer.isEmpty()) {
        textInputBuffer.remove(textInputBuffer.length() - 1);
        changed = true;
    }

    for (char c : status.word) {
        if (c < 32 || c > 126) {
            continue;
        }
        if (textInputBuffer.length() >= MAX_TEXT_INPUT_CHARS) {
            break;
        }
        textInputBuffer += c;
        changed = true;
    }

    if (status.enter) {
        String outgoing = textInputBuffer;
        outgoing.trim();
        if (outgoing.length() > 0) {
            gui->hideComposer();
            textInputBuffer = "";
            updateState(AGENT_THINKING);
            if (!sendTextInput(outgoing)) {
                enterBridgeReconnectMode("Text send failed, reconnecting bridge", true);
            }
            return;
        }
        textInputBuffer = "";
        gui->hideComposer();
        return;
    }

    if (changed) {
        gui->hideReply();
        refreshComposerUi();
    }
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
            updateState(gui->isReplyVisible() ? AGENT_REPLY : AGENT_IDLE);
        }
    }
    else if (strcmp(type, "pcm") == 0) {
        mic.stop();
        player.stop();
        speakingStartMs = 0;
        pendingPcmBytes = 0;
        pendingDiscardBytes = doc["len"] | 0;
        updateState(gui->isReplyVisible() ? AGENT_REPLY : AGENT_IDLE);
    }
    else if (strcmp(type, "text") == 0) {
        String text = doc["text"].as<String>();
        gui->showReply(text);
        replyShowMs = 0;
        updateState(AGENT_REPLY);
    }
    else if (strcmp(type, "done") == 0) {
        speakingStartMs = 0;
        replyShowMs = 0;
        pendingPcmBytes = 0;
        pendingDiscardBytes = 0;
        player.stop();
        updateState(gui->isReplyVisible() ? AGENT_REPLY : AGENT_IDLE);
    }
    else if (strcmp(type, "sensor_request") == 0) {
        const char* sensor = doc["sensor"] | "";
        if (strcmp(sensor, "imu") == 0) {
            imuState.lastSampleMs = 0;
            updateImuTelemetry();
            const char* requestId = doc["requestId"] | "";
            if (!sendImuSnapshot(requestId)) {
                Serial.println("Failed to send requested IMU snapshot");
            }
        }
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
