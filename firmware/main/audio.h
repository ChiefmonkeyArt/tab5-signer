// Tab5 microphone and speaker for the clanker (ES7210 mics, ES8388 speaker).
#pragma once
#include <cstdint>
#include <vector>

namespace t5 {
bool audio_mic_start();                    // record 16 kHz mono until stop
std::vector<int16_t> audio_mic_stop();
void audio_play(const std::vector<int16_t>& pcm, int rate);  // returns at once
void audio_play_stop();
}  // namespace t5
