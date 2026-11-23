// Voice calls (stage 13): Nostr-signalled WebRTC, the way 0xchat does it.
//
// Call setup travels as NIP-100 kind 25050 rumors inside NIP-17 gift wraps
// (kind 1059, "k" tag 25050 for offers and 25051 for the rest, 60 s
// expiration), so relays see neither who is calling nor the SDP. The audio
// itself goes peer to peer, or through a TURN server you run, encrypted
// with DTLS-SRTP. Audio is G.711 A-law (PCMA) at 8 kHz, which every WebRTC
// app can take.
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "t5/event.h"
#include "t5/keys.h"

namespace t5 {

// ------------------------------------------------------------ signalling

enum class SignalType { Offer, Answer, Candidate, Disconnect };
const char* signal_type_name(SignalType t);

// Why a call ended, as 0xchat names it in "disconnect" messages.
namespace hangup {
constexpr const char* kHangUp = "hangUp";      // caller gave up, or either side hung up
constexpr const char* kReject = "reject";      // callee declined
constexpr const char* kTimeout = "timeout";    // nobody answered in time
constexpr const char* kBusy = "inCalling";     // callee is already on a call
}  // namespace hangup

struct CallSignal {
    SignalType type = SignalType::Offer;
    std::string from, to;     // hex pubkeys
    std::string offer_id;     // id of the offer rumor this belongs to ("" on the offer itself)
    std::string session_id;   // chosen by the caller, echoed by both sides
    std::string media;        // offers: "audio" or "video"
    std::string sdp;          // offer and answer
    std::string candidate;    // "candidate:..." line (no "a=")
    std::string sdp_mid;
    int mline = 0;
    std::string reason;       // disconnect
    int64_t at = 0;           // rumor created_at (real time, not fuzzed)
    std::string id;           // rumor id
};

// The kind 25050 rumor for `s` (from = me). Unsigned, id set, like NIP-17.
Event signal_rumor(const Key32& me, const CallSignal& s);
// Reads a rumor back. False if it isn't a call signal meant for `me_hex`.
bool parse_signal(const Event& rumor, const std::string& me_hex, CallSignal& out);
// The kind to put in the gift wrap's "k" tag.
inline int signal_wrap_kind(SignalType t) { return t == SignalType::Offer ? 25050 : 25051; }
constexpr int kSignalTtl = 60;  // seconds; also how long a call may ring

// ------------------------------------------------------------ settings

struct IceServer {
    std::string url;   // stun:host:port or turn:host:port
    std::string user, pass;
};

struct CallSettings {
    bool enabled = true;          // take calls at all
    bool anyone = false;          // ring for anyone, not just people you've messaged
    bool relay_only = false;      // only use the TURN server: hides your IP from callers
    std::vector<IceServer> ice;   // your own STUN/TURN; empty = direct only (same network or open NAT)
};
std::string call_settings_json(const CallSettings& s);
bool parse_call_settings(const std::string& json, CallSettings& s);
// Sealed for storage with a key derived from the nsec (AES-256-GCM, hex).
bool call_settings_seal(const Key32& key, const CallSettings& s, std::string& blob);
bool call_settings_open(const Key32& key, const std::string& blob, CallSettings& s);
// Checks a STUN/TURN URL: stun: or turn:, a host, an optional port, UDP only.
bool ice_url_valid(const std::string& url, std::string& err);

// ------------------------------------------------------------ SDP helpers

// The audio section's mid in an SDP ("" if none).
std::string sdp_audio_mid(const std::string& sdp);
// True if the SDP offers PCMA (payload 8 or an rtpmap for PCMA/8000).
bool sdp_has_pcma(const std::string& sdp);
// Rewrites libpeer's answer so it matches the offer: same m= lines in the
// same order with the same mids (WebRTC apps reject anything else); only
// our audio section is accepted, anything else (video, data) is refused
// with port 0.
std::string sdp_fit_answer(const std::string& answer, const std::string& offer);
// Drops a=candidate lines that aren't relay candidates.
std::string sdp_relay_only(const std::string& sdp);

// ------------------------------------------------------------ G.711 A-law

uint8_t alaw_encode(int16_t pcm);
int16_t alaw_decode(uint8_t a);

// ------------------------------------------------------------ media

// Platform audio for calls: 8 kHz mono, 20 ms frames (160 samples).
constexpr int kCallFrame = 160;  // samples per 20 ms frame at 8 kHz mono

class CallAudio {
   public:
    virtual ~CallAudio() = default;
    virtual bool open(std::string& err) = 0;
    // Blocks until a whole mic frame is ready (about 20 ms). False when closed.
    virtual bool read(int16_t* frame) = 0;
    virtual void write(const int16_t* frame) = 0;
    virtual void close() = 0;
    virtual void set_speaker(bool loud) { (void)loud; }  // loudspeaker vs quiet (handset-ish) level
};

enum class MediaState { New, Checking, Connected, Failed, Closed };

// One WebRTC peer connection with audio (libpeer + speexdsp on both builds).
class CallMedia {
   public:
    virtual ~CallMedia() = default;
    struct Hooks {
        std::function<void(const std::string& sdp)> local_sdp;  // our offer or answer, candidates included
        std::function<void(MediaState)> state;
    };
    // Offerer: gathers candidates (blocks a moment for STUN/TURN), then
    // local_sdp(offer). Answerer: call set_remote(offer) and local_sdp(answer) follows.
    virtual bool start(bool offerer, const CallSettings& cfg, Hooks hooks, std::string& err) = 0;
    virtual void set_remote(const std::string& sdp, bool is_offer) = 0;
    virtual void add_candidate(const std::string& candidate) = 0;
    virtual void set_muted(bool m) = 0;
    virtual void set_speaker(bool loud) = 0;
    virtual void stop() = 0;
    // Diagnostics: frames sent and received so far.
    virtual void counts(uint32_t& sent, uint32_t& got) const = 0;
};

// libpeer engine using `audio`, or nullptr when this build has no WebRTC.
std::unique_ptr<CallMedia> make_call_media(std::shared_ptr<CallAudio> audio);
bool call_media_available();

// ------------------------------------------------------------ calls

enum class CallState {
    Idle,
    Calling,     // we offered, waiting for them to pick up
    Ringing,     // they offered, waiting for us
    Connecting,  // answered, setting up the audio path
    Active,
    Ended,       // shown briefly, then Idle
};
const char* call_state_name(CallState s);

struct CallInfo {
    CallState state = CallState::Idle;
    std::string peer;          // hex
    bool outgoing = false;
    bool video_offer = false;  // they asked for video; we answer voice only
    bool muted = false, speaker = true;
    uint64_t started_ms = 0;   // platform_millis() when it began ringing
    uint64_t active_ms = 0;    // when audio connected
    std::string end_reason;    // hangup::* or a local message
    std::string end_text;      // plain words for the screen
    uint32_t frames_sent = 0, frames_got = 0;
};

class Calls {
   public:
    // `send` delivers one rumor to `to` (gift-wrapped with signal_wrap_kind
    // and kSignalTtl); it may block, Calls calls it from its own thread.
    // `known` says whether someone is a contact (for "contacts only").
    using Send = std::function<bool(const std::string& to, const Event& rumor, int wrap_kind, std::string& err)>;
    using Known = std::function<bool(const std::string& peer)>;
    using MakeMedia = std::function<std::unique_ptr<CallMedia>()>;
    Calls(const Key32& me, Send send, MakeMedia make_media, Known known);
    ~Calls();

    void set_settings(const CallSettings& s);
    CallSettings settings() const;

    bool call(const std::string& peer_hex, std::string& err);
    bool answer(std::string& err);
    void decline();
    void hang_up();
    void set_muted(bool m);
    void set_speaker(bool loud);

    // Feed every unwrapped rumor of kind 25050 here (any thread).
    void on_rumor(const Event& rumor);
    // Timeouts and the short "ended" screen; call a few times a second.
    void tick();

    CallInfo info() const;
    std::function<void()> on_change;  // any thread

    // Test hooks.
    void set_clock(std::function<uint64_t()> ms, std::function<int64_t()> unix_s);

   private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

}  // namespace t5
