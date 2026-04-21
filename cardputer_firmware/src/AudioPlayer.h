/**
 * AudioPlayer.h - Speaker wrapper for Cardputer ADV
 */

#ifndef AUDIO_PLAYER_H
#define AUDIO_PLAYER_H

#include <Arduino.h>
#include <M5Cardputer.h>

class AudioPlayer {
public:
    AudioPlayer();

    bool begin();
    size_t write(const uint8_t* data, size_t len);
    void stop();
    void pause();
    void resume();
    bool isPlaying();
    void setSampleRate(uint32_t sampleRate);
    void flush();

private:
    bool initialized = false;
    bool playing = false;
    bool paused = false;
    uint32_t sampleRate = 16000;
};

#endif // AUDIO_PLAYER_H
