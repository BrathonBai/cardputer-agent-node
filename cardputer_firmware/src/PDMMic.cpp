/**
 * PDMMic.cpp - use M5Cardputer official microphone driver
 */

#include "PDMMic.h"

#include <string.h>

PDMMic::PDMMic() {}

bool PDMMic::begin() {
    auto cfg = M5Cardputer.Mic.config();
    cfg.sample_rate = sampleRate;
    cfg.input_channel = m5::input_only_right;
    M5Cardputer.Mic.config(cfg);

    M5Cardputer.Speaker.end();
    initialized = M5Cardputer.Mic.begin();
    running = initialized;
    capturePending = false;

    if (initialized) {
        Serial.printf("PDMMic: using official mic driver at %lu Hz\n", sampleRate);
    } else {
        Serial.println("PDMMic: init failed");
    }
    return initialized;
}

size_t PDMMic::read(uint8_t* buffer, size_t len, TickType_t ticksToWait) {
    (void)ticksToWait;

    if (!initialized || !running || len == 0) {
        return 0;
    }

    if (captureCapacity < len) {
        free(captureBuffer);
        captureBuffer = static_cast<uint8_t*>(malloc(len));
        if (!captureBuffer) {
            captureCapacity = 0;
            pendingBytes = 0;
            capturePending = false;
            return 0;
        }
        captureCapacity = len;
    }

    if (!capturePending) {
        pendingBytes = len;
        capturePending = M5Cardputer.Mic.record(
            reinterpret_cast<int16_t*>(captureBuffer),
            pendingBytes / sizeof(int16_t),
            sampleRate
        );
        return 0;
    }

    if (M5Cardputer.Mic.isRecording()) {
        return 0;
    }

    memcpy(buffer, captureBuffer, pendingBytes);
    capturePending = false;
    return pendingBytes;
}

void PDMMic::stop() {
    if (!initialized) {
        return;
    }
    M5Cardputer.Mic.end();
    running = false;
    capturePending = false;
}

void PDMMic::start() {
    if (!initialized) {
        begin();
        return;
    }

    auto cfg = M5Cardputer.Mic.config();
    cfg.sample_rate = sampleRate;
    M5Cardputer.Mic.config(cfg);
    M5Cardputer.Speaker.end();
    running = M5Cardputer.Mic.begin();
    capturePending = false;
}

bool PDMMic::isRunning() {
    return running;
}

void PDMMic::setSampleRate(uint32_t newRate) {
    sampleRate = newRate;
    if (initialized) {
        auto cfg = M5Cardputer.Mic.config();
        cfg.sample_rate = sampleRate;
        M5Cardputer.Mic.config(cfg);
    }
}
