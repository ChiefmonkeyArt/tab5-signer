// t5sim: the Tab5 touch interface in a window on the laptop.
//
//   t5sim [--data DIR] [--relay wss://...]... [--scale 0.625]
//         [--mic-wav FILE] [--speaker-out FILE]
//
// The clanker's mic uses the laptop microphone. --mic-wav sends a WAV file
// instead (for tests); --speaker-out also saves each reply it plays.
//
// The window shows the 720 x 1280 Tab5 screen scaled down. Click to tap.
// There is no camera: the "Scan" screen takes a pasted code instead
// (the laptop clipboard is read with one tap).
#include <unistd.h>
#include <SDL2/SDL.h>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <vector>

#include "file_storage.h"
#include "lvgl.h"
#include "t5/clanker.h"
#include "t5apps.h"
#include "t5/platform.h"
#include "t5ui.h"

using namespace t5;

static int drop_resize(void*, SDL_Event* e) {
    // Keep LVGL at the Tab5 resolution when the window is resized.
    if (e->type == SDL_WINDOWEVENT && e->window.event == SDL_WINDOWEVENT_RESIZED) return 0;
    return 1;
}

static lv_obj_t* scan_ta = nullptr;

static void sim_scan_start(lv_obj_t* parent, std::function<void(const std::string&)> on_code) {
    lv_obj_set_style_bg_color(parent, ui::CARD, 0);
    lv_obj_set_flex_flow(parent, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(parent, 24, 0);
    lv_obj_set_style_pad_row(parent, 20, 0);
    lv_obj_t* l = ui::label(parent, "Simulator: no camera. Paste the QR code's text from the laptop.",
                            &lv_font_montserrat_24, ui::MUTED);
    lv_obj_set_width(l, LV_PCT(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    scan_ta = lv_textarea_create(parent);
    lv_obj_set_size(scan_ta, LV_PCT(100), 260);
    lv_textarea_set_placeholder_text(scan_ta, "Paste a code here");
    lv_obj_set_style_text_font(scan_ta, &lv_font_montserrat_20, 0);
    lv_obj_set_style_bg_color(scan_ta, ui::CARD2, 0);
    lv_obj_set_style_text_color(scan_ta, ui::TEXT, 0);
    lv_obj_set_style_border_width(scan_ta, 0, 0);
    lv_obj_set_style_radius(scan_ta, 20, 0);
    lv_obj_t* ta = scan_ta;
    ui::button(parent, LV_SYMBOL_PASTE "  Paste from laptop", ui::CARD2, [ta] {
        if (char* c = SDL_GetClipboardText()) {
            lv_textarea_set_text(ta, c);
            SDL_free(c);
        }
    });
    ui::button(parent, "Use this code", ui::ACCENT, [ta, on_code] {
        std::string v = lv_textarea_get_text(ta);
        while (!v.empty() && (v.back() == '\n' || v.back() == ' ')) v.pop_back();
        on_code(v);
    });
}

// ---- laptop audio for the clanker (SDL) ----
static std::mutex mic_mu;
static std::vector<int16_t> mic_buf;
static SDL_AudioDeviceID mic_dev = 0, spk_dev = 0;
static int spk_rate = 0;
static std::string mic_wav, speaker_out;

static bool audio_init() {
    static bool ok = SDL_InitSubSystem(SDL_INIT_AUDIO) == 0;
    return ok;
}

static void mic_cb(void*, Uint8* b, int n) {
    std::lock_guard<std::mutex> l(mic_mu);
    const int16_t* s = reinterpret_cast<const int16_t*>(b);
    if (mic_buf.size() < 16000u * 60) mic_buf.insert(mic_buf.end(), s, s + n / 2);  // 1 minute cap
}

static std::vector<int16_t> to_16k(const std::vector<int16_t>& in, int rate) {
    if (rate == 16000 || rate <= 0) return in;
    std::vector<int16_t> out(size_t(double(in.size()) * 16000 / rate));
    for (size_t i = 0; i < out.size(); i++) out[i] = in[std::min(in.size() - 1, size_t(double(i) * rate / 16000))];
    return out;
}

static bool sim_mic_start() {
    {
        std::lock_guard<std::mutex> l(mic_mu);
        mic_buf.clear();
    }
    if (!mic_wav.empty()) return true;
    if (!audio_init()) return false;
    SDL_AudioSpec want{}, got{};
    want.freq = 16000;
    want.format = AUDIO_S16SYS;
    want.channels = 1;
    want.samples = 512;
    want.callback = mic_cb;
    mic_dev = SDL_OpenAudioDevice(nullptr, 1, &want, &got, 0);
    if (!mic_dev) {
        T5LOG("sim", "no microphone: %s", SDL_GetError());
        return false;
    }
    SDL_PauseAudioDevice(mic_dev, 0);
    return true;
}

static std::vector<int16_t> sim_mic_stop() {
    if (!mic_wav.empty()) {
        std::ifstream f(mic_wav, std::ios::binary);
        std::string w((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        std::vector<int16_t> pcm;
        int rate = 0;
        if (!t5::wav_decode(w, pcm, rate)) T5LOG("sim", "--mic-wav: not a 16-bit WAV");
        return to_16k(pcm, rate);
    }
    if (mic_dev) SDL_CloseAudioDevice(mic_dev);
    mic_dev = 0;
    std::lock_guard<std::mutex> l(mic_mu);
    return std::move(mic_buf);
}

static void sim_play(const std::vector<int16_t>& pcm, int rate) {
    if (!speaker_out.empty()) {
        t5::Bytes w = t5::wav_encode(pcm, rate);
        std::ofstream(speaker_out, std::ios::binary).write(reinterpret_cast<const char*>(w.data()), long(w.size()));
        T5LOG("sim", "played %zu samples at %d Hz -> %s", pcm.size(), rate, speaker_out.c_str());
    }
    if (!audio_init()) return;
    if (spk_dev && spk_rate != rate) {
        SDL_CloseAudioDevice(spk_dev);
        spk_dev = 0;
    }
    if (!spk_dev) {
        SDL_AudioSpec want{}, got{};
        want.freq = rate;
        want.format = AUDIO_S16SYS;
        want.channels = 1;
        want.samples = 1024;
        spk_dev = SDL_OpenAudioDevice(nullptr, 0, &want, &got, 0);
        spk_rate = rate;
        if (!spk_dev) {
            T5LOG("sim", "no speaker: %s", SDL_GetError());
            return;
        }
    }
    SDL_ClearQueuedAudio(spk_dev);
    SDL_QueueAudio(spk_dev, pcm.data(), Uint32(pcm.size() * 2));
    SDL_PauseAudioDevice(spk_dev, 0);
}

static void sim_play_stop() {
    if (spk_dev) SDL_ClearQueuedAudio(spk_dev);
}

int main(int argc, char** argv) {
    std::string home = getenv("HOME") ? getenv("HOME") : ".";
    // Keys made before the rename stay where they were.
    std::string data = home + "/.torii-companion-sim";
    if (access(data.c_str(), F_OK) != 0 && access((home + "/.tab5-signer-sim").c_str(), F_OK) == 0)
        data = home + "/.tab5-signer-sim";
    std::vector<std::string> relays;
    float scale = 0.625f;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--data" && i + 1 < argc) data = argv[++i];
        else if (a == "--relay" && i + 1 < argc) relays.push_back(argv[++i]);
        else if (a == "--scale" && i + 1 < argc) scale = std::strtof(argv[++i], nullptr);
        else if (a == "--mic-wav" && i + 1 < argc) mic_wav = argv[++i];
        else if (a == "--speaker-out" && i + 1 < argc) speaker_out = argv[++i];
        else {
            std::fprintf(stderr,
                         "usage: t5sim [--data DIR] [--relay URL]... [--scale 0.625] [--mic-wav FILE] "
                         "[--speaker-out FILE]\n");
            return 2;
        }
    }
    bool custom_relays = !relays.empty();
    if (relays.empty()) relays = {"wss://relay.nsec.app", "wss://nos.lol"};
    if (scale < 0.3f || scale > 2.f) scale = 0.625f;

    FileStorage st(data);
    FileDeviceSecret dev(data + "/device.key");
    Vault vault(st, dev, 200000);
    RelayPool pool;
    SignerConfig cfg;
    cfg.relays = relays;
    Signer signer(st, pool, cfg);
    AppsConfig acfg;
    if (custom_relays) {  // e.g. a local test relay
        acfg.dm_relays = acfg.lookup_relays = relays;
        acfg.quest.score_relays = acfg.quest.profile_relays = relays;
    }
    CompanionApps apps(st, pool, signer, acfg);

    lv_init();
    lv_display_t* disp = lv_sdl_window_create(720, 1280);
    lv_sdl_window_set_title(disp, "Torii Companion (simulator)");
    SDL_Renderer* r = static_cast<SDL_Renderer*>(lv_sdl_window_get_renderer(disp));
    SDL_RenderSetLogicalSize(r, 720, 1280);
    SDL_Window* w = SDL_RenderGetWindow(r);
    SDL_SetEventFilter(drop_resize, nullptr);
    SDL_SetWindowSize(w, int(720 * scale), int(1280 * scale));
    lv_sdl_mouse_create();
    // Laptop keyboard types into whichever text box was tapped last.
    lv_group_t* keys = lv_group_create();
    lv_group_set_default(keys);
    lv_indev_set_group(lv_sdl_keyboard_create(), keys);
    lv_sdl_mousewheel_create();

    UiServices svc;
    svc.storage = &st;
    svc.vault = &vault;
    svc.signer = &signer;
    svc.pool = &pool;
    svc.apps = &apps;
    svc.device_label = "laptop simulator";
    svc.scan_start = sim_scan_start;
    svc.scan_stop = [] { scan_ta = nullptr; };
    svc.on_wiped = [&] { signer.lock(); };
    svc.mic_start = sim_mic_start;
    svc.mic_stop = sim_mic_stop;
    svc.play = sim_play;
    svc.play_stop = sim_play_stop;
    ui_start(&svc);

    for (;;) {
        uint32_t ms = lv_timer_handler();
        ui_tick();
        if (ms > 20) ms = 20;
        SDL_Delay(ms ? ms : 1);
    }
}
