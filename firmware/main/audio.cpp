// Tab5 microphone and speaker for the clanker. Untested on hardware.
//
// M5Stack's BSP opens the ES7210 at 48 kHz, 4 channels [MIC-L, AEC, MIC-R,
// MIC-HP] and the ES8388 at 48 kHz stereo (see M5Tab5-UserDemo hal_audio.cpp).
// We average MIC-L and MIC-R, and keep every third sample after a 3-tap
// average to get 16 kHz mono for speech-to-text. Playback is upsampled to
// 48 kHz stereo. The speaker amp is switched on by the I/O expander at boot.
#include "audio.h"

#include <bsp/m5stack_tab5.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <atomic>
#include <mutex>

namespace t5 {

static const char* TAG = "audio";
static std::once_flag inited;
static bsp_codec_config_t* codec = nullptr;
static std::mutex io_mu;  // one codec user at a time

static std::atomic<bool> recording{false};
static std::atomic<bool> rec_running{false};
static std::mutex rec_mu;
static std::vector<int16_t> rec_buf;

static std::atomic<uint32_t> play_gen{0};

static void init() {
    std::call_once(inited, [] {
        bsp_codec_init();
        codec = bsp_get_codec_handle();
        if (codec && codec->set_volume) codec->set_volume(70);
        ESP_LOGI(TAG, "codec ready");
    });
}

static void rec_task(void*) {
    constexpr int kFrames = 960;  // 20 ms at 48 kHz
    std::vector<int16_t> in(kFrames * 4);
    {
        std::lock_guard<std::mutex> l(io_mu);
        if (codec->set_in_gain) codec->set_in_gain(30.0f);
    }
    while (recording) {
        size_t got = 0;
        {
            std::lock_guard<std::mutex> l(io_mu);
            codec->i2s_read(in.data(), in.size() * 2, &got, 100);
        }
        size_t frames = got / 8;
        std::lock_guard<std::mutex> l(rec_mu);
        for (size_t f = 0; f + 2 < frames; f += 3) {
            int s = 0;
            for (int k = 0; k < 3; k++) s += (in[(f + k) * 4 + 0] + in[(f + k) * 4 + 2]) / 2;
            if (rec_buf.size() < 16000u * 60) rec_buf.push_back(int16_t(s / 3));  // 1 minute cap
        }
    }
    rec_running = false;
    vTaskDelete(nullptr);
}

bool audio_mic_start() {
    init();
    if (!codec || !codec->i2s_read || recording) return false;
    audio_play_stop();
    {
        std::lock_guard<std::mutex> l(rec_mu);
        rec_buf.clear();
        rec_buf.reserve(16000 * 10);
    }
    recording = true;
    rec_running = true;
    if (xTaskCreatePinnedToCore(rec_task, "mic", 6144, nullptr, 5, nullptr, 1) != pdPASS) {
        recording = rec_running = false;
        return false;
    }
    return true;
}

std::vector<int16_t> audio_mic_stop() {
    recording = false;
    for (int i = 0; i < 50 && rec_running; i++) vTaskDelay(pdMS_TO_TICKS(10));
    std::lock_guard<std::mutex> l(rec_mu);
    std::vector<int16_t> out;
    out.swap(rec_buf);
    ESP_LOGI(TAG, "recorded %u samples", unsigned(out.size()));
    return out;
}

struct PlayJob {
    std::vector<int16_t> pcm;
    int rate;
    uint32_t gen;
};

static void play_task(void* arg) {
    PlayJob* j = static_cast<PlayJob*>(arg);
    constexpr size_t kOut = 960;  // stereo frames per write
    std::vector<int16_t> out(kOut * 2);
    double step = double(j->rate) / 48000.0, pos = 0;
    size_t n = j->pcm.size();
    while (pos < n && j->gen == play_gen) {
        size_t m = 0;
        for (; m < kOut && pos < n; m++, pos += step) {
            size_t i = size_t(pos);
            double fr = pos - double(i);
            int a = j->pcm[i], b = i + 1 < n ? j->pcm[i + 1] : a;
            int16_t v = int16_t(a + (b - a) * fr);
            out[m * 2] = out[m * 2 + 1] = v;
        }
        size_t wrote = 0;
        std::lock_guard<std::mutex> l(io_mu);
        codec->i2s_write(out.data(), m * 4, &wrote, 200);
    }
    delete j;
    vTaskDelete(nullptr);
}

void audio_play(const std::vector<int16_t>& pcm, int rate) {
    init();
    if (!codec || !codec->i2s_write || pcm.empty() || rate <= 0) return;
    auto* j = new PlayJob{pcm, rate, ++play_gen};
    if (xTaskCreatePinnedToCore(play_task, "spk", 6144, j, 5, nullptr, 1) != pdPASS) delete j;
}

void audio_play_stop() { ++play_gen; }

}  // namespace t5
