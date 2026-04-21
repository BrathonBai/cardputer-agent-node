/**
 * sd_card.h - SD Card interface for Cardputer Agent
 */
#ifndef SD_CARD_H
#define SD_CARD_H

#include <SD.h>
#include <SPI.h>
#include <Arduino.h>

#define SD_SPI_SCK_PIN   40
#define SD_SPI_MISO_PIN  39
#define SD_SPI_MOSI_PIN  14
#define SD_SPI_CS_PIN    12

#define SD_AUDIO_DIR     "/audio"
#define SD_LOGS_DIR      "/logs"
#define SD_CONFIG_DIR    "/config"

class SDCardManager {
public:
    bool begin();
    bool isInitialized() const { return _initialized; }
    
    // High-level ops
    bool writeAudio(const String& filename, const uint8_t* data, size_t len);
    bool appendLog(const String& tag, const String& msg);
    bool writeConfig(const String& key, const String& value);
    bool readConfig(const String& key, String& outValue);
    
    // Diagnostics
    void printInfo();

private:
    bool _initialized = false;
    void ensureDirs();
};

extern SDCardManager sdCard;

#endif
