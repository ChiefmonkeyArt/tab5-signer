// t5sim: the Tab5 touch interface in a window on the laptop.
//
//   t5sim [--data DIR] [--relay wss://...]... [--scale 0.625]
//         [--mic-wav FILE] [--speaker-out FILE] [--call-wav FILE] [--call-out FILE]
//         [--update-publisher NPUB_OR_HEX] [--update-relay URL]...
//
// Updates are downloaded and checked as on the Tab5, then saved as
// <data>/update.bin instead of being flashed.
// The clanker's mic uses the laptop microphone. --mic-wav sends a WAV file
// instead (for tests); --speaker-out also saves each reply it plays.
// Voice calls use the laptop microphone and speaker at 8 kHz. --call-wav
// sends a WAV file (looped) instead and --call-out saves what you hear.
//
// The window shows the 720 x 1280 Tab5 screen scaled down. Click to tap.
// There is no camera: the "Scan" screen takes a pasted code instead
// (the laptop clipboard is read with one tap).
#include <unistd.h>
#include <SDL2/SDL.h>

#include <algorithm>
#include <cstdlib>
#include <cstdio>
#include <fstream>
#include <sys/utsname.h>
#include <iterator>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "file_storage.h"
#include "lvgl.h"
#include "t5/bytes.h"
#include "t5/call.h"
#include "t5/clanker.h"
#include "t5/nip19.h"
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

// ---- laptop audio for voice calls: 8 kHz mono, 20 ms frames ----
static std::string call_wav, call_out;

class SimCallAudio : public CallAudio {
   public:
    bool open(std::string& err) override {
        std::lock_guard<std::mutex> l(mu_);
        closed_ = false;
        next_ = std::chrono::steady_clock::now();
        if (!call_wav.empty()) {
            std::ifstream f(call_wav, std::ios::binary);
            std::string w((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            std::vector<int16_t> pcm;
            int rate = 0;
            if (!t5::wav_decode(w, pcm, rate) || pcm.empty() || rate <= 0) {
                err = "--call-wav: not a 16-bit WAV";
                return false;
            }
            wav_.resize(size_t(double(pcm.size()) * 8000 / rate));
            for (size_t i = 0; i < wav_.size(); i++)
                wav_[i] = pcm[std::min(pcm.size() - 1, size_t(double(i) * rate / 8000))];
            if (wav_.size() < kCallFrame) wav_.resize(kCallFrame);
            return true;
        }
        if (!audio_init()) {
            err = "No audio on this computer";
            return false;
        }
        SDL_AudioSpec want{}, got{};
        want.freq = 8000;
        want.format = AUDIO_S16SYS;
        want.channels = 1;
        want.samples = kCallFrame;
        want.callback = [](void* u, Uint8* b, int n) {
            auto* me = static_cast<SimCallAudio*>(u);
            std::lock_guard<std::mutex> l(me->mu_);
            const int16_t* p = reinterpret_cast<const int16_t*>(b);
            if (me->mic_.size() < 8000) me->mic_.insert(me->mic_.end(), p, p + n / 2);  // 1 s cap
            me->cv_.notify_all();
        };
        want.userdata = this;
        mic_ = {};
        in_ = SDL_OpenAudioDevice(nullptr, 1, &want, &got, 0);
        SDL_AudioSpec ow{}, og{};
        ow.freq = 8000;
        ow.format = AUDIO_S16SYS;
        ow.channels = 1;
        ow.samples = kCallFrame;
        out_ = SDL_OpenAudioDevice(nullptr, 0, &ow, &og, 0);
        if (!in_ || !out_) {
            err = std::string("No microphone or speaker: ") + SDL_GetError();
            close_devices();
            return false;
        }
        SDL_PauseAudioDevice(in_, 0);
        SDL_PauseAudioDevice(out_, 0);
        return true;
    }
    bool read(int16_t* frame) override {
        std::unique_lock<std::mutex> l(mu_);
        if (!call_wav.empty()) {
            // Paced like a real microphone.
            next_ += std::chrono::milliseconds(20);
            if (cv_.wait_until(l, next_, [this] { return closed_; })) return false;
            for (size_t i = 0; i < kCallFrame; i++) frame[i] = wav_[(pos_ + i) % wav_.size()];
            pos_ = (pos_ + kCallFrame) % wav_.size();
            return true;
        }
        if (!cv_.wait_for(l, std::chrono::milliseconds(500),
                          [this] { return closed_ || mic_.size() >= kCallFrame; }) ||
            closed_)
            return false;
        for (size_t i = 0; i < kCallFrame; i++) {
            frame[i] = mic_.front();
            mic_.pop_front();
        }
        return true;
    }
    void write(const int16_t* frame) override {
        std::lock_guard<std::mutex> l(mu_);
        if (!call_out.empty()) {
            heard_.insert(heard_.end(), frame, frame + kCallFrame);
            if (heard_.size() % 8000 == 0) save_heard();  // once a second
        }
        if (out_) {
            int16_t f[kCallFrame];
            for (size_t i = 0; i < kCallFrame; i++) f[i] = int16_t(frame[i] * (loud_ ? 1.0 : 0.4));
            if (SDL_GetQueuedAudioSize(out_) < 8000 * 2 / 5) SDL_QueueAudio(out_, f, sizeof f);  // ≤200 ms behind
        }
    }
    void close() override {
        std::lock_guard<std::mutex> l(mu_);
        closed_ = true;
        cv_.notify_all();
        if (!call_out.empty() && !heard_.empty()) save_heard();
        close_devices();
    }
    void set_speaker(bool loud) override {
        std::lock_guard<std::mutex> l(mu_);
        loud_ = loud;
    }
    ~SimCallAudio() override { close(); }

   private:
    static constexpr size_t kCallFrame = 160;
    void save_heard() {
        t5::Bytes w = t5::wav_encode(heard_, 8000);
        std::ofstream(call_out, std::ios::binary).write(reinterpret_cast<const char*>(w.data()), long(w.size()));
    }
    void close_devices() {
        if (in_) SDL_CloseAudioDevice(in_);
        if (out_) SDL_CloseAudioDevice(out_);
        in_ = out_ = 0;
    }
    std::mutex mu_;
    std::condition_variable cv_;
    bool closed_ = false, loud_ = true;
    std::deque<int16_t> mic_;
    std::vector<int16_t> wav_, heard_;
    size_t pos_ = 0;
    std::chrono::steady_clock::time_point next_;
    SDL_AudioDeviceID in_ = 0, out_ = 0;
};

// Saves an update as <data>/update.bin (via a .part file) instead of flashing it.
class FileUpdateSink : public UpdateSink {
   public:
    explicit FileUpdateSink(std::string dir) : dir_(std::move(dir)) {}
    bool begin(size_t, std::string& err) override {
        f_ = std::fopen((dir_ + "/update.bin.part").c_str(), "wb");
        if (!f_) err = "couldn't write " + dir_ + "/update.bin.part";
        return f_ != nullptr;
    }
    bool write(const uint8_t* p, size_t n, std::string& err) override {
        if (std::fwrite(p, 1, n, f_) == n) return true;
        err = "disk full";
        return false;
    }
    void abort() override {
        if (f_) std::fclose(f_);
        f_ = nullptr;
        std::remove((dir_ + "/update.bin.part").c_str());
    }
    bool finish(std::string& err) override {
        std::fclose(f_);
        f_ = nullptr;
        if (std::rename((dir_ + "/update.bin.part").c_str(), (dir_ + "/update.bin").c_str()) != 0) {
            err = "couldn't save update.bin";
            return false;
        }
        T5LOG("sim", "update saved to %s/update.bin", dir_.c_str());
        return true;
    }
    ~FileUpdateSink() override { abort(); }

   private:
    std::string dir_;
    FILE* f_ = nullptr;
};

static uint64_t sim_started_ms = 0;
static std::vector<std::pair<std::string, std::string>> sim_diagnostics() {
    std::vector<std::pair<std::string, std::string>> d;
    utsname u{};
    uname(&u);
    d.push_back({"Build", __DATE__});
    d.push_back({"Screen", "SDL window"});
    d.push_back({"Slot", "laptop"});
    d.push_back({"Host", std::string(u.sysname) + " " + u.machine});
    char b[48];
    uint64_t s = (platform_millis() - sim_started_ms) / 1000;
    std::snprintf(b, sizeof b, "%uh %02um", unsigned(s / 3600), unsigned(s / 60 % 60));
    d.push_back({"Up for", b});
    d.push_back({"Wi-Fi", "laptop network"});
    return d;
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
    std::vector<std::string> relays, update_relays;
    std::string update_pub, fips_daemon, fips_pub;
    float scale = 0.625f;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--data" && i + 1 < argc) data = argv[++i];
        else if (a == "--relay" && i + 1 < argc) relays.push_back(argv[++i]);
        else if (a == "--scale" && i + 1 < argc) scale = std::strtof(argv[++i], nullptr);
        else if (a == "--mic-wav" && i + 1 < argc) mic_wav = argv[++i];
        else if (a == "--speaker-out" && i + 1 < argc) speaker_out = argv[++i];
        else if (a == "--call-wav" && i + 1 < argc) call_wav = argv[++i];
        else if (a == "--call-out" && i + 1 < argc) call_out = argv[++i];
        else if (a == "--update-publisher" && i + 1 < argc) update_pub = argv[++i];
        else if (a == "--update-relay" && i + 1 < argc) update_relays.push_back(argv[++i]);
        else if (a == "--fips" && i + 1 < argc) fips_daemon = argv[++i];
        else if (a == "--fips-pub" && i + 1 < argc) fips_pub = argv[++i];
        else {
            std::fprintf(stderr,
                         "usage: t5sim [--data DIR] [--relay URL]... [--scale 0.625] [--mic-wav FILE] "
                         "[--speaker-out FILE] [--call-wav FILE] [--call-out FILE]\n             [--update-publisher NPUB] [--update-relay URL]... "
                         "[--fips HOST:PORT --fips-pub NPUB]\n");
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
    acfg.fips = {fips_daemon, fips_pub};  // the default until set in Settings
    acfg.call_audio = [] { return std::make_shared<SimCallAudio>(); };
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
    svc.update_sink = [data] { return std::unique_ptr<UpdateSink>(new FileUpdateSink(data)); };
    Key32 upk;
    if (!update_pub.empty() && parse_pubkey(update_pub, upk)) svc.update.publishers = {to_hex(upk)};
    if (!update_relays.empty()) svc.update.relays = update_relays;
    svc.restart = [] { T5LOG("sim", "restart requested (the Tab5 would boot the new version now)"); };
    svc.diagnostics = sim_diagnostics;
    sim_started_ms = platform_millis();
    ui_start(&svc);

    for (;;) {
        uint32_t ms = lv_timer_handler();
        ui_tick();
        if (ms > 20) ms = 20;
        SDL_Delay(ms ? ms : 1);
    }
}
