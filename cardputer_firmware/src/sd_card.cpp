/**
 * sd_card.cpp - SD Card interface implementation
 */
#include "sd_card.h"
#include <ArduinoJson.h>
#include <esp_app_format.h>

namespace {

static constexpr size_t MAX_FIRMWARE_SCAN_DEPTH = 4;

String basenameFromPath(const String& path) {
    const int slash = path.lastIndexOf('/');
    if (slash >= 0 && slash + 1 < static_cast<int>(path.length())) {
        return path.substring(slash + 1);
    }
    return path;
}

String trimCopy(String value) {
    value.trim();
    return value;
}

uint32_t normalizeRecordingLimit(uint32_t value) {
    if (value == 0) {
        return 0;
    }
    if (value < NodeConfig::MIN_RECORDING_MS) {
        return NodeConfig::MIN_RECORDING_MS;
    }
    if (value > NodeConfig::MAX_RECORDING_MS) {
        return NodeConfig::MAX_RECORDING_MS;
    }
    return value;
}

bool endsWithIgnoreCase(const String& value, const char* suffix) {
    if (!suffix) {
        return false;
    }
    String lowerValue = value;
    lowerValue.toLowerCase();
    String lowerSuffix = suffix;
    lowerSuffix.toLowerCase();
    return lowerValue.endsWith(lowerSuffix);
}

bool isHiddenPath(const String& path) {
    if (path.length() == 0) {
        return true;
    }
    if (path.startsWith("/.")) {
        return true;
    }
    return path.indexOf("/.") >= 0;
}

String sanitizedCString(const char* value, size_t maxLen) {
    String out;
    out.reserve(maxLen);
    for (size_t i = 0; i < maxLen; ++i) {
        char c = value[i];
        if (c == '\0') {
            break;
        }
        if (c >= 32 && c <= 126) {
            out += c;
        }
    }
    out.trim();
    return out;
}

String shortFirmwareName(const String& path) {
    String name = basenameFromPath(path);
    if (name.endsWith(".bin")) {
        name.remove(name.length() - 4);
    }
    return name;
}

}  // namespace

SDCardManager sdCard;

bool SDCardManager::begin() {
    SPI.begin(SD_SPI_SCK_PIN, SD_SPI_MISO_PIN, SD_SPI_MOSI_PIN, SD_SPI_CS_PIN);

    if (!SD.begin(SD_SPI_CS_PIN, SPI, 25000000)) {
        Serial.println("[SD] Init failed");
        return false;
    }

    uint8_t cardType = SD.cardType();
    if (cardType == CARD_NONE) {
        Serial.println("[SD] No card attached");
        return false;
    }

    const char* typeStr = "UNKNOWN";
    if (cardType == CARD_MMC)  typeStr = "MMC";
    else if (cardType == CARD_SD)  typeStr = "SDSC";
    else if (cardType == CARD_SDHC) typeStr = "SDHC";

    uint64_t cardSize = SD.cardSize() / (1024 * 1024);
    Serial.printf("[SD] Type: %s, Size: %lluMB\n", typeStr, cardSize);

    ensureDirs();
    _initialized = true;
    return true;
}

void SDCardManager::ensureDirs() {
    SD.mkdir(SD_AUDIO_DIR);
    SD.mkdir(SD_LOGS_DIR);
    SD.mkdir(SD_CONFIG_DIR);
    SD.mkdir(SD_NODES_DIR);
}

bool SDCardManager::writeAudio(const String& filename, const uint8_t* data, size_t len) {
    if (!_initialized) return false;
    String path = String(SD_AUDIO_DIR) + "/" + filename;
    File f = SD.open(path.c_str(), FILE_WRITE);
    if (!f) return false;
    size_t written = f.write(data, len);
    f.close();
    Serial.printf("[SD] Wrote audio %d bytes -> %s\n", written, path.c_str());
    return written == len;
}

bool SDCardManager::appendLog(const String& tag, const String& msg) {
    if (!_initialized) return false;
    char timestamp[32];
    time_t now = millis();  // uptime since no RTC
    snprintf(timestamp, sizeof(timestamp), "%lu", now);
    String line = "[" + String(timestamp) + "][" + tag + "] " + msg + "\n";
    String path = String(SD_LOGS_DIR) + "/agent.log";
    File f = SD.open(path.c_str(), FILE_APPEND);
    if (!f) return false;
    f.print(line);
    f.close();
    return true;
}

bool SDCardManager::writeConfig(const String& key, const String& value) {
    if (!_initialized) return false;
    String path = String(SD_CONFIG_DIR) + "/" + key + ".txt";
    File f = SD.open(path.c_str(), FILE_WRITE);
    if (!f) return false;
    f.print(value);
    f.close();
    return true;
}

bool SDCardManager::readConfig(const String& key, String& outValue) {
    if (!_initialized) return false;
    String path = String(SD_CONFIG_DIR) + "/" + key + ".txt";
    File f = SD.open(path.c_str(), FILE_READ);
    if (!f) return false;
    outValue = f.readString();
    f.close();
    outValue.trim();
    return true;
}

bool SDCardManager::readNodePackageFile(const String& path,
                                        const String& fallbackId,
                                        NodePackageManifest& manifest) {
    if (!_initialized) {
        return false;
    }

    File f = SD.open(path.c_str(), FILE_READ);
    if (!f) {
        return false;
    }

    const String json = f.readString();
    f.close();

    DynamicJsonDocument doc(2048);
    DeserializationError err = deserializeJson(doc, json);
    if (err) {
        Serial.printf("[SD] Invalid node package JSON: %s (%s)\n",
                      path.c_str(), err.c_str());
        return false;
    }

    manifest = NodePackageManifest{};
    manifest.id = trimCopy(doc["id"] | fallbackId);
    manifest.name = trimCopy(doc["name"] | manifest.id);

    JsonVariant gateway = doc["gateway"];
    if (gateway.is<JsonObject>()) {
        manifest.gateway.name = trimCopy(gateway["name"] | manifest.name);
        manifest.gateway.host = trimCopy(gateway["host"] | "");
        manifest.gateway.port = gateway["port"] | 0;
    } else {
        manifest.gateway.name = trimCopy(doc["gatewayName"] | manifest.name);
        manifest.gateway.host = trimCopy(doc["host"] | "");
        manifest.gateway.port = doc["port"] | 0;
    }

    uint32_t recordingLimitMs = 0;
    if (!doc["recordingMs"].isNull()) {
        recordingLimitMs = doc["recordingMs"] | 0;
    } else if (!doc["record_ms"].isNull()) {
        recordingLimitMs = doc["record_ms"] | 0;
    }
    manifest.recordingLimitMs = normalizeRecordingLimit(recordingLimitMs);

    JsonVariant wifiProfiles = doc["wifiProfiles"];
    if (wifiProfiles.is<JsonArray>()) {
        for (JsonObject profile : wifiProfiles.as<JsonArray>()) {
            if (manifest.wifiProfileCount >= WiFiProv::MAX_WIFI_PROFILES) {
                break;
            }
            WiFiProfile wifiProfile;
            wifiProfile.ssid = trimCopy(profile["ssid"] | "");
            wifiProfile.pass = trimCopy(profile["password"] | profile["pass"] | "");
            if (!wifiProfile.isValid()) {
                continue;
            }
            manifest.wifiProfiles[manifest.wifiProfileCount++] = wifiProfile;
        }
    }

    if (!manifest.isValid()) {
        Serial.printf("[SD] Incomplete node package: %s\n", path.c_str());
        return false;
    }

    if (manifest.name.length() == 0) {
        manifest.name = manifest.id;
    }
    if (manifest.gateway.name.length() == 0) {
        manifest.gateway.name = manifest.name;
    }
    return true;
}

bool SDCardManager::readNodePackage(const String& packageId, NodePackageManifest& manifest) {
    if (!_initialized) {
        return false;
    }

    String trimmedId = packageId;
    trimmedId.trim();
    if (trimmedId.length() == 0) {
        return false;
    }

    const String path = String(SD_NODES_DIR) + "/" + trimmedId + "/node.json";
    return readNodePackageFile(path, trimmedId, manifest);
}

size_t SDCardManager::listNodePackages(NodePackageManifest* packages, size_t maxPackages) {
    if (!_initialized || maxPackages == 0 || packages == nullptr) {
        return 0;
    }

    File root = SD.open(SD_NODES_DIR, FILE_READ);
    if (!root || !root.isDirectory()) {
        if (root) {
            root.close();
        }
        return 0;
    }

    size_t count = 0;
    while (count < maxPackages) {
        File entry = root.openNextFile();
        if (!entry) {
            break;
        }

        if (entry.isDirectory()) {
            const String packageId = basenameFromPath(String(entry.name()));
            NodePackageManifest manifest;
            if (readNodePackage(packageId, manifest)) {
                packages[count++] = manifest;
            }
        }
        entry.close();
    }

    root.close();
    return count;
}

bool SDCardManager::writeNodePackage(const NodePackageManifest& manifest) {
    if (!_initialized || !manifest.isValid()) {
        return false;
    }

    const String packageDir = String(SD_NODES_DIR) + "/" + manifest.id;
    const String path = packageDir + "/node.json";
    SD.mkdir(packageDir.c_str());
    if (SD.exists(path.c_str())) {
        SD.remove(path.c_str());
    }

    DynamicJsonDocument doc(1024);
    doc["id"] = manifest.id;
    doc["name"] = manifest.name;
    JsonObject gateway = doc.createNestedObject("gateway");
    gateway["name"] = manifest.gateway.name;
    gateway["host"] = manifest.gateway.host;
    gateway["port"] = manifest.gateway.port;
    if (manifest.recordingLimitMs > 0) {
        doc["recordingMs"] = normalizeRecordingLimit(manifest.recordingLimitMs);
    }
    if (manifest.wifiProfileCount > 0) {
        JsonArray wifiProfiles = doc.createNestedArray("wifiProfiles");
        for (uint8_t i = 0; i < manifest.wifiProfileCount; ++i) {
            if (!manifest.wifiProfiles[i].isValid()) {
                continue;
            }
            JsonObject wifi = wifiProfiles.createNestedObject();
            wifi["ssid"] = manifest.wifiProfiles[i].ssid;
            wifi["password"] = manifest.wifiProfiles[i].pass;
        }
    }

    File f = SD.open(path.c_str(), FILE_WRITE);
    if (!f) {
        return false;
    }

    const bool ok = serializeJsonPretty(doc, f) > 0;
    f.close();
    return ok;
}

bool SDCardManager::readFirmwareBinaryInfo(const String& path, FirmwareBinaryEntry& entry) {
    if (!_initialized || path.length() == 0 || !endsWithIgnoreCase(path, ".bin")) {
        return false;
    }

    File f = SD.open(path.c_str(), FILE_READ);
    if (!f || f.isDirectory()) {
        if (f) {
            f.close();
        }
        return false;
    }

    const size_t minSize = sizeof(esp_image_header_t) +
                           sizeof(esp_image_segment_header_t) +
                           sizeof(esp_app_desc_t);
    if (f.size() < minSize) {
        f.close();
        return false;
    }

    esp_image_header_t imageHeader = {};
    esp_image_segment_header_t segmentHeader = {};
    esp_app_desc_t appDesc = {};

    const bool readOk =
        f.read(reinterpret_cast<uint8_t*>(&imageHeader), sizeof(imageHeader)) == sizeof(imageHeader) &&
        f.read(reinterpret_cast<uint8_t*>(&segmentHeader), sizeof(segmentHeader)) == sizeof(segmentHeader) &&
        f.read(reinterpret_cast<uint8_t*>(&appDesc), sizeof(appDesc)) == sizeof(appDesc);
    const size_t fileSize = f.size();
    f.close();

    if (!readOk) {
        return false;
    }
    if (imageHeader.magic != ESP_IMAGE_HEADER_MAGIC) {
        return false;
    }
    if (imageHeader.segment_count == 0 || imageHeader.segment_count > ESP_IMAGE_MAX_SEGMENTS) {
        return false;
    }
    if (imageHeader.chip_id != ESP_CHIP_ID_ESP32S3 &&
        imageHeader.chip_id != ESP_CHIP_ID_INVALID &&
        imageHeader.chip_id != 0) {
        return false;
    }
    if (segmentHeader.data_len < sizeof(esp_app_desc_t)) {
        return false;
    }
    if (appDesc.magic_word != ESP_APP_DESC_MAGIC_WORD) {
        return false;
    }

    entry = FirmwareBinaryEntry{};
    entry.path = path;
    entry.name = shortFirmwareName(path);
    entry.projectName = sanitizedCString(appDesc.project_name, sizeof(appDesc.project_name));
    entry.version = sanitizedCString(appDesc.version, sizeof(appDesc.version));
    entry.sizeBytes = fileSize;
    entry.otaCompatible = true;
    return true;
}

size_t SDCardManager::listFirmwareBinariesRecursive(const String& dirPath,
                                                    FirmwareBinaryEntry* entries,
                                                    size_t maxEntries,
                                                    size_t depth) {
    if (!_initialized || entries == nullptr || maxEntries == 0 || depth > MAX_FIRMWARE_SCAN_DEPTH) {
        return 0;
    }

    File dir = SD.open(dirPath.c_str(), FILE_READ);
    if (!dir || !dir.isDirectory()) {
        if (dir) {
            dir.close();
        }
        return 0;
    }

    size_t count = 0;
    while (count < maxEntries) {
        File entry = dir.openNextFile();
        if (!entry) {
            break;
        }

        const String entryPath = String(entry.name());
        if (entry.isDirectory()) {
            entry.close();
            if (!isHiddenPath(entryPath) && depth < MAX_FIRMWARE_SCAN_DEPTH) {
                count += listFirmwareBinariesRecursive(entryPath, entries + count, maxEntries - count, depth + 1);
            }
            continue;
        }

        const bool isCandidate = !isHiddenPath(entryPath) && endsWithIgnoreCase(entryPath, ".bin");
        entry.close();
        if (!isCandidate) {
            continue;
        }

        FirmwareBinaryEntry info;
        if (readFirmwareBinaryInfo(entryPath, info)) {
            entries[count++] = info;
        }
    }

    dir.close();
    return count;
}

size_t SDCardManager::listFirmwareBinaries(FirmwareBinaryEntry* entries, size_t maxEntries) {
    if (!_initialized || entries == nullptr || maxEntries == 0) {
        return 0;
    }
    return listFirmwareBinariesRecursive("/", entries, maxEntries, 0);
}

void SDCardManager::printNodePackages(Stream& out, const String& activePackageId) {
    if (!_initialized) {
        out.println("Node packages: SD not initialized");
        return;
    }

    NodePackageManifest manifests[8];
    const size_t count = listNodePackages(manifests, 8);
    out.println("Node packages:");
    if (count == 0) {
        out.println("  (none)");
        return;
    }

    for (size_t i = 0; i < count; ++i) {
        const NodePackageManifest& manifest = manifests[i];
        out.printf("  %s: %s -> %s:%u%s\n",
                   manifest.id.c_str(),
                   manifest.name.c_str(),
                   manifest.gateway.host.c_str(),
                   static_cast<unsigned>(manifest.gateway.port),
                   manifest.id == activePackageId ? "  (active)" : "");
        if (manifest.recordingLimitMs > 0) {
            out.printf("     record_ms=%lu\n",
                       static_cast<unsigned long>(manifest.recordingLimitMs));
        }
        if (manifest.wifiProfileCount > 0) {
            out.printf("     wifi_profiles=%u\n", manifest.wifiProfileCount);
        }
    }
}

void SDCardManager::printFirmwareBinaries(Stream& out) {
    if (!_initialized) {
        out.println("Firmware images: SD not initialized");
        return;
    }

    FirmwareBinaryEntry entries[9];
    const size_t count = listFirmwareBinaries(entries, 9);
    out.println("Firmware images:");
    if (count == 0) {
        out.println("  (none)");
        return;
    }

    for (size_t i = 0; i < count; ++i) {
        const FirmwareBinaryEntry& entry = entries[i];
        out.printf("  %u. %s [%s] v%s (%u KB)\n",
                   static_cast<unsigned>(i + 1),
                   entry.name.c_str(),
                   entry.projectName.length() > 0 ? entry.projectName.c_str() : "app",
                   entry.version.length() > 0 ? entry.version.c_str() : "?",
                   static_cast<unsigned>(entry.sizeBytes / 1024));
        out.printf("     %s\n", entry.path.c_str());
    }
}

void SDCardManager::printInfo() {
    if (!_initialized) {
        Serial.println("[SD] Not initialized");
        return;
    }
    Serial.printf("[SD] Total: %lluMB, Used: %lluMB\n",
        SD.totalBytes() / (1024 * 1024),
        SD.usedBytes() / (1024 * 1024));
    NodePackageManifest manifests[8];
    Serial.printf("[SD] Node packages: %u\n",
                  static_cast<unsigned>(listNodePackages(manifests, 8)));
}
