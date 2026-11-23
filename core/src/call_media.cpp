// The WebRTC side of a call: libpeer for ICE, TURN, DTLS-SRTP and RTP,
// speexdsp for echo cancelling, noise suppression and level control, and
// G.711 A-law for the audio. One thread runs libpeer (it isn't thread-safe),
// one moves audio between the platform and the network.
#include "t5/call.h"

#if T5_HAVE_PEER

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstring>
#include <deque>
#include <thread>

extern "C" {
#include <peer.h>
#include <speex/speex_echo.h>
#include <speex/speex_preprocess.h>
}

#include "t5/platform.h"

// libpeer's log hook (built with LOG_REDIRECT=1).
extern "C" void peer_log(char* level, const char* file, int line, const char* fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    const char* f = strrchr(file, '/');
    T5LOG("peer", "%s %s:%d %s", level, f ? f + 1 : file, line, buf);
}

namespace t5 {

namespace {

constexpr int kFrame = 160;        // 20 ms at 8 kHz
constexpr int kEchoTail = 1024;    // 128 ms of echo path
constexpr size_t kRxMax = 1600;    // 200 ms of received audio, then drop the oldest
constexpr size_t kTxMax = 10;

std::once_flag g_peer_once;
bool g_peer_ok = false;

class PeerMedia : public CallMedia {
   public:
    explicit PeerMedia(std::shared_ptr<CallAudio> audio) : audio_(std::move(audio)) {}
    ~PeerMedia() override { stop(); }

    bool start(bool offerer, const CallSettings& cfg, Hooks hooks, std::string& err) override {
        std::call_once(g_peer_once, [] { g_peer_ok = peer_init() == 0; });
        if (!g_peer_ok) {
            err = "Couldn't start the call engine.";
            return false;
        }
        hooks_ = std::move(hooks);
        relay_only_ = cfg.relay_only;
        PeerConfiguration pc_cfg;
        memset(&pc_cfg, 0, sizeof(pc_cfg));
        int n = 0;
        for (auto& s : cfg.ice) {
            if (n >= 4) break;
            ice_url_[n] = s.url;
            size_t q = ice_url_[n].find('?');
            if (q != std::string::npos) ice_url_[n].resize(q);
            // libpeer needs the port written out.
            if (std::count(ice_url_[n].begin(), ice_url_[n].end(), ':') < 2) ice_url_[n] += ":3478";
            ice_user_[n] = s.user;
            ice_pass_[n] = s.pass;
            pc_cfg.ice_servers[n].urls = ice_url_[n].c_str();
            pc_cfg.ice_servers[n].username = ice_user_[n].c_str();
            pc_cfg.ice_servers[n].credential = ice_pass_[n].c_str();
            n++;
        }
        bool has_turn = false;
        for (auto& s : cfg.ice) has_turn |= s.url.compare(0, 5, "turn:") == 0;
        if (relay_only_ && !has_turn) {
            err = "Hide my IP needs your TURN server. Add it in Calls settings.";
            return false;
        }
        pc_cfg.audio_codec = CODEC_PCMA;
        pc_cfg.video_codec = CODEC_NONE;
        pc_cfg.datachannel = DATA_CHANNEL_NONE;
        pc_cfg.onaudiotrack = &PeerMedia::on_audio;
        pc_cfg.user_data = this;
        pc_cfg.relay_only = relay_only_ ? 1 : 0;
        pc_ = peer_connection_create(&pc_cfg);
        if (!pc_) {
            err = "Couldn't start the call engine.";
            return false;
        }
        peer_connection_oniceconnectionstatechange(pc_, &PeerMedia::on_state);
        if (offerer) {
            // Gathers our addresses (and asks the TURN server for a relay) first.
            const char* sdp = peer_connection_create_offer(pc_);
            std::string offer = sdp ? sdp : "";
            if (relay_only_) offer = sdp_relay_only(offer);
            if (offer.find("a=candidate:") == std::string::npos) {
                err = relay_only_ ? "Couldn't reach your TURN server." : "No network for the call.";
                destroy_pc();
                return false;
            }
            if (hooks_.local_sdp) hooks_.local_sdp(offer);
        }
        quit_ = false;
        net_ = std::thread([this] { net_loop(); });
        return true;
    }

    void set_remote(const std::string& sdp, bool is_offer) override {
        post([this, sdp, is_offer] {
            if (!pc_) return;
            peer_connection_set_remote_description(pc_, sdp.c_str(), is_offer ? SDP_TYPE_OFFER : SDP_TYPE_ANSWER);
            if (!is_offer) return;
            const char* a = peer_connection_create_answer(pc_);
            std::string ans = sdp_fit_answer(a ? a : "", sdp);
            if (relay_only_) ans = sdp_relay_only(ans);
            if (ans.find("a=candidate:") == std::string::npos) {
                set_state(MediaState::Failed);
                return;
            }
            if (hooks_.local_sdp) hooks_.local_sdp(ans);
        });
    }

    void add_candidate(const std::string& c) override {
        post([this, c] {
            if (!pc_) return;
            std::string line = c.compare(0, 2, "a=") == 0 ? c.substr(2) : c;
            peer_connection_add_ice_candidate(pc_, const_cast<char*>(line.c_str()));
        });
    }

    void set_muted(bool m) override { muted_ = m; }
    void set_speaker(bool loud) override {
        if (audio_) audio_->set_speaker(loud);
    }

    void stop() override {
        if (stopped_.exchange(true)) return;
        quit_ = true;
        cv_.notify_all();
        if (net_.joinable()) net_.join();
        stop_audio();
        destroy_pc();
    }

    void counts(uint32_t& sent, uint32_t& got) const override {
        sent = sent_;
        got = got_;
    }

   private:
    std::shared_ptr<CallAudio> audio_;
    PeerConnection* pc_ = nullptr;
    Hooks hooks_;
    bool relay_only_ = false;
    std::string ice_url_[4], ice_user_[4], ice_pass_[4];
    std::thread net_, audio_th_;
    std::atomic<bool> quit_{false}, audio_quit_{false}, stopped_{false}, muted_{false};
    std::atomic<uint32_t> sent_{0}, got_{0};
    MediaState state_ = MediaState::New;

    std::mutex mu_;  // jobs, rx and tx
    std::condition_variable cv_;
    std::deque<std::function<void()>> jobs_;
    std::deque<uint8_t> rx_;
    std::deque<std::vector<uint8_t>> tx_;

    void post(std::function<void()> f) {
        std::lock_guard<std::mutex> l(mu_);
        jobs_.push_back(std::move(f));
    }

    void destroy_pc() {
        if (pc_) {
            peer_connection_close(pc_);
            peer_connection_destroy(pc_);
            pc_ = nullptr;
        }
        for (auto& p : ice_pass_) std::fill(p.begin(), p.end(), '\0');
    }

    void set_state(MediaState s) {
        if (s == state_) return;
        state_ = s;
        if (s == MediaState::Connected) start_audio();
        if (hooks_.state) hooks_.state(s);
    }

    static void on_state(PeerConnectionState s, void* user) {
        auto* self = static_cast<PeerMedia*>(user);
        switch (s) {
            case PEER_CONNECTION_CHECKING: self->set_state(MediaState::Checking); break;
            case PEER_CONNECTION_CONNECTED: self->set_state(MediaState::Connected); break;
            case PEER_CONNECTION_FAILED:
            case PEER_CONNECTION_DISCONNECTED:
            case PEER_CONNECTION_CLOSED: self->set_state(MediaState::Failed); break;
            default: break;
        }
    }

    // Called from peer_connection_loop with one RTP payload of A-law bytes.
    static void on_audio(uint8_t* data, size_t size, void* user) {
        auto* self = static_cast<PeerMedia*>(user);
        std::lock_guard<std::mutex> l(self->mu_);
        self->rx_.insert(self->rx_.end(), data, data + size);
        while (self->rx_.size() > kRxMax) self->rx_.pop_front();
        self->got_++;
    }

    void net_loop() {
        while (!quit_) {
            std::deque<std::function<void()>> jobs;
            std::deque<std::vector<uint8_t>> tx;
            {
                std::lock_guard<std::mutex> l(mu_);
                jobs.swap(jobs_);
                tx.swap(tx_);
            }
            for (auto& j : jobs) j();
            if (!pc_) break;
            peer_connection_loop(pc_);
            if (state_ == MediaState::Connected) {
                for (auto& f : tx) {
                    peer_connection_send_audio(pc_, f.data(), f.size());
                    sent_++;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    void start_audio() {
        if (!audio_ || audio_th_.joinable()) return;
        audio_quit_ = false;
        audio_th_ = std::thread([this] { audio_loop(); });
    }

    void stop_audio() {
        audio_quit_ = true;
        if (audio_) audio_->close();  // wakes a blocked read
        if (audio_th_.joinable()) audio_th_.join();
    }

    // Every 20 ms: one mic frame out, one frame of their audio to the speaker.
    void audio_loop() {
        std::string err;
        if (!audio_->open(err)) {
            T5LOG("call", "audio: %s", err.c_str());
            return;
        }
        SpeexEchoState* echo = speex_echo_state_init(kFrame, kEchoTail);
        SpeexPreprocessState* pre = speex_preprocess_state_init(kFrame, 8000);
        int rate = 8000, on = 1, level = 12000, noise = -30;
        speex_echo_ctl(echo, SPEEX_ECHO_SET_SAMPLING_RATE, &rate);
        speex_preprocess_ctl(pre, SPEEX_PREPROCESS_SET_ECHO_STATE, echo);
        speex_preprocess_ctl(pre, SPEEX_PREPROCESS_SET_DENOISE, &on);
        speex_preprocess_ctl(pre, SPEEX_PREPROCESS_SET_NOISE_SUPPRESS, &noise);
        speex_preprocess_ctl(pre, SPEEX_PREPROCESS_SET_AGC, &on);
        float lvl = float(level);
        speex_preprocess_ctl(pre, SPEEX_PREPROCESS_SET_AGC_LEVEL, &lvl);

        int16_t mic[kFrame], far[kFrame], clean[kFrame];
        uint8_t got[kFrame];
        bool primed = false;
        while (!audio_quit_ && audio_->read(mic)) {
            size_t have;
            {
                std::lock_guard<std::mutex> l(mu_);
                have = rx_.size();
                // Wait for 40 ms of their audio before playing, so small
                // network hiccups don't click.
                if (!primed && have >= 2 * kFrame) primed = true;
                if (primed && have >= size_t(kFrame)) {
                    for (int i = 0; i < kFrame; i++) {
                        got[i] = rx_.front();
                        rx_.pop_front();
                    }
                } else {
                    if (have == 0) primed = false;
                    have = 0;
                }
            }
            if (have) {
                for (int i = 0; i < kFrame; i++) far[i] = alaw_decode(got[i]);
            } else {
                memset(far, 0, sizeof(far));
            }
            audio_->write(far);
            speex_echo_cancellation(echo, mic, far, clean);
            speex_preprocess_run(pre, clean);
            std::vector<uint8_t> out(kFrame);
            for (int i = 0; i < kFrame; i++) out[i] = alaw_encode(muted_ ? 0 : clean[i]);
            std::lock_guard<std::mutex> l(mu_);
            tx_.push_back(std::move(out));
            while (tx_.size() > kTxMax) tx_.pop_front();
        }
        speex_preprocess_state_destroy(pre);
        speex_echo_state_destroy(echo);
    }
};

}  // namespace

std::unique_ptr<CallMedia> make_call_media(std::shared_ptr<CallAudio> audio) {
    return std::unique_ptr<CallMedia>(new PeerMedia(std::move(audio)));
}

bool call_media_available() { return true; }

}  // namespace t5

#else  // no WebRTC in this build

namespace t5 {
std::unique_ptr<CallMedia> make_call_media(std::shared_ptr<CallAudio>) { return nullptr; }
bool call_media_available() { return false; }
}  // namespace t5

#endif
