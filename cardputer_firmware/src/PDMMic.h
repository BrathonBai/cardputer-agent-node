/**
 * PDMMic.h - Microphone wrapper for Cardputer ADV
 */

#ifndef PDM_MIC_H
#define PDM_MIC_H

#include <Arduino.h>
#include <M5Cardputer.h>

class PDMMic {
public:
    PDMMic();

    bool begin();
    size_t read(uint8_t* buffer, size_t len, TickType_t ticksToWait = portMAX_DELAY);
    void stop();
    void start();
    bool isRunning();
    void setSampleRate(uint32_t sampleRate);

private:
    bool initialized = false;
    bool running = false;
    uint32_t sampleRate = 16000;
    uint8_t* captureBuffer = nullptr;
    size_t captureCapacity = 0;
    size_t pendingBytes = 0;
    bool capturePending = false;
};

#endif // PDM_MIC_H
