#include "t5/cashu.h"

#include <secp256k1.h>

#include <algorithm>
#include <cstring>

#include "t5/crypto.h"
#include "t5/http.h"
#include "t5/json.h"
#include "t5/keys.h"
#include "t5/platform.h"
#include "t5/ws.h"

namespace t5 {
namespace cashu {

static secp256k1_context* ctx() {
    static secp256k1_context* c = nullptr;
    if (!c) {
        c = secp256k1_context_create(SECP256K1_CONTEXT_NONE);
        uint8_t seed[32];
        platform_random(seed, 32);
        if (!secp256k1_context_randomize(c, seed)) abort();
        secure_zero(seed, 32);
    }
    return c;
}

uint64_t Token::total() const {
    uint64_t t = 0;
    for (auto& p : proofs) t += p.amount;
    return t;
}

// ---------------------------------------------------------------- crypto

static bool parse_pt(const Bytes& b, secp256k1_pubkey& p) {
    return b.size() == 33 && secp256k1_ec_pubkey_parse(ctx(), &p, b.data(), 33) == 1;
}
static Bytes ser_pt(const secp256k1_pubkey& p) {
    Bytes o(33);
    size_t n = 33;
    secp256k1_ec_pubkey_serialize(ctx(), o.data(), &n, &p, SECP256K1_EC_COMPRESSED);
    return o;
}

bool hash_to_curve(const uint8_t* msg, size_t n, Bytes& point) {
    static const char DST[] = "Secp256k1_HashToCurve_Cashu_";
    Bytes m(DST, DST + sizeof(DST) - 1);
    m.insert(m.end(), msg, msg + n);
    Key32 mh = sha256(m);
    for (uint32_t ctr = 0; ctr < 65536; ctr++) {
        uint8_t buf[36];
        std::memcpy(buf, mh.data(), 32);
        buf[32] = uint8_t(ctr);
        buf[33] = uint8_t(ctr >> 8);
        buf[34] = uint8_t(ctr >> 16);
        buf[35] = uint8_t(ctr >> 24);
        Key32 h = sha256(buf, 36);
        uint8_t cand[33];
        cand[0] = 0x02;
        std::memcpy(cand + 1, h.data(), 32);
        secp256k1_pubkey p;
        if (secp256k1_ec_pubkey_parse(ctx(), &p, cand, 33)) {
            point.assign(cand, cand + 33);
            return true;
        }
    }
    return false;
}

bool blind(const uint8_t* secret, size_t n, const Key32& r, Bytes& B_) {
    Bytes Y;
    secp256k1_pubkey p;
    if (!hash_to_curve(secret, n, Y) || !parse_pt(Y, p)) return false;
    if (!secp256k1_ec_pubkey_tweak_add(ctx(), &p, r.data())) return false;  // Y + rG
    B_ = ser_pt(p);
    return true;
}

bool unblind(const Bytes& C_, const Key32& r, const Bytes& K, Bytes& C) {
    secp256k1_pubkey c_, rk;
    if (!parse_pt(C_, c_) || !parse_pt(K, rk)) return false;
    if (!secp256k1_ec_pubkey_tweak_mul(ctx(), &rk, r.data())) return false;  // rK
    if (!secp256k1_ec_pubkey_negate(ctx(), &rk)) return false;
    const secp256k1_pubkey* ins[2] = {&c_, &rk};
    secp256k1_pubkey out;
    if (!secp256k1_ec_pubkey_combine(ctx(), &out, ins, 2)) return false;  // C_ - rK
    C = ser_pt(out);
    return true;
}

bool sign_blinded(const Bytes& B_, const Key32& k, Bytes& C_) {
    secp256k1_pubkey p;
    if (!parse_pt(B_, p) || !secp256k1_ec_pubkey_tweak_mul(ctx(), &p, k.data())) return false;
    C_ = ser_pt(p);
    return true;
}

std::vector<uint64_t> split_amount(uint64_t a) {
    std::vector<uint64_t> o;
    for (int b = 63; b >= 0; b--)
        if (a >> b & 1) o.push_back(uint64_t(1) << b);
    return o;
}

// ---------------------------------------------------------------- base64url

static bool b64url_decode(std::string s, Bytes& out) {
    s.erase(std::remove_if(s.begin(), s.end(), [](char c) { return c == ' ' || c == '\n' || c == '\r'; }),
            s.end());
    for (auto& c : s) {
        if (c == '-') c = '+';
        else if (c == '_') c = '/';
    }
    while (!s.empty() && s.back() == '=') s.pop_back();
    while (s.size() % 4) s += '=';
    return base64_decode(s, out);
}

static std::string b64url_encode(const Bytes& b) {
    std::string s = base64_encode(b);
    for (auto& c : s) {
        if (c == '+') c = '-';
        else if (c == '/') c = '_';
    }
    while (!s.empty() && s.back() == '=') s.pop_back();
    return s;
}

// ---------------------------------------------------------------- minimal CBOR

namespace {
struct Cbor {
    enum Type { UINT, NEG, BYTES, TEXT, ARRAY, MAP, OTHER } t = OTHER;
    uint64_t u = 0;
    std::string s;
    std::vector<Cbor> a;                        // array items, or map as k,v,k,v
    const Cbor* get(const char* key) const {
        if (t != MAP) return nullptr;
        for (size_t i = 0; i + 1 < a.size(); i += 2)
            if (a[i].t == TEXT && a[i].s == key) return &a[i + 1];
        return nullptr;
    }
};

struct CborReader {
    const uint8_t* p;
    size_t n, i = 0;
    bool arg(uint8_t ai, uint64_t& v) {
        if (ai < 24) { v = ai; return true; }
        int len = ai == 24 ? 1 : ai == 25 ? 2 : ai == 26 ? 4 : ai == 27 ? 8 : 0;
        if (!len || i + size_t(len) > n) return false;
        v = 0;
        for (int k = 0; k < len; k++) v = v << 8 | p[i++];
        return true;
    }
    bool read(Cbor& out, int depth) {
        if (depth > 8 || i >= n) return false;
        uint8_t ib = p[i++];
        uint8_t mt = ib >> 5, ai = ib & 31;
        uint64_t v;
        if (mt == 7) {  // simple values: false/true/null
            out.t = Cbor::OTHER;
            return ai < 24;
        }
        if (!arg(ai, v)) return false;
        switch (mt) {
            case 0: out.t = Cbor::UINT; out.u = v; return true;
            case 1: out.t = Cbor::NEG; out.u = v; return true;
            case 2:
            case 3:
                if (v > n - i) return false;
                out.t = mt == 2 ? Cbor::BYTES : Cbor::TEXT;
                out.s.assign(reinterpret_cast<const char*>(p + i), size_t(v));
                i += size_t(v);
                return true;
            case 4:
            case 5: {
                uint64_t cnt = mt == 5 ? v * 2 : v;
                if (cnt > n) return false;
                out.t = mt == 4 ? Cbor::ARRAY : Cbor::MAP;
                out.a.resize(size_t(cnt));
                for (auto& x : out.a)
                    if (!read(x, depth + 1)) return false;
                return true;
            }
            case 6: return read(out, depth + 1);  // tag: take the content
        }
        return false;
    }
};

struct CborWriter {
    Bytes o;
    void head(uint8_t mt, uint64_t v) {
        if (v < 24) { o.push_back(uint8_t(mt << 5 | v)); return; }
        int len = v < 0x100 ? 1 : v < 0x10000 ? 2 : v < 0x100000000ULL ? 4 : 8;
        o.push_back(uint8_t(mt << 5 | (len == 1 ? 24 : len == 2 ? 25 : len == 4 ? 26 : 27)));
        for (int k = len - 1; k >= 0; k--) o.push_back(uint8_t(v >> (8 * k)));
    }
    void text(const std::string& s) { head(3, s.size()); o.insert(o.end(), s.begin(), s.end()); }
    void bytes(const Bytes& b) { head(2, b.size()); o.insert(o.end(), b.begin(), b.end()); }
};
}  // namespace

// ---------------------------------------------------------------- tokens

static bool from_v3(const std::string& json, Token& t, std::string& err) {
    Json j = json_parse(json);
    cJSON* arr = j ? cJSON_GetObjectItem(j.get(), "token") : nullptr;
    if (!cJSON_IsArray(arr)) {
        err = "not a Cashu token";
        return false;
    }
    t.unit = json_str(j.get(), "unit", "sat");
    t.memo = json_str(j.get(), "memo");
    cJSON* e;
    cJSON_ArrayForEach(e, arr) {
        std::string m = json_str(e, "mint");
        if (t.mint.empty()) t.mint = m;
        else if (m != t.mint) {
            err = "token mixes several mints";
            return false;
        }
        cJSON* p;
        cJSON_ArrayForEach(p, cJSON_GetObjectItem(e, "proofs")) {
            Proof pr;
            pr.amount = uint64_t(json_num(p, "amount"));
            pr.id = json_str(p, "id");
            pr.secret = json_str(p, "secret");
            pr.C = json_str(p, "C");
            t.proofs.push_back(pr);
        }
    }
    return true;
}

static bool from_v4(const Bytes& b, Token& t, std::string& err) {
    CborReader r{b.data(), b.size()};
    Cbor root;
    if (!r.read(root, 0) || root.t != Cbor::MAP) {
        err = "not a Cashu token";
        return false;
    }
    const Cbor *m = root.get("m"), *u = root.get("u"), *d = root.get("d"), *tt = root.get("t");
    if (!m || m->t != Cbor::TEXT || !tt || tt->t != Cbor::ARRAY) {
        err = "not a Cashu token";
        return false;
    }
    t.mint = m->s;
    if (u && u->t == Cbor::TEXT) t.unit = u->s;
    if (d && d->t == Cbor::TEXT) t.memo = d->s;
    for (auto& g : tt->a) {
        const Cbor *i = g.get("i"), *ps = g.get("p");
        if (!i || i->t != Cbor::BYTES || !ps || ps->t != Cbor::ARRAY) {
            err = "not a Cashu token";
            return false;
        }
        std::string id = to_hex(reinterpret_cast<const uint8_t*>(i->s.data()), i->s.size());
        for (auto& p : ps->a) {
            const Cbor *a = p.get("a"), *s = p.get("s"), *c = p.get("c");
            if (!a || a->t != Cbor::UINT || !s || s->t != Cbor::TEXT || !c || c->t != Cbor::BYTES) {
                err = "not a Cashu token";
                return false;
            }
            if (p.get("w")) {
                err = "locked ecash is not supported yet";
                return false;
            }
            t.proofs.push_back({a->u, id, s->s, to_hex(reinterpret_cast<const uint8_t*>(c->s.data()), c->s.size())});
        }
    }
    return true;
}

bool decode_token(const std::string& in, Token& t, std::string& err) {
    t = Token();
    std::string s = in;
    while (!s.empty() && (s.back() == '\n' || s.back() == ' ' || s.back() == '\r')) s.pop_back();
    if (s.rfind("cashu:", 0) == 0) s = s.substr(6);
    if (s.size() < 7 || s.rfind("cashu", 0) != 0) {
        err = "not a Cashu token";
        return false;
    }
    Bytes raw;
    if (!b64url_decode(s.substr(6), raw)) {
        err = "token is damaged";
        return false;
    }
    bool ok = s[5] == 'A'   ? from_v3(std::string(raw.begin(), raw.end()), t, err)
              : s[5] == 'B' ? from_v4(raw, t, err)
                            : (err = "unknown token version", false);
    if (!ok) return false;
    if (t.proofs.empty() || t.mint.empty()) {
        err = "token is empty";
        return false;
    }
    for (auto& p : t.proofs) {
        Bytes c;
        if (p.amount == 0 || p.secret.empty() || !from_hex(p.C, c) || c.size() != 33 || p.id.empty()) {
            err = "token is damaged";
            return false;
        }
    }
    if (t.unit != "sat") {
        err = "only sat tokens are accepted";
        return false;
    }
    return normalize_mint_url(t.mint, t.mint, err);
}

bool encode_token_v4(const Token& t, std::string& out) {
    std::vector<std::string> ids;
    for (auto& p : t.proofs)
        if (std::find(ids.begin(), ids.end(), p.id) == ids.end()) ids.push_back(p.id);
    CborWriter w;
    w.head(5, t.memo.empty() ? 3 : 4);
    w.text("t");
    w.head(4, ids.size());
    for (auto& id : ids) {
        Bytes idb;
        if (!from_hex(id, idb)) return false;
        size_t cnt = size_t(std::count_if(t.proofs.begin(), t.proofs.end(), [&](const Proof& p) { return p.id == id; }));
        w.head(5, 2);
        w.text("i");
        w.bytes(idb);
        w.text("p");
        w.head(4, cnt);
        for (auto& p : t.proofs) {
            if (p.id != id) continue;
            Bytes c;
            if (!from_hex(p.C, c)) return false;
            w.head(5, 3);
            w.text("a");
            w.head(0, p.amount);
            w.text("s");
            w.text(p.secret);
            w.text("c");
            w.bytes(c);
        }
    }
    if (!t.memo.empty()) {
        w.text("d");
        w.text(t.memo);
    }
    w.text("m");
    w.text(t.mint);
    w.text("u");
    w.text(t.unit);
    out = "cashuB" + b64url_encode(w.o);
    return true;
}

bool normalize_mint_url(const std::string& in, std::string& out, std::string& err) {
    std::string s = in;
    while (!s.empty() && (s.back() == '/' || s.back() == ' ')) s.pop_back();
    while (!s.empty() && s.front() == ' ') s.erase(s.begin());
    if (s.rfind("https://", 0) != 0 && s.rfind("http://", 0) != 0) s = "https://" + s;
    if (s.rfind("http://", 0) == 0) {
        std::string h = s.substr(7);
        h = h.substr(0, h.find_first_of(":/"));
        if (!host_is_local(h)) {
            err = "mint must use https://";
            return false;
        }
    }
    if (s.size() < 9) {
        err = "bad mint URL";
        return false;
    }
    out = s;
    return true;
}

// ---------------------------------------------------------------- swap

static std::string mint_error(const HttpResponse& r) {
    Json j = json_parse(r.body);
    std::string d = j ? json_str(j.get(), "detail") : "";
    int code = j ? int(json_num(j.get(), "code")) : 0;
    if (code == 11001 || d.find("spent") != std::string::npos) return "This ecash was already spent";
    if (!d.empty()) return "Mint: " + d.substr(0, 80);
    return "Mint error " + std::to_string(r.status);
}

bool receive(const Token& t, std::vector<Proof>& fresh, uint64_t& fee, std::string& err) {
    fresh.clear();
    fee = 0;
    HttpResponse r;
    if (!http_request(t.mint + "/v1/keysets", "", r, err)) return false;
    if (r.status != 200) {
        err = mint_error(r);
        return false;
    }
    Json ks = json_parse(r.body);
    cJSON* arr = ks ? cJSON_GetObjectItem(ks.get(), "keysets") : nullptr;
    if (!cJSON_IsArray(arr)) {
        err = "mint sent no keysets";
        return false;
    }
    std::map<std::string, uint64_t> ppk;
    std::string active;
    uint64_t active_fee = UINT64_MAX;
    cJSON* k;
    cJSON_ArrayForEach(k, arr) {
        std::string id = json_str(k, "id");
        uint64_t f = uint64_t(json_num(k, "input_fee_ppk", 0));
        ppk[id] = f;
        if (json_str(k, "unit") == t.unit && cJSON_IsTrue(cJSON_GetObjectItem(k, "active")) && f < active_fee) {
            active = id;
            active_fee = f;
        }
    }
    if (active.empty()) {
        err = "mint has no active sat keyset";
        return false;
    }
    uint64_t sum_ppk = 0;
    for (auto& p : t.proofs) {
        auto it = ppk.find(p.id);
        if (it == ppk.end()) {
            err = "this mint does not recognise the ecash";
            return false;
        }
        sum_ppk += it->second;
    }
    fee = (sum_ppk + 999) / 1000;
    uint64_t total = t.total();
    if (fee >= total) {
        err = "ecash is too small to cover the mint fee";
        return false;
    }

    if (!http_request(t.mint + "/v1/keys/" + active, "", r, err)) return false;
    if (r.status != 200) {
        err = mint_error(r);
        return false;
    }
    Json kj = json_parse(r.body);
    cJSON* kss = kj ? cJSON_GetObjectItem(kj.get(), "keysets") : nullptr;
    cJSON* keys = cJSON_GetObjectItem(cJSON_GetArrayItem(kss, 0), "keys");
    if (!cJSON_IsObject(keys)) {
        err = "mint sent no keys";
        return false;
    }

    struct Out {
        uint64_t amount;
        std::string secret;
        Key32 r;
        Bytes K;
    };
    std::vector<Out> outs;
    Json req(cJSON_CreateObject());
    cJSON* ins = cJSON_AddArrayToObject(req.get(), "inputs");
    for (auto& p : t.proofs) {
        cJSON* o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "amount", double(p.amount));
        cJSON_AddStringToObject(o, "id", p.id.c_str());
        cJSON_AddStringToObject(o, "secret", p.secret.c_str());
        cJSON_AddStringToObject(o, "C", p.C.c_str());
        cJSON_AddItemToArray(ins, o);
    }
    cJSON* outa = cJSON_AddArrayToObject(req.get(), "outputs");
    for (uint64_t a : split_amount(total - fee)) {
        Out o;
        o.amount = a;
        std::string key = std::to_string(a);
        std::string kh = json_str(keys, key.c_str());
        if (!from_hex(kh, o.K) || o.K.size() != 33) {
            err = "mint has no key for " + key + " sats";
            return false;
        }
        Bytes sb = random_bytes(32);
        o.secret = to_hex(sb);
        Secret32 rs = generate_seckey();
        o.r = rs.k;
        Bytes B_;
        if (!blind(reinterpret_cast<const uint8_t*>(o.secret.data()), o.secret.size(), o.r, B_)) {
            err = "blinding failed";
            return false;
        }
        cJSON* j = cJSON_CreateObject();
        cJSON_AddNumberToObject(j, "amount", double(a));
        cJSON_AddStringToObject(j, "id", active.c_str());
        cJSON_AddStringToObject(j, "B_", to_hex(B_).c_str());
        cJSON_AddItemToArray(outa, j);
        outs.push_back(std::move(o));
    }
    if (!http_request(t.mint + "/v1/swap", json_print(req.get()), r, err, 30000)) {
        err = "swap did not finish: " + err + ". Keep the customer's token and retry.";
        return false;
    }
    if (r.status != 200) {
        err = mint_error(r);
        return false;
    }
    Json sj = json_parse(r.body);
    cJSON* sigs = sj ? cJSON_GetObjectItem(sj.get(), "signatures") : nullptr;
    if (!cJSON_IsArray(sigs) || cJSON_GetArraySize(sigs) != int(outs.size())) {
        err = "mint sent a bad swap reply";
        return false;
    }
    for (size_t i = 0; i < outs.size(); i++) {
        cJSON* s = cJSON_GetArrayItem(sigs, int(i));
        Bytes C_, C;
        if (!from_hex(json_str(s, "C_"), C_) || !unblind(C_, outs[i].r, outs[i].K, C)) {
            err = "mint sent a bad signature";
            fresh.clear();
            return false;
        }
        fresh.push_back({outs[i].amount, active, outs[i].secret, to_hex(C)});
        secure_zero(outs[i].r.data(), 32);
    }
    return true;
}

}  // namespace cashu
}  // namespace t5
