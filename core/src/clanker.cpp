#include "t5/clanker.h"

#include <cstring>

#include "t5/crypto.h"
#include "t5/event.h"
#include "t5/json.h"
#include "t5/platform.h"

namespace t5 {

static const char* kAad = "t5-clanker-v1";
static const char* kKey = "clanker.cfg";

// ---------------------------------------------------------------- WAV

static void put16(Bytes& b, uint16_t v) {
    b.push_back(uint8_t(v));
    b.push_back(uint8_t(v >> 8));
}
static void put32(Bytes& b, uint32_t v) {
    for (int i = 0; i < 4; i++) b.push_back(uint8_t(v >> (8 * i)));
}

Bytes wav_encode(const std::vector<int16_t>& pcm, int rate) {
    Bytes b;
    uint32_t data = uint32_t(pcm.size() * 2);
    b.reserve(44 + data);
    const char* riff = "RIFF";
    b.insert(b.end(), riff, riff + 4);
    put32(b, 36 + data);
    const char* wf = "WAVEfmt ";
    b.insert(b.end(), wf, wf + 8);
    put32(b, 16);
    put16(b, 1);  // PCM
    put16(b, 1);  // mono
    put32(b, uint32_t(rate));
    put32(b, uint32_t(rate) * 2);
    put16(b, 2);
    put16(b, 16);
    const char* d = "data";
    b.insert(b.end(), d, d + 4);
    put32(b, data);
    for (int16_t s : pcm) put16(b, uint16_t(s));
    return b;
}

static uint32_t rd32(const std::string& s, size_t i) {
    return uint32_t(uint8_t(s[i])) | uint32_t(uint8_t(s[i + 1])) << 8 | uint32_t(uint8_t(s[i + 2])) << 16 |
           uint32_t(uint8_t(s[i + 3])) << 24;
}
static uint16_t rd16(const std::string& s, size_t i) { return uint16_t(uint8_t(s[i]) | uint8_t(s[i + 1]) << 8); }

bool wav_decode(const std::string& w, std::vector<int16_t>& pcm, int& rate) {
    pcm.clear();
    if (w.size() < 12 || w.compare(0, 4, "RIFF") != 0 || w.compare(8, 4, "WAVE") != 0) return false;
    int ch = 0, bits = 0;
    rate = 0;
    size_t i = 12;
    while (i + 8 <= w.size()) {
        std::string id = w.substr(i, 4);
        uint32_t n = rd32(w, i + 4);
        size_t body = i + 8;
        // Streamed WAVs may give 0 or 0xFFFFFFFF for the data size: read to the end.
        size_t end = (n == 0 || n == 0xFFFFFFFFu || body + n > w.size()) ? w.size() : body + n;
        if (id == "fmt " && end - body >= 16) {
            uint16_t fmt = rd16(w, body);
            ch = rd16(w, body + 2);
            rate = int(rd32(w, body + 4));
            bits = rd16(w, body + 14);
            if (fmt != 1 && fmt != 0xFFFE) return false;
        } else if (id == "data") {
            if (bits != 16 || ch < 1 || ch > 2 || rate <= 0) return false;
            size_t frames = (end - body) / size_t(2 * ch);
            pcm.resize(frames);
            for (size_t f = 0; f < frames; f++) {
                int v = 0;
                for (int c = 0; c < ch; c++) v += int16_t(rd16(w, body + (f * ch + c) * 2));
                pcm[f] = int16_t(v / ch);
            }
            return true;
        }
        i = body + n + (n & 1);
        if (n == 0 || n == 0xFFFFFFFFu) break;
    }
    return false;
}

// ---------------------------------------------------------------- NIP-98

bool nip98_header(Signer& s, const std::string& url, const std::string& method, const std::string& body,
                  std::string& out) {
    Event e;
    e.kind = 27235;
    e.created_at = platform_unix_time();
    e.tags.push_back({"u", url});
    e.tags.push_back({"method", method});
    if (!body.empty()) e.tags.push_back({"payload", to_hex(sha256(body))});
    if (!s.sign_local(e)) return false;
    std::string j = e.to_json();
    out = "Nostr " + base64_encode(reinterpret_cast<const uint8_t*>(j.data()), j.size());
    return true;
}

// ---------------------------------------------------------------- settings

Clanker::Clanker(Storage& st, Signer& signer) : st_(st), signer_(signer) {}
Clanker::~Clanker() { close(); }

bool Clanker::is_open() const {
    std::lock_guard<std::recursive_mutex> l(mu_);
    return open_;
}

bool Clanker::store(const std::string& plain) {
    Bytes iv = random_bytes(12), ct;
    uint8_t tag[16];
    if (!aes256_gcm_encrypt(key_.data(), iv.data(), reinterpret_cast<const uint8_t*>(kAad), strlen(kAad),
                            Bytes(plain.begin(), plain.end()), ct, tag))
        return false;
    Bytes blob = iv;
    blob.insert(blob.end(), tag, tag + 16);
    blob.insert(blob.end(), ct.begin(), ct.end());
    return st_.put(kKey, blob);
}

bool Clanker::load(std::string& out) {
    Bytes b, pt;
    if (!st_.get(kKey, b) || b.size() < 28) return false;
    if (!aes256_gcm_decrypt(key_.data(), b.data(), reinterpret_cast<const uint8_t*>(kAad), strlen(kAad),
                            Bytes(b.begin() + 28, b.end()), b.data() + 12, pt))
        return false;
    out.assign(pt.begin(), pt.end());
    secure_zero(pt.data(), pt.size());
    return true;
}

bool Clanker::open(std::string& err) {
    std::lock_guard<std::recursive_mutex> l(mu_);
    if (open_) return true;
    if (!signer_.derive_app_key("clanker", key_)) {
        err = "unlock the device first";
        return false;
    }
    open_ = true;
    cfg_ = ClankerSettings{};
    std::string s;
    if (load(s)) {
        Json j = json_parse(s);
        secure_zero(&s[0], s.size());
        if (j) {
            ClankerSettings d;
            cfg_.url = json_str(j.get(), "url");
            cfg_.auth = json_str(j.get(), "auth", d.auth);
            cfg_.api_key = json_str(j.get(), "key");
            cfg_.model = json_str(j.get(), "model");
            cfg_.stt_model = json_str(j.get(), "stt", d.stt_model);
            cfg_.tts_model = json_str(j.get(), "tts", d.tts_model);
            cfg_.voice = json_str(j.get(), "voice", d.voice);
            cfg_.system = json_str(j.get(), "system", d.system);
            cfg_.speak = cJSON_IsTrue(cJSON_GetObjectItem(j.get(), "speak")) ||
                         !cJSON_GetObjectItem(j.get(), "speak");
        }
    }
    return true;
}

void Clanker::close() {
    std::lock_guard<std::recursive_mutex> l(mu_);
    if (!cfg_.api_key.empty()) secure_zero(&cfg_.api_key[0], cfg_.api_key.size());
    for (auto& m : hist_)
        if (!m.text.empty()) secure_zero(&m.text[0], m.text.size());
    hist_.clear();
    cfg_ = ClankerSettings{};
    secure_zero(key_.data(), key_.size());
    open_ = false;
}

ClankerSettings Clanker::settings() const {
    std::lock_guard<std::recursive_mutex> l(mu_);
    return cfg_;
}

bool Clanker::configured() const {
    std::lock_guard<std::recursive_mutex> l(mu_);
    return open_ && !cfg_.url.empty();
}

bool Clanker::save_settings(const ClankerSettings& in, std::string& err) {
    std::lock_guard<std::recursive_mutex> l(mu_);
    if (!open_) {
        err = "unlock the device first";
        return false;
    }
    ClankerSettings s = in;
    while (!s.url.empty() && (s.url.back() == '/' || s.url.back() == ' ')) s.url.pop_back();
    if (!s.url.empty()) {
        bool tls;
        std::string host, path;
        int port;
        if (!parse_http_url(s.url + "/", tls, host, port, path, err)) return false;
    }
    if (s.auth != "nostr" && s.auth != "key" && s.auth != "none") s.auth = "nostr";
    if (s.auth == "key" && s.api_key.empty()) {
        err = "add the API key";
        return false;
    }
    Json j(cJSON_CreateObject());
    cJSON_AddStringToObject(j.get(), "url", s.url.c_str());
    cJSON_AddStringToObject(j.get(), "auth", s.auth.c_str());
    cJSON_AddStringToObject(j.get(), "key", s.api_key.c_str());
    cJSON_AddStringToObject(j.get(), "model", s.model.c_str());
    cJSON_AddStringToObject(j.get(), "stt", s.stt_model.c_str());
    cJSON_AddStringToObject(j.get(), "tts", s.tts_model.c_str());
    cJSON_AddStringToObject(j.get(), "voice", s.voice.c_str());
    cJSON_AddStringToObject(j.get(), "system", s.system.c_str());
    cJSON_AddBoolToObject(j.get(), "speak", s.speak);
    std::string p = json_print(j.get());
    bool ok = store(p);
    secure_zero(&p[0], p.size());
    if (!ok) {
        err = "could not save";
        return false;
    }
    cfg_ = s;
    return true;
}

std::vector<ClankerMsg> Clanker::history() const {
    std::lock_guard<std::recursive_mutex> l(mu_);
    return hist_;
}

void Clanker::clear() {
    std::lock_guard<std::recursive_mutex> l(mu_);
    hist_.clear();
}

// ---------------------------------------------------------------- calls

bool Clanker::call(const std::string& method, const std::string& path, const std::string& body,
                   const std::string& content_type, const std::string& accept, size_t max_reply, int timeout_ms,
                   HttpResponse& out, std::string& err) {
    ClankerSettings s = settings();
    if (s.url.empty()) {
        err = "set the clanker's address first";
        return false;
    }
    std::string url = s.url + path;
    HttpHeaders h;
    if (!content_type.empty()) h.push_back({"Content-Type", content_type});
    if (!accept.empty()) h.push_back({"Accept", accept});
    if (s.auth == "key") {
        h.push_back({"Authorization", "Bearer " + s.api_key});
    } else if (s.auth == "nostr") {
        std::string a;
        if (!nip98_header(signer_, url, method, body, a)) {
            err = "unlock the device first";
            return false;
        }
        h.push_back({"Authorization", a});
    }
    if (!http_request_ex(method, url, body, h, timeout_ms, max_reply, out, err)) return false;
    if (out.status == 401 || out.status == 403) {
        err = s.auth == "nostr" ? "the clanker didn't accept this device's npub" : "the clanker refused the key";
        return false;
    }
    if (out.status < 200 || out.status >= 300) {
        Json j = json_parse(out.body);
        std::string m;
        if (j) {
            const cJSON* e = cJSON_GetObjectItem(j.get(), "error");
            m = cJSON_IsString(e) ? e->valuestring : json_str(e, "message");
        }
        err = "clanker error " + std::to_string(out.status) + (m.empty() ? "" : ": " + m.substr(0, 120));
        return false;
    }
    return true;
}

bool Clanker::ask(const std::string& text, std::string& reply, std::string& err) {
    ClankerSettings s = settings();
    std::vector<ClankerMsg> ctx;
    {
        std::lock_guard<std::recursive_mutex> l(mu_);
        if (!open_) {
            err = "unlock the device first";
            return false;
        }
        hist_.push_back({true, text, platform_unix_time()});
        size_t from = hist_.size() > kMaxTurns ? hist_.size() - kMaxTurns : 0;
        ctx.assign(hist_.begin() + long(from), hist_.end());
    }
    Json j(cJSON_CreateObject());
    if (!s.model.empty()) cJSON_AddStringToObject(j.get(), "model", s.model.c_str());
    cJSON_AddBoolToObject(j.get(), "stream", false);
    cJSON* msgs = cJSON_AddArrayToObject(j.get(), "messages");
    auto add = [&](const char* role, const std::string& t) {
        cJSON* m = cJSON_CreateObject();
        cJSON_AddStringToObject(m, "role", role);
        cJSON_AddStringToObject(m, "content", t.c_str());
        cJSON_AddItemToArray(msgs, m);
    };
    if (!s.system.empty()) add("system", s.system);
    for (auto& m : ctx) add(m.mine ? "user" : "assistant", m.text);
    HttpResponse r;
    bool ok = call("POST", "/chat/completions", json_print(j.get()), "application/json", "", 1u << 20, 90000, r, err);
    if (ok) {
        Json o = json_parse(r.body);
        const cJSON* ch = o ? cJSON_GetObjectItem(o.get(), "choices") : nullptr;
        const cJSON* c0 = cJSON_IsArray(ch) ? cJSON_GetArrayItem(ch, 0) : nullptr;
        reply = json_str(cJSON_GetObjectItem(c0, "message"), "content");
        // Thinking models: drop <think>...</think>.
        size_t a = reply.find("<think>"), b = reply.find("</think>");
        if (a != std::string::npos && b != std::string::npos && b > a) reply.erase(a, b + 8 - a);
        while (!reply.empty() && (reply[0] == '\n' || reply[0] == ' ')) reply.erase(0, 1);
        while (!reply.empty() && (reply.back() == '\n' || reply.back() == ' ')) reply.pop_back();
        if (reply.empty()) {
            err = "the clanker sent an empty reply";
            ok = false;
        }
    }
    std::lock_guard<std::recursive_mutex> l(mu_);
    if (ok)
        hist_.push_back({false, reply, platform_unix_time()});
    else if (!hist_.empty() && hist_.back().mine && hist_.back().text == text)
        hist_.pop_back();  // let the user try again
    return ok;
}

bool Clanker::transcribe(const std::vector<int16_t>& pcm, int rate, std::string& text, std::string& err) {
    if (pcm.size() < size_t(rate) / 4) {
        err = "too short: hold the button while you talk";
        return false;
    }
    ClankerSettings s = settings();
    Bytes wav = wav_encode(pcm, rate);
    std::string bnd = "t5" + to_hex(random_bytes(12));
    std::string body;
    auto field = [&](const char* name, const std::string& v) {
        body += "--" + bnd + "\r\nContent-Disposition: form-data; name=\"" + name + "\"\r\n\r\n" + v + "\r\n";
    };
    field("model", s.stt_model);
    field("response_format", "json");
    body += "--" + bnd + "\r\nContent-Disposition: form-data; name=\"file\"; filename=\"speech.wav\"\r\n" +
            "Content-Type: audio/wav\r\n\r\n";
    body.append(reinterpret_cast<const char*>(wav.data()), wav.size());
    body += "\r\n--" + bnd + "--\r\n";
    HttpResponse r;
    if (!call("POST", "/audio/transcriptions", body, "multipart/form-data; boundary=" + bnd, "", 1u << 20, 60000, r,
              err))
        return false;
    Json o = json_parse(r.body);
    text = o ? json_str(o.get(), "text") : r.body;
    while (!text.empty() && (text[0] == ' ' || text[0] == '\n')) text.erase(0, 1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\n')) text.pop_back();
    if (text.empty()) {
        err = "didn't catch that";
        return false;
    }
    return true;
}

bool Clanker::speak(const std::string& text, std::vector<int16_t>& pcm, int& rate, std::string& err) {
    ClankerSettings s = settings();
    // Keep audio short enough for memory (about a minute of speech).
    std::string t = text.size() > 900 ? text.substr(0, 900) : text;
    Json j(cJSON_CreateObject());
    cJSON_AddStringToObject(j.get(), "model", s.tts_model.c_str());
    cJSON_AddStringToObject(j.get(), "input", t.c_str());
    cJSON_AddStringToObject(j.get(), "voice", s.voice.c_str());
    cJSON_AddStringToObject(j.get(), "response_format", "wav");
    HttpResponse r;
    if (!call("POST", "/audio/speech", json_print(j.get()), "application/json", "audio/wav", 6u << 20, 60000, r, err))
        return false;
    if (!wav_decode(r.body, pcm, rate)) {
        err = "the clanker's voice wasn't a WAV file";
        return false;
    }
    return true;
}

bool Clanker::test(std::string& summary, std::string& err) {
    HttpResponse r;
    if (!call("GET", "/models", "", "", "", 1u << 20, 15000, r, err)) return false;
    Json o = json_parse(r.body);
    const cJSON* d = o ? cJSON_GetObjectItem(o.get(), "data") : nullptr;
    int n = cJSON_IsArray(d) ? cJSON_GetArraySize(d) : 0;
    std::string first = n ? json_str(cJSON_GetArrayItem(d, 0), "id") : "";
    summary = "Connected. " + std::to_string(n) + (n == 1 ? " model" : " models") +
              (first.empty() ? "" : ", e.g. " + first);
    return true;
}

}  // namespace t5
