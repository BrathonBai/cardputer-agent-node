/**
 * sd_card.cpp - SD Card interface implementation
 */
#include "sd_card.h"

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

void SDCardManager::printInfo() {
    if (!_initialized) {
        Serial.println("[SD] Not initialized");
        return;
    }
    Serial.printf("[SD] Total: %lluMB, Used: %lluMB\n",
        SD.totalBytes() / (1024 * 1024),
        SD.usedBytes() / (1024 * 1024));
}
