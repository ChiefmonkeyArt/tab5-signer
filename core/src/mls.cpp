// C++ side of the Cordn MLS member (see t5/mls.h). Without the Rust library
// the envelope helpers still work and Member calls fail with a clear error.
#include "t5/mls.h"

#include <ctime>

#include "t5/json.h"

#ifdef T5_HAVE_FIPS
extern "C" {
struct T5Buf {
    uint8_t* p;
    size_t n;
};
::t5mls_member* t5mls_new(const uint8_t* id, size_t n);
::t5mls_member* t5mls_load(const uint8_t* b, size_t n);
void t5mls_free(::t5mls_member* m);
void t5mls_buf_free(T5Buf* b);
void t5mls_error(::t5mls_member* m, char* out, size_t cap);
int t5mls_save(::t5mls_member* m, T5Buf* out);
int t5mls_key_package(::t5mls_member* m, uint64_t now, T5Buf* kp, T5Buf* ref);
int t5mls_join(::t5mls_member* m, const uint8_t* w, size_t n, uint64_t now, T5Buf* gid);
int t5mls_groups(::t5mls_member* m, T5Buf* out);
int t5mls_info(::t5mls_member* m, const uint8_t* gid, size_t gn, T5Buf* out);
int t5mls_process(::t5mls_member* m, const uint8_t* gid, size_t gn, const uint8_t* msg, size_t n, uint64_t now, T5Buf* json,
                  T5Buf* data);
int t5mls_send(::t5mls_member* m, const uint8_t* gid, size_t gn, const uint8_t* d, size_t n, const uint8_t* aad, size_t an,
               T5Buf* out);
int t5mls_update(::t5mls_member* m, const uint8_t* gid, size_t gn, T5Buf* out);
int t5mls_forget(::t5mls_member* m, const uint8_t* gid, size_t gn);
}
#endif

namespace t5 {
namespace mls {

// ---------------------------------------------------------------- envelope

Event make_envelope(const std::string& pubkey, const std::string& content, int kind, const std::vector<Tag>& tags,
                    int64_t created_at) {
    Event e;
    e.pubkey = pubkey;
    e.created_at = created_at ? created_at : (int64_t)std::time(nullptr);
    e.kind = kind;
    e.tags = tags;
    e.content = content;
    e.id = to_hex(e.compute_id());
    return e;
}

std::string encode_envelope(const Event& ev) {
    Event e = ev;
    e.sig.clear();  // to_json leaves it out
    return e.to_json();
}

bool open_envelope(const Bytes& b, const std::string& sender, Event& out, std::string& err) {
    Json j = json_parse(std::string(b.begin(), b.end()));
    if (!j || !cJSON_IsObject(j.get())) return err = "envelope is not JSON", false;
    if (cJSON_GetObjectItemCaseSensitive(j.get(), "sig")) return err = "envelope has a sig", false;
    Event e;
    if (!Event::from_cjson(j.get(), e) || e.id.empty()) return err = "bad envelope", false;
    if (e.id != to_hex(e.compute_id())) return err = "envelope id mismatch", false;
    if (e.pubkey != sender) return err = "envelope pubkey is not the sender", false;
    out = std::move(e);
    return true;
}

// ---------------------------------------------------------------- member

#ifdef T5_HAVE_FIPS

bool available() { return true; }

namespace {
struct Buf {
    T5Buf b{nullptr, 0};
    ~Buf() { t5mls_buf_free(&b); }
    Bytes bytes() const { return Bytes(b.p, b.p + b.n); }
    std::string str() const { return std::string(reinterpret_cast<const char*>(b.p), b.n); }
};
const uint8_t* u8(const std::string& s) { return reinterpret_cast<const uint8_t*>(s.data()); }

std::vector<std::string> strings(const cJSON* a) {
    std::vector<std::string> v;
    const cJSON* x;
    cJSON_ArrayForEach(x, a) v.push_back(cJSON_IsString(x) ? x->valuestring : "");
    return v;
}
}  // namespace

Member::~Member() {
    if (m_) t5mls_free(m_);
}

bool Member::fail(const char* what) {
    char b[256];
    t5mls_error(m_, b, sizeof b);
    err_ = std::string(what) + ": " + b;
    return false;
}

bool Member::create(const std::string& pubkey) {
    if (m_) t5mls_free(m_);
    m_ = t5mls_new(u8(pubkey), pubkey.size());
    pub_ = pubkey;
    if (!m_) err_ = "could not create the MLS member";
    return m_ != nullptr;
}

bool Member::load(const Bytes& blob) {
    if (m_) t5mls_free(m_);
    m_ = t5mls_load(blob.data(), blob.size());
    if (!m_) return err_ = "MLS state is damaged or from another version", false;
    // The identity is the first record after the 8-byte header.
    if (blob.size() >= 12) {
        size_t n = (size_t)blob[8] << 24 | (size_t)blob[9] << 16 | (size_t)blob[10] << 8 | blob[11];
        if (12 + n <= blob.size()) pub_.assign(blob.begin() + 12, blob.begin() + 12 + n);
    }
    return true;
}

bool Member::save(Bytes& blob) {
    Buf b;
    if (t5mls_save(m_, &b.b)) return fail("save");
    blob = b.bytes();
    return true;
}

bool Member::key_package(int64_t now, Bytes& kp, std::string& ref) {
    Buf a, r;
    if (t5mls_key_package(m_, (uint64_t)now, &a.b, &r.b)) return fail("key package");
    kp = a.bytes();
    ref = to_hex(r.bytes());
    return true;
}

bool Member::join(const Bytes& welcome, int64_t now, std::string& gid) {
    Buf g;
    if (t5mls_join(m_, welcome.data(), welcome.size(), (uint64_t)now, &g.b)) return fail("join");
    gid = g.str();
    return true;
}

std::vector<std::string> Member::rooms() {
    Buf b;
    if (t5mls_groups(m_, &b.b)) return {};
    Json j = json_parse(b.str());
    return strings(j.get());
}

bool Member::info(const std::string& gid, RoomInfo& out) {
    Buf b;
    if (t5mls_info(m_, u8(gid), gid.size(), &b.b)) return fail("room");
    Json j = json_parse(b.str());
    if (!j) return err_ = "room: bad reply", false;
    out = RoomInfo{};
    out.epoch = (uint64_t)json_num(j.get(), "epoch");
    out.me = (int)json_num(j.get(), "me", -1);
    out.members = strings(cJSON_GetObjectItemCaseSensitive(j.get(), "members"));
    out.admins = strings(cJSON_GetObjectItemCaseSensitive(j.get(), "admins"));
    out.name = json_str(j.get(), "name");
    out.description = json_str(j.get(), "description");
    return true;
}

bool Member::process(const std::string& gid, const Bytes& sealed, int64_t now, Incoming& out) {
    Buf j, d;
    if (t5mls_process(m_, u8(gid), gid.size(), sealed.data(), sealed.size(), (uint64_t)now, &j.b, &d.b))
        return fail("message");
    Json r = json_parse(j.str());
    out = Incoming{};
    std::string type = json_str(r.get(), "type");
    out.epoch = (uint64_t)json_num(r.get(), "epoch");
    if (type == "app") {
        out.type = Incoming::App;
        out.sender = json_str(r.get(), "sender");
        // Cordn: the authenticated data is the sender pubkey, and must match
        // both the MLS credential and the envelope.
        if (json_str(r.get(), "aad") != out.sender) return err_ = "message: sender mismatch", false;
        if (!open_envelope(d.bytes(), out.sender, out.event, err_)) return err_ = "message: " + err_, false;
    } else if (type == "commit") {
        out.type = Incoming::Commit;
        out.sender = json_str(r.get(), "committer");
        out.removed = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r.get(), "removed"));
    } else if (type == "proposal") {
        out.type = Incoming::Proposal;
    }
    return true;
}

bool Member::send(const std::string& gid, const Event& ev, Bytes& sealed) {
    if (ev.pubkey != pub_) return err_ = "send: envelope is not ours", false;
    std::string body = encode_envelope(ev);
    Buf b;
    if (t5mls_send(m_, u8(gid), gid.size(), u8(body), body.size(), u8(pub_), pub_.size(), &b.b)) return fail("send");
    sealed = b.bytes();
    return true;
}

bool Member::send_text(const std::string& gid, const std::string& text, Bytes& sealed) {
    return send(gid, make_envelope(pub_, text), sealed);
}

bool Member::update(const std::string& gid, Bytes& sealed) {
    Buf b;
    if (t5mls_update(m_, u8(gid), gid.size(), &b.b)) return fail("update");
    sealed = b.bytes();
    return true;
}

void Member::forget(const std::string& gid) {
    if (m_) t5mls_forget(m_, u8(gid), gid.size());
}

#else  // no Rust library

bool available() { return false; }
Member::~Member() {}
bool Member::fail(const char*) { return err_ = "MLS is not in this build", false; }
bool Member::create(const std::string&) { return fail(""); }
bool Member::load(const Bytes&) { return fail(""); }
bool Member::save(Bytes&) { return fail(""); }
bool Member::key_package(int64_t, Bytes&, std::string&) { return fail(""); }
bool Member::join(const Bytes&, int64_t, std::string&) { return fail(""); }
std::vector<std::string> Member::rooms() { return {}; }
bool Member::info(const std::string&, RoomInfo&) { return fail(""); }
bool Member::process(const std::string&, const Bytes&, int64_t, Incoming&) { return fail(""); }
bool Member::send(const std::string&, const Event&, Bytes&) { return fail(""); }
bool Member::send_text(const std::string&, const std::string&, Bytes&) { return fail(""); }
bool Member::update(const std::string&, Bytes&) { return fail(""); }
void Member::forget(const std::string&) {}

#endif

}  // namespace mls
}  // namespace t5
