/**
 * sd_card.h - SD Card interface for Cardputer Agent
 */
#ifndef SD_CARD_H
#define SD_CARD_H

#include <SD.h>
#include <SPI.h>
#include <Arduino.h>
#include "NodeConfig.h"
#include "WiFiProv.h"

#define SD_SPI_SCK_PIN   40
#define SD_SPI_MISO_PIN  39
#define SD_SPI_MOSI_PIN  14
#define SD_SPI_CS_PIN    12

#define SD_AUDIO_DIR     "/audio"
#define SD_LOGS_DIR      "/logs"
#define SD_CONFIG_DIR    "/config"
#define SD_NODES_DIR     "/nodes"

struct NodePackageManifest {
    String id;
    String name;
    GatewayProfile gateway;
    uint32_t recordingLimitMs = 0;
    WiFiProfile wifiProfiles[WiFiProv::MAX_WIFI_PROFILES];
    uint8_t wifiProfileCount = 0;

    bool isValid() const {
        return id.length() > 0 && gateway.isValid();
    }
};

struct FirmwareBinaryEntry {
    String path;
    String name;
    String projectName;
    String version;
    size_t sizeBytes = 0;
    bool otaCompatible = false;

    bool isValid() const {
        return otaCompatible && path.length() > 0;
    }
};

class SDCardManager {
public:
    bool begin();
    bool isInitialized() const { return _initialized; }
    
    // High-level ops
    bool writeAudio(const String& filename, const uint8_t* data, size_t len);
    bool appendLog(const String& tag, const String& msg);
    bool writeConfig(const String& key, const String& value);
    bool readConfig(const String& key, String& outValue);
    size_t listNodePackages(NodePackageManifest* packages, size_t maxPackages);
    bool readNodePackage(const String& packageId, NodePackageManifest& manifest);
    bool writeNodePackage(const NodePackageManifest& manifest);
    size_t listFirmwareBinaries(FirmwareBinaryEntry* entries, size_t maxEntries);
    bool readFirmwareBinaryInfo(const String& path, FirmwareBinaryEntry& entry);
    void printNodePackages(Stream& out, const String& activePackageId = "");
    void printFirmwareBinaries(Stream& out);
    
    // Diagnostics
    void printInfo();

private:
    bool _initialized = false;
    void ensureDirs();
    bool readNodePackageFile(const String& path, const String& fallbackId, NodePackageManifest& manifest);
    size_t listFirmwareBinariesRecursive(const String& dirPath,
                                         FirmwareBinaryEntry* entries,
                                         size_t maxEntries,
                                         size_t depth);
};

extern SDCardManager sdCard;

#endif
