// Voice calls: NIP-100 signalling (0xchat-compatible), settings, SDP fixes,
// G.711 and the call state machine. The WebRTC engine is call_media.cpp.
#include "t5/call.h"

#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <sstream>
#include <thread>

#include "t5/bytes.h"
#include "t5/crypto.h"
#include "t5/json.h"
#include "t5/platform.h"

namespace t5 {

// ------------------------------------------------------------ signalling

const char* signal_type_name(SignalType t) {
    switch (t) {
        case SignalType::Offer: return "offer";
        case SignalType::Answer: return "answer";
        case SignalType::Candidate: return "candidate";
        case SignalType::Disconnect: return "disconnect";
    }
    return "?";
}

Event signal_rumor(const Key32& me, const CallSignal& s) {
    Event e;
    e.pubkey = to_hex(me);
    e.created_at = s.at ? s.at : platform_unix_time();
    e.kind = 25050;
    // 0xchat always sends an "e" tag; empty on the offer itself.
    e.tags = {{"type", signal_type_name(s.type)}, {"p", s.to}, {"e", s.offer_id}};
    Json c(cJSON_CreateObject());
    if (s.type == SignalType::Offer || s.type == SignalType::Answer) {
        cJSON* d = cJSON_AddObjectToObject(c.get(), "description");
        cJSON_AddStringToObject(d, "sdp", s.sdp.c_str());
        cJSON_AddStringToObject(d, "type", s.type == SignalType::Offer ? "offer" : "answer");
    } else if (s.type == SignalType::Candidate) {
        cJSON* d = cJSON_AddObjectToObject(c.get(), "candidate");
        cJSON_AddNumberToObject(d, "sdpMLineIndex", s.mline);
        cJSON_AddStringToObject(d, "sdpMid", s.sdp_mid.c_str());
        cJSON_AddStringToObject(d, "candidate", s.candidate.c_str());
    }
    cJSON_AddStringToObject(c.get(), "session_id", s.session_id.c_str());
    if (s.type == SignalType::Offer) cJSON_AddStringToObject(c.get(), "media", s.media.empty() ? "audio" : s.media.c_str());
    if (s.type == SignalType::Disconnect) cJSON_AddStringToObject(c.get(), "reason", s.reason.c_str());
    e.content = json_print(c.get());
    Key32 id = e.compute_id();
    e.id = to_hex(id);
    return e;
}

bool parse_signal(const Event& r, const std::string& me_hex, CallSignal& out) {
    if (r.kind != 25050 || r.pubkey.size() != 64) return false;
    std::string type, to;
    bool has_e = false;
    out = CallSignal();
    for (auto& t : r.tags) {
        if (t.size() < 2) continue;
        if (t[0] == "type") type = t[1];
        else if (t[0] == "p") to = t[1];
        else if (t[0] == "e") {
            out.offer_id = t[1];
            has_e = true;
        } else if (t[0] == "h") return false;  // group calls: not yet
    }
    if (to != me_hex) return false;
    if (type == "offer") out.type = SignalType::Offer;
    else if (type == "answer") out.type = SignalType::Answer;
    else if (type == "candidate") out.type = SignalType::Candidate;
    else if (type == "disconnect") out.type = SignalType::Disconnect;
    else return false;
    if (!has_e || out.offer_id.empty()) out.offer_id = out.type == SignalType::Offer ? r.id : "";
    out.from = r.pubkey;
    out.to = to;
    out.at = r.created_at;
    out.id = r.id;
    Json c = json_parse(r.content);
    if (!c || !cJSON_IsObject(c.get())) return false;
    out.session_id = json_str(c.get(), "session_id");
    if (out.session_id.empty() || out.session_id.size() > 200) return false;
    switch (out.type) {
        case SignalType::Offer:
        case SignalType::Answer: {
            const cJSON* d = cJSON_GetObjectItemCaseSensitive(c.get(), "description");
            out.sdp = json_str(d, "sdp");
            if (out.sdp.empty() || out.sdp.size() > 32000) return false;
            out.media = json_str(c.get(), "media", "audio");
            break;
        }
        case SignalType::Candidate: {
            const cJSON* d = cJSON_GetObjectItemCaseSensitive(c.get(), "candidate");
            out.candidate = json_str(d, "candidate");
            out.sdp_mid = json_str(d, "sdpMid");
            out.mline = int(json_num(d, "sdpMLineIndex"));
            if (out.candidate.empty() || out.candidate.size() > 500) return false;
            break;
        }
        case SignalType::Disconnect:
            out.reason = json_str(c.get(), "reason");
            break;
    }
    return true;
}

// ------------------------------------------------------------ settings

std::string call_settings_json(const CallSettings& s) {
    Json j(cJSON_CreateObject());
    cJSON_AddBoolToObject(j.get(), "enabled", s.enabled);
    cJSON_AddBoolToObject(j.get(), "anyone", s.anyone);
    cJSON_AddBoolToObject(j.get(), "relay_only", s.relay_only);
    cJSON* a = cJSON_AddArrayToObject(j.get(), "ice");
    for (auto& i : s.ice) {
        cJSON* o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "url", i.url.c_str());
        if (!i.user.empty()) cJSON_AddStringToObject(o, "user", i.user.c_str());
        if (!i.pass.empty()) cJSON_AddStringToObject(o, "pass", i.pass.c_str());
        cJSON_AddItemToArray(a, o);
    }
    return json_print(j.get());
}

bool parse_call_settings(const std::string& json, CallSettings& s) {
    Json j = json_parse(json);
    if (!j || !cJSON_IsObject(j.get())) return false;
    CallSettings o;
    o.enabled = !cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(j.get(), "enabled"));
    o.anyone = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(j.get(), "anyone"));
    o.relay_only = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(j.get(), "relay_only"));
    const cJSON* a = cJSON_GetObjectItemCaseSensitive(j.get(), "ice");
    const cJSON* it;
    cJSON_ArrayForEach(it, a) {
        IceServer i{json_str(it, "url"), json_str(it, "user"), json_str(it, "pass")};
        std::string err;
        if (ice_url_valid(i.url, err) && o.ice.size() < 4) o.ice.push_back(i);
    }
    s = o;
    return true;
}

static const char kCallAad[] = "t5-call-v1";

bool call_settings_seal(const Key32& key, const CallSettings& c, std::string& blob) {
    std::string js = call_settings_json(c);
    Bytes plain(js.begin(), js.end()), cipher;
    secure_zero(&js[0], js.size());
    Bytes iv = random_bytes(12);
    uint8_t tag[16];
    bool ok = aes256_gcm_encrypt(key.data(), iv.data(), (const uint8_t*)kCallAad, sizeof kCallAad - 1, plain,
                                 cipher, tag);
    secure_zero(plain.data(), plain.size());
    if (!ok) return false;
    Bytes all(iv);
    all.insert(all.end(), tag, tag + 16);
    all.insert(all.end(), cipher.begin(), cipher.end());
    blob = to_hex(all);
    return true;
}

bool call_settings_open(const Key32& key, const std::string& blob, CallSettings& c) {
    Bytes all, plain;
    if (!from_hex(blob, all) || all.size() < 28) return false;
    Bytes cipher(all.begin() + 28, all.end());
    if (!aes256_gcm_decrypt(key.data(), all.data(), (const uint8_t*)kCallAad, sizeof kCallAad - 1, cipher,
                            all.data() + 12, plain))
        return false;
    std::string js(plain.begin(), plain.end());
    secure_zero(plain.data(), plain.size());
    bool ok = parse_call_settings(js, c);
    secure_zero(&js[0], js.size());
    return ok;
}

bool ice_url_valid(const std::string& url, std::string& err) {
    std::string u = url;
    if (u.compare(0, 6, "turns:") == 0 || u.compare(0, 6, "stuns:") == 0) {
        err = "TLS (turns:) isn't supported yet. Use turn: on UDP, usually port 3478.";
        return false;
    }
    if (u.compare(0, 5, "stun:") != 0 && u.compare(0, 5, "turn:") != 0) {
        err = "Start it with turn: or stun:";
        return false;
    }
    std::string rest = u.substr(5);
    size_t q = rest.find('?');
    if (q != std::string::npos) {
        std::string opt = rest.substr(q + 1);
        if (opt != "transport=udp") {
            err = "Only UDP works for now (transport=udp).";
            return false;
        }
        rest = rest.substr(0, q);
    }
    size_t colon = rest.rfind(':');
    std::string host = colon == std::string::npos ? rest : rest.substr(0, colon);
    if (colon != std::string::npos) {
        std::string port = rest.substr(colon + 1);
        if (port.empty() || port.size() > 5 || port.find_first_not_of("0123456789") != std::string::npos ||
            std::stoi(port) < 1 || std::stoi(port) > 65535) {
            err = "That port doesn't look right.";
            return false;
        }
    }
    if (host.empty() || host.size() > 63 || host.find_first_of(" /@[]") != std::string::npos) {
        err = host.size() > 63 ? "Host name is too long (63 characters at most)." : "That host doesn't look right.";
        return false;
    }
    return true;
}

// ------------------------------------------------------------ SDP helpers

namespace {

std::vector<std::string> sdp_lines(const std::string& sdp) {
    std::vector<std::string> out;
    std::string line;
    std::istringstream in(sdp);
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) out.push_back(line);
    }
    return out;
}

std::string join(const std::vector<std::string>& lines) {
    std::string s;
    for (auto& l : lines) s += l + "\r\n";
    return s;
}

struct Sdp {
    std::vector<std::string> session;
    std::vector<std::vector<std::string>> media;  // each starts with its m= line
};

Sdp split(const std::string& sdp) {
    Sdp s;
    for (auto& l : sdp_lines(sdp)) {
        if (l.compare(0, 2, "m=") == 0) s.media.push_back({l});
        else if (s.media.empty()) s.session.push_back(l);
        else s.media.back().push_back(l);
    }
    return s;
}

std::string attr(const std::vector<std::string>& sec, const std::string& name) {
    for (auto& l : sec)
        if (l.compare(0, name.size(), name) == 0) return l.substr(name.size());
    return "";
}

}  // namespace

std::string sdp_audio_mid(const std::string& sdp) {
    for (auto& m : split(sdp).media)
        if (m[0].compare(0, 8, "m=audio ") == 0) return attr(m, "a=mid:");
    return "";
}

bool sdp_has_pcma(const std::string& sdp) {
    for (auto& m : split(sdp).media) {
        if (m[0].compare(0, 8, "m=audio ") != 0) continue;
        for (auto& l : m)
            if (l.find("PCMA/8000") != std::string::npos) return true;
        // Static payload 8 needs no rtpmap.
        std::istringstream in(m[0]);
        std::string tok;
        int n = 0;
        while (in >> tok)
            if (++n > 3 && tok == "8") return true;
    }
    return false;
}

std::string sdp_fit_answer(const std::string& answer, const std::string& offer) {
    Sdp a = split(answer), o = split(offer);
    const std::vector<std::string>* ours = nullptr;
    for (auto& m : a.media)
        if (m[0].compare(0, 8, "m=audio ") == 0) ours = &m;
    if (!ours || o.media.empty()) return answer;
    // Session-level ICE and DTLS lines move into each accepted section, as
    // browsers write them; harmless either way.
    std::vector<std::string> session, shared;
    for (auto& l : a.session) {
        if (l.compare(0, 14, "a=group:BUNDLE") == 0) continue;
        if (l.compare(0, 12, "a=ice-ufrag:") == 0 || l.compare(0, 10, "a=ice-pwd:") == 0 ||
            l.compare(0, 14, "a=fingerprint:") == 0 || l.compare(0, 8, "a=setup:") == 0)
            shared.push_back(l);
        else
            session.push_back(l);
    }
    std::vector<std::vector<std::string>> out;
    std::string bundle;
    bool used = false;
    for (auto& m : o.media) {
        std::string mid = attr(m, "a=mid:");
        bool audio = m[0].compare(0, 8, "m=audio ") == 0;
        if (audio && !used) {
            used = true;
            std::vector<std::string> sec;
            for (auto& l : *ours) {
                if (l.compare(0, 6, "a=mid:") == 0) continue;
                if (l.compare(0, 12, "a=candidate:") == 0) continue;
                sec.push_back(l);
            }
            sec.insert(sec.begin() + 1, shared.begin(), shared.end());
            if (!mid.empty()) sec.push_back("a=mid:" + mid);
            for (auto& l : *ours)
                if (l.compare(0, 12, "a=candidate:") == 0) sec.push_back(l);
            for (auto& l : a.session)  // libpeer puts candidates at the end of the session part
                if (l.compare(0, 12, "a=candidate:") == 0) sec.push_back(l);
            out.push_back(sec);
            if (!mid.empty()) bundle += " " + mid;
        } else {
            // Refuse it: same media and protocol, port 0, same mid.
            std::istringstream in(m[0]);
            std::string kind, port, proto, fmt;
            in >> kind >> port >> proto >> fmt;
            std::vector<std::string> sec = {kind + " 0 " + proto + " " + (fmt.empty() ? "0" : fmt),
                                            "c=IN IP4 0.0.0.0"};
            // Chrome repeats ICE and DTLS lines here; werift needs them.
            sec.insert(sec.end(), shared.begin(), shared.end());
            sec.push_back("a=inactive");
            if (!mid.empty()) sec.push_back("a=mid:" + mid);
            // Keep the offered codec's rtpmap: some stacks (werift) refuse a
            // rejected section that names no codec.
            for (auto& l : m)
                if (!fmt.empty() && l.compare(0, 10 + fmt.size(), "a=rtpmap:" + fmt + " ") == 0)
                    sec.push_back(l);
            out.push_back(sec);
        }
    }
    // Candidates that libpeer left in the session part are now in the audio section.
    std::vector<std::string> sess;
    for (auto& l : session)
        if (l.compare(0, 12, "a=candidate:") != 0) sess.push_back(l);
    // a=group goes right after t=.
    std::vector<std::string> lines;
    for (auto& l : sess) {
        lines.push_back(l);
        if (l.compare(0, 2, "t=") == 0 && !bundle.empty()) lines.push_back("a=group:BUNDLE" + bundle);
    }
    for (auto& m : out) lines.insert(lines.end(), m.begin(), m.end());
    return join(lines);
}

std::string sdp_relay_only(const std::string& sdp) {
    std::vector<std::string> out;
    for (auto& l : sdp_lines(sdp)) {
        if (l.compare(0, 12, "a=candidate:") == 0 && l.find(" typ relay") == std::string::npos) continue;
        out.push_back(l);
    }
    return join(out);
}

// ------------------------------------------------------------ G.711 A-law

uint8_t alaw_encode(int16_t pcm) {
    int s = pcm;
    int sign = s >= 0 ? 0x80 : 0;
    if (!sign) s = -s - 1;  // ones' complement, as the reference coder does
    if (s > 32767) s = 32767;
    int v = s >> 3;  // 13-bit magnitude
    uint8_t a;
    if (v < 32) {
        a = uint8_t(v >> 1);
    } else {
        int seg = 1;
        for (int t = v >> 5; t > 1; t >>= 1) seg++;
        a = uint8_t((seg << 4) | ((v >> seg) & 0x0f));
    }
    return uint8_t((a | sign) ^ 0x55);
}

int16_t alaw_decode(uint8_t a) {
    a ^= 0x55;
    int seg = (a >> 4) & 0x07, t = (a & 0x0f) << 4;
    if (seg == 0) t += 8;
    else t = (t + 0x108) << (seg - 1);
    return int16_t((a & 0x80) ? t : -t);
}

// ------------------------------------------------------------ calls

const char* call_state_name(CallState s) {
    switch (s) {
        case CallState::Idle: return "idle";
        case CallState::Calling: return "calling";
        case CallState::Ringing: return "ringing";
        case CallState::Connecting: return "connecting";
        case CallState::Active: return "active";
        case CallState::Ended: return "ended";
    }
    return "?";
}

struct Calls::Impl {
    Key32 me{};
    std::string me_hex;
    Send send;
    MakeMedia make_media;
    Known known;
    std::function<uint64_t()> ms = [] { return platform_millis(); };
    std::function<int64_t()> unix_s = [] { return platform_unix_time(); };

    mutable std::mutex mu;
    CallSettings cfg;
    CallInfo info;
    uint32_t gen = 0;  // bumps on every new call; stale work checks it
    std::string session_id, offer_id, remote_sdp;
    uint64_t answered_ms = 0, ended_ms = 0;
    bool remote_set = false;
    std::vector<std::string> pending;  // their candidates before the media is ready
    std::unique_ptr<CallMedia> media;
    std::function<void()>* on_change = nullptr;

    // One worker runs sends and media calls in order, off the UI and relay threads.
    std::thread worker;
    std::mutex qmu;
    std::condition_variable qcv;
    std::deque<std::function<void()>> q;
    bool quit = false;

    void post(std::function<void()> f) {
        {
            std::lock_guard<std::mutex> l(qmu);
            q.push_back(std::move(f));
        }
        qcv.notify_one();
    }
    void run() {
        for (;;) {
            std::function<void()> f;
            {
                std::unique_lock<std::mutex> l(qmu);
                qcv.wait(l, [&] { return quit || !q.empty(); });
                if (q.empty()) return;
                f = std::move(q.front());
                q.pop_front();
            }
            f();
        }
    }
    void changed() {
        if (on_change && *on_change) (*on_change)();
    }

    // Sends one signal on the worker. Caller holds no lock.
    void signal(const std::string& to, CallSignal s, uint32_t g, bool end_on_fail) {
        s.to = to;
        if (!s.at) s.at = unix_s();  // same clock that judges incoming signals
        post([this, s, g, end_on_fail] {
            Event r = signal_rumor(me, s);
            if (s.type == SignalType::Offer) {
                std::lock_guard<std::mutex> l(mu);
                if (g == gen) offer_id = r.id;
            }
            std::string err;
            bool ok = send(s.to, r, signal_wrap_kind(s.type), err);
            T5LOG("call", "sent %s: %s", signal_type_name(s.type), ok ? "ok" : err.c_str());
            if (!ok && end_on_fail) {
                bool c = false;
                {
                    std::lock_guard<std::mutex> l(mu);
                    if (g == gen && info.state != CallState::Ended && info.state != CallState::Idle) {
                        end_locked("unreachable", "Couldn't reach them. Check Wi-Fi.");
                        c = true;
                    }
                }
                if (c) changed();
            }
        });
    }

    CallSignal base(SignalType t) const {
        CallSignal s;
        s.type = t;
        s.from = me_hex;
        s.session_id = session_id;
        s.offer_id = t == SignalType::Offer ? "" : offer_id;
        return s;
    }

    // Moves to Ended and stops the media (on the worker). Holds mu.
    void end_locked(const std::string& reason, const std::string& text) {
        info.state = CallState::Ended;
        info.end_reason = reason;
        info.end_text = text;
        T5LOG("call", "ended: %s (%s)", reason.c_str(), text.c_str());
        ended_ms = ms();
        pending.clear();
        remote_sdp.clear();
        if (media) {
            uint32_t s = 0, g = 0;
            media->counts(s, g);
            info.frames_sent = s;
            info.frames_got = g;
            std::shared_ptr<CallMedia> m(media.release());
            post([m] { m->stop(); });
        }
    }

    // Media for this call; its hooks only touch the call they belong to.
    bool start_media(bool offerer, uint32_t g, std::string& err) {
        std::unique_ptr<CallMedia> m = make_media ? make_media() : nullptr;
        if (!m) {
            err = "This build can't make calls.";
            return false;
        }
        media = std::move(m);
        CallMedia* raw = media.get();
        CallSettings c = cfg;
        std::string peer = info.peer;
        post([this, raw, offerer, g, c, peer] {
            {
                std::lock_guard<std::mutex> l(mu);
                if (g != gen || media.get() != raw) return;
            }
            CallMedia::Hooks h;
            h.local_sdp = [this, g, offerer, peer](const std::string& sdp) {
                CallSignal s;
                {
                    std::lock_guard<std::mutex> l(mu);
                    if (g != gen) return;
                    s = base(offerer ? SignalType::Offer : SignalType::Answer);
                }
                s.sdp = sdp;
                s.media = "audio";
                signal(peer, s, g, true);
            };
            h.state = [this, g](MediaState st) {
                bool c = false;
                {
                    std::lock_guard<std::mutex> l(mu);
                    if (g != gen) return;
                    if (st == MediaState::Connected && info.state == CallState::Connecting) {
                        info.state = CallState::Active;
                        info.active_ms = ms();
                        T5LOG("call", "audio connected");
                        c = true;
                    } else if (st == MediaState::Failed &&
                               (info.state == CallState::Connecting || info.state == CallState::Active ||
                                info.state == CallState::Calling)) {
                        bool was_active = info.state == CallState::Active;
                        std::string p = info.peer;
                        CallSignal s = base(SignalType::Disconnect);
                        s.reason = hangup::kHangUp;
                        end_locked("failed", was_active ? "Call dropped" : "Couldn't connect the audio");
                        signal(p, s, g, false);
                        c = true;
                    }
                }
                if (c) changed();
            };
            std::string e;
            if (!raw->start(offerer, c, h, e)) {
                bool ch = false;
                {
                    std::lock_guard<std::mutex> l(mu);
                    if (g == gen && info.state != CallState::Ended && info.state != CallState::Idle) {
                        end_locked("failed", e.empty() ? "Couldn't start the audio" : e);
                        ch = true;
                    }
                }
                if (ch) changed();
            }
        });
        return true;
    }

    // Gives the media their SDP and any candidates that came early. Holds mu.
    void feed_remote_locked(bool is_offer) {
        if (!media || remote_sdp.empty()) return;
        CallMedia* raw = media.get();
        std::string sdp = remote_sdp;
        std::vector<std::string> cands;
        cands.swap(pending);
        remote_set = true;
        uint32_t g = gen;
        post([this, raw, sdp, is_offer, cands, g] {
            {
                std::lock_guard<std::mutex> l(mu);
                if (g != gen || media.get() != raw) return;
            }
            raw->set_remote(sdp, is_offer);
            for (auto& c : cands) raw->add_candidate(c);
        });
    }

    bool busy() const { return info.state != CallState::Idle && info.state != CallState::Ended; }
};

Calls::Calls(const Key32& me, Send send, MakeMedia make_media, Known known) : d_(new Impl) {
    d_->me = me;
    d_->me_hex = to_hex(me);
    d_->send = std::move(send);
    d_->make_media = std::move(make_media);
    d_->known = std::move(known);
    d_->on_change = &on_change;
    d_->worker = std::thread([this] { d_->run(); });
}

Calls::~Calls() {
    {
        std::lock_guard<std::mutex> l(d_->mu);
        d_->gen++;
        if (d_->media) {
            std::shared_ptr<CallMedia> m(d_->media.release());
            d_->post([m] { m->stop(); });
        }
    }
    {
        std::lock_guard<std::mutex> l(d_->qmu);
        d_->quit = true;
    }
    d_->qcv.notify_all();
    if (d_->worker.joinable()) d_->worker.join();
}

void Calls::set_settings(const CallSettings& s) {
    std::lock_guard<std::mutex> l(d_->mu);
    d_->cfg = s;
}

CallSettings Calls::settings() const {
    std::lock_guard<std::mutex> l(d_->mu);
    return d_->cfg;
}

void Calls::set_clock(std::function<uint64_t()> ms, std::function<int64_t()> unix_s) {
    std::lock_guard<std::mutex> l(d_->mu);
    d_->ms = std::move(ms);
    d_->unix_s = std::move(unix_s);
}

bool Calls::call(const std::string& peer, std::string& err) {
    {
        std::lock_guard<std::mutex> l(d_->mu);
        if (d_->busy()) {
            err = "You're already on a call.";
            return false;
        }
        if (peer.size() != 64 || peer == d_->me_hex) {
            err = "Pick someone to call.";
            return false;
        }
        uint32_t g = ++d_->gen;
        d_->info = CallInfo();
        d_->info.state = CallState::Calling;
        d_->info.peer = peer;
        d_->info.outgoing = true;
        d_->info.started_ms = d_->ms();
        d_->session_id = d_->me_hex + "-" + peer;  // as 0xchat does
        d_->offer_id.clear();
        d_->remote_set = false;
        d_->pending.clear();
        if (!d_->start_media(true, g, err)) {
            d_->info = CallInfo();
            return false;
        }
    }
    d_->changed();
    return true;
}

bool Calls::answer(std::string& err) {
    {
        std::lock_guard<std::mutex> l(d_->mu);
        if (d_->info.state != CallState::Ringing) {
            err = "Nobody is calling.";
            return false;
        }
        d_->info.state = CallState::Connecting;
        d_->answered_ms = d_->ms();
        if (!d_->start_media(false, d_->gen, err)) {
            CallSignal s = d_->base(SignalType::Disconnect);
            s.reason = hangup::kReject;
            d_->signal(d_->info.peer, s, d_->gen, false);
            d_->end_locked("failed", err);
            return false;
        }
        d_->feed_remote_locked(true);
    }
    d_->changed();
    return true;
}

void Calls::decline() {
    {
        std::lock_guard<std::mutex> l(d_->mu);
        if (d_->info.state != CallState::Ringing) return;
        CallSignal s = d_->base(SignalType::Disconnect);
        s.reason = hangup::kReject;
        d_->signal(d_->info.peer, s, d_->gen, false);
        d_->end_locked(hangup::kReject, "Declined");
    }
    d_->changed();
}

void Calls::hang_up() {
    {
        std::lock_guard<std::mutex> l(d_->mu);
        if (d_->info.state == CallState::Ringing) {
            // Same as declining.
            CallSignal s = d_->base(SignalType::Disconnect);
            s.reason = hangup::kReject;
            d_->signal(d_->info.peer, s, d_->gen, false);
            d_->end_locked(hangup::kReject, "Declined");
        } else if (d_->busy()) {
            CallSignal s = d_->base(SignalType::Disconnect);
            s.reason = hangup::kHangUp;
            d_->signal(d_->info.peer, s, d_->gen, false);
            bool was_calling = d_->info.state == CallState::Calling;
            d_->end_locked(hangup::kHangUp, was_calling ? "Cancelled" : "Call ended");
        } else {
            return;
        }
    }
    d_->changed();
}

void Calls::set_muted(bool m) {
    {
        std::lock_guard<std::mutex> l(d_->mu);
        d_->info.muted = m;
        if (d_->media) d_->media->set_muted(m);
    }
    d_->changed();
}

void Calls::set_speaker(bool loud) {
    {
        std::lock_guard<std::mutex> l(d_->mu);
        d_->info.speaker = loud;
        if (d_->media) d_->media->set_speaker(loud);
    }
    d_->changed();
}

void Calls::on_rumor(const Event& r) {
    CallSignal s;
    if (!parse_signal(r, d_->me_hex, s)) return;
    bool c = false;
    {
        std::lock_guard<std::mutex> l(d_->mu);
        int64_t now = d_->unix_s();
        if (s.at < now - kSignalTtl || s.at > now + kSignalTtl) {
            T5LOG("call", "ignored an old %s", signal_type_name(s.type));
            return;
        }
        bool ours = s.from == d_->info.peer && s.session_id == d_->session_id;
        switch (s.type) {
            case SignalType::Offer: {
                if (d_->busy()) {
                    if (ours) return;  // a repeat of the call we're on
                    CallSignal b;
                    b.type = SignalType::Disconnect;
                    b.from = d_->me_hex;
                    b.session_id = s.session_id;
                    b.offer_id = s.offer_id;
                    b.reason = hangup::kBusy;
                    d_->signal(s.from, b, d_->gen, false);
                    return;
                }
                // Stay silent when calls are off or the caller is a stranger:
                // a reply would tell them the device is online.
                if (!d_->cfg.enabled) return;
                if (!d_->cfg.anyone && !(d_->known && d_->known(s.from))) {
                    T5LOG("call", "ignored a call from someone you haven't messaged");
                    return;
                }
                if (!sdp_has_pcma(s.sdp)) {
                    CallSignal b;
                    b.type = SignalType::Disconnect;
                    b.from = d_->me_hex;
                    b.session_id = s.session_id;
                    b.offer_id = s.offer_id;
                    b.reason = hangup::kReject;
                    d_->signal(s.from, b, d_->gen, false);
                    T5LOG("call", "declined a call without G.711 audio");
                    return;
                }
                d_->gen++;
                d_->info = CallInfo();
                d_->info.state = CallState::Ringing;
                T5LOG("call", "ringing (%s)", s.media == "video" ? "video offered, answering voice only" : "voice");
                d_->info.peer = s.from;
                d_->info.video_offer = s.media == "video";
                d_->info.started_ms = d_->ms();
                d_->session_id = s.session_id;
                d_->offer_id = s.offer_id;
                d_->remote_sdp = s.sdp;
                d_->remote_set = false;
                d_->pending.clear();
                c = true;
                break;
            }
            case SignalType::Answer:
                if (!ours || d_->info.state != CallState::Calling) return;
                d_->info.state = CallState::Connecting;
                d_->answered_ms = d_->ms();
                d_->remote_sdp = s.sdp;
                d_->feed_remote_locked(false);
                c = true;
                break;
            case SignalType::Candidate:
                if (!ours || !d_->busy()) return;
                if (d_->media && d_->remote_set) {
                    CallMedia* raw = d_->media.get();
                    uint32_t g = d_->gen;
                    std::string cand = s.candidate;
                    d_->post([this, raw, g, cand] {
                        {
                            std::lock_guard<std::mutex> l(d_->mu);
                            if (g != d_->gen || d_->media.get() != raw) return;
                        }
                        raw->add_candidate(cand);
                    });
                } else if (d_->pending.size() < 20) {
                    d_->pending.push_back(s.candidate);
                }
                break;
            case SignalType::Disconnect: {
                if (!ours || !d_->busy()) return;
                std::string text = "Call ended";
                if (s.reason == hangup::kReject) text = "They declined";
                else if (s.reason == hangup::kBusy) text = "They're on another call";
                else if (s.reason == hangup::kTimeout) text = d_->info.outgoing ? "No answer" : "Missed call";
                else if (d_->info.state == CallState::Ringing) text = "Missed call";
                d_->end_locked(s.reason.empty() ? hangup::kHangUp : s.reason, text);
                c = true;
                break;
            }
        }
    }
    if (c) d_->changed();
}

void Calls::tick() {
    bool c = false;
    {
        std::lock_guard<std::mutex> l(d_->mu);
        uint64_t now = d_->ms();
        auto& i = d_->info;
        if (i.state == CallState::Calling && now - i.started_ms > uint64_t(kSignalTtl) * 1000) {
            CallSignal s = d_->base(SignalType::Disconnect);
            s.reason = hangup::kTimeout;
            d_->signal(i.peer, s, d_->gen, false);
            d_->end_locked(hangup::kTimeout, "No answer");
            c = true;
        } else if (i.state == CallState::Ringing && now - i.started_ms > uint64_t(kSignalTtl) * 1000) {
            d_->end_locked(hangup::kTimeout, "Missed call");
            c = true;
        } else if (i.state == CallState::Connecting && now - d_->answered_ms > 30000) {
            CallSignal s = d_->base(SignalType::Disconnect);
            s.reason = hangup::kHangUp;
            d_->signal(i.peer, s, d_->gen, false);
            d_->end_locked("failed", "Couldn't connect the audio");
            c = true;
        } else if (i.state == CallState::Ended && now - d_->ended_ms > 4000) {
            i = CallInfo();
            c = true;
        } else if (i.state == CallState::Active && d_->media) {
            uint32_t s = 0, g = 0;
            d_->media->counts(s, g);
            i.frames_sent = s;
            i.frames_got = g;
        }
    }
    if (c) d_->changed();
}

CallInfo Calls::info() const {
    std::lock_guard<std::mutex> l(d_->mu);
    return d_->info;
}

}  // namespace t5
