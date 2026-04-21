/**
 * AudioPlayer.cpp - use M5Cardputer official speaker driver
 */

#include "AudioPlayer.h"

AudioPlayer::AudioPlayer() {}

bool AudioPlayer::begin() {
    auto cfg = M5Cardputer.Speaker.config();
    cfg.sample_rate = sampleRate;
    cfg.stereo = false;
    cfg.magnification = 16;
    M5Cardputer.Speaker.config(cfg);
    M5Cardputer.Speaker.setVolume(180);

    M5Cardputer.Mic.end();
    initialized = M5Cardputer.Speaker.begin();
    paused = false;
    playing = false;

    if (initialized) {
        Serial.printf("AudioPlayer: using official speaker driver at %lu Hz\n", sampleRate);
    } else {
        Serial.println("AudioPlayer: init failed");
    }
    return initialized;
}

size_t AudioPlayer::write(const uint8_t* data, size_t len) {
    if (!initialized && !begin()) {
        return 0;
    }

    if (paused) {
        begin();
    }

    while (M5Cardputer.Speaker.isPlaying(0) >= 2) {
        delay(1);
    }

    bool ok = M5Cardputer.Speaker.playRaw(
        reinterpret_cast<const int16_t*>(data),
        len / sizeof(int16_t),
        sampleRate,
        false,
        1,
        0,
        false
    );

    if (ok) {
        playing = true;
        return len;
    }

    return 0;
}

void AudioPlayer::stop() {
    if (!initialized) return;
    M5Cardputer.Speaker.stop(0);
    playing = false;
    paused = false;
}

void AudioPlayer::pause() {
    if (!initialized) return;
    M5Cardputer.Speaker.end();
    paused = true;
    playing = false;
}

void AudioPlayer::resume() {
    if (!initialized || !paused) return;
    begin();
}

bool AudioPlayer::isPlaying() {
    return !paused && M5Cardputer.Speaker.isPlaying(0);
}

void AudioPlayer::setSampleRate(uint32_t newRate) {
    sampleRate = newRate;
    if (!initialized) return;
    auto cfg = M5Cardputer.Speaker.config();
    cfg.sample_rate = sampleRate;
    M5Cardputer.Speaker.config(cfg);
    M5Cardputer.Speaker.end();
    initialized = false;
    begin();
}

void AudioPlayer::flush() {
    if (!initialized) return;
    M5Cardputer.Speaker.stop(0);
}
