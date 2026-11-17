#include "t5/cashu.h"

#include <secp256k1.h>

#include <algorithm>
#include <cstring>
#include <memory>

#include "t5/crypto.h"
#include "t5/json.h"
#include "t5/keys.h"
#include "t5/net.h"

namespace t5 {
secp256k1_context* secp_context();

namespace cashu {

uint64_t Token::total() const {
    uint64_t t = 0;
    for (auto& p : proofs) t += p.amount;
    return t;
}

// ---------------------------------------------------------------- base64url

static std::string to_std_b64(std::string s) {
    for (auto& c : s) {
        if (c == '-') c = '+';
        if (c == '_') c = '/';
    }
    while (!s.empty() && s.back() == '=') s.pop_back();
    while (s.size() % 4) s.push_back('=');
    return s;
}

static std::string to_url_b64(const Bytes& b) {
    std::string s = base64_encode(b);
    for (auto& c : s) {
        if (c == '+') c = '-';
        if (c == '/') c = '_';
    }
    while (!s.empty() && s.back() == '=') s.pop_back();
    return s;
}

// ---------------------------------------------------------------- minimal CBOR

struct Cbor {
    enum T { UINT, BYTES, TEXT, ARRAY, MAP, OTHER } t = OTHER;
    uint64_t u = 0;
    std::string s;  // bytes or text
    std::vector<Cbor> a;
    std::vector<std::pair<Cbor, Cbor>> m;
    const Cbor* get(const char* key) const {
        for (auto& kv : m)
            if (kv.first.t == TEXT && kv.first.s == key) return &kv.second;
        return nullptr;
    }
};

static bool cbor_read(const uint8_t*& p, const uint8_t* end, Cbor& out, int depth) {
    if (p >= end || depth > 16) return false;
    uint8_t ib = *p++;
    uint8_t major = ib >> 5, info = ib & 0x1f;
    uint64_t v = 0;
    if (info < 24) {
        v = info;
    } else if (info <= 27) {
        int n = 1 << (info - 24);
        if (end - p < n) return false;
        for (int i = 0; i < n; i++) v = v << 8 | *p++;
    } else if (info == 31 && (major == 4 || major == 5)) {
        v = UINT64_MAX;  // indefinite length
    } else {
        return false;
    }
    switch (major) {
        case 0:
            out.t = Cbor::UINT;
            out.u = v;
            return true;
        case 2:
        case 3:
            if (uint64_t(end - p) < v) return false;
            out.t = major == 2 ? Cbor::BYTES : Cbor::TEXT;
            out.s.assign(reinterpret_cast<const char*>(p), size_t(v));
            p += v;
            return true;
        case 4:
            out.t = Cbor::ARRAY;
            for (uint64_t i = 0; i < v; i++) {
                if (v == UINT64_MAX && p < end && *p == 0xff) {
                    p++;
                    break;
                }
                if (out.a.size() > 10000) return false;
                out.a.emplace_back();
                if (!cbor_read(p, end, out.a.back(), depth + 1)) return false;
            }
            return true;
        case 5:
            out.t = Cbor::MAP;
            for (uint64_t i = 0; i < v; i++) {
                if (v == UINT64_MAX && p < end && *p == 0xff) {
                    p++;
                    break;
                }
                if (out.m.size() > 1000) return false;
                out.m.emplace_back();
                if (!cbor_read(p, end, out.m.back().first, depth + 1)) return false;
                if (!cbor_read(p, end, out.m.back().second, depth + 1)) return false;
            }
            return true;
        case 6:  // tag: read and ignore the tag, keep the value
            return cbor_read(p, end, out, depth + 1);
        case 7:
            out.t = Cbor::OTHER;
            return true;
        default:
            return false;
    }
}

static void cbor_head(Bytes& o, uint8_t major, uint64_t v) {
    if (v < 24) {
        o.push_back(uint8_t(major << 5 | v));
    } else if (v < 0x100) {
        o.push_back(uint8_t(major << 5 | 24));
        o.push_back(uint8_t(v));
    } else if (v < 0x10000) {
        o.push_back(uint8_t(major << 5 | 25));
        for (int i = 1; i >= 0; i--) o.push_back(uint8_t(v >> (8 * i)));
    } else if (v < 0x100000000ull) {
        o.push_back(uint8_t(major << 5 | 26));
        for (int i = 3; i >= 0; i--) o.push_back(uint8_t(v >> (8 * i)));
    } else {
        o.push_back(uint8_t(major << 5 | 27));
        for (int i = 7; i >= 0; i--) o.push_back(uint8_t(v >> (8 * i)));
    }
}
static void cbor_text(Bytes& o, const std::string& s) {
    cbor_head(o, 3, s.size());
    o.insert(o.end(), s.begin(), s.end());
}
static void cbor_bytes(Bytes& o, const Bytes& b) {
    cbor_head(o, 2, b.size());
    o.insert(o.end(), b.begin(), b.end());
}

// ---------------------------------------------------------------- tokens

bool looks_like_token(const std::string& s) {
    std::string t = s;
    if (t.rfind("cashu:", 0) == 0) t = t.substr(6);
    return t.rfind("cashuA", 0) == 0 || t.rfind("cashuB", 0) == 0;
}

std::string normalize_mint_url(const std::string& url) {
    std::string u = url;
    while (!u.empty() && (u.back() == '/' || u.back() == ' ')) u.pop_back();
    size_t se = u.find("://");
    size_t he = se == std::string::npos ? std::string::npos : u.find('/', se + 3);
    for (size_t i = 0; i < u.size() && i < he; i++) u[i] = char(tolower(u[i]));
    return u;
}

static bool valid_proof(const Proof& p) {
    return p.amount > 0 && (p.amount & (p.amount - 1)) == 0 && !p.id.empty() && !p.secret.empty() &&
           p.C.size() == 66 && p.secret.size() < 2048;
}

bool decode_token(const std::string& in, Token& out, std::string& err) {
    std::string s = in;
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    if (s.rfind("cashu:", 0) == 0) s = s.substr(6);
    out = Token{};
    Bytes raw;
    if (s.rfind("cashuA", 0) == 0) {
        if (!base64_decode(to_std_b64(s.substr(6)), raw)) {
            err = "token is damaged";
            return false;
        }
        Json j = json_parse(std::string(raw.begin(), raw.end()));
        const cJSON* toks = j ? cJSON_GetObjectItemCaseSensitive(j.get(), "token") : nullptr;
        if (!cJSON_IsArray(toks) || cJSON_GetArraySize(toks) < 1) {
            err = "token is damaged";
            return false;
        }
        if (cJSON_GetArraySize(toks) > 1) {
            err = "token mixes several mints; send one mint at a time";
            return false;
        }
        const cJSON* t0 = cJSON_GetArrayItem(toks, 0);
        out.mint = normalize_mint_url(json_str(t0, "mint"));
        out.unit = json_str(j.get(), "unit", "sat");
        out.memo = json_str(j.get(), "memo");
        const cJSON* pr;
        cJSON_ArrayForEach(pr, cJSON_GetObjectItemCaseSensitive(t0, "proofs")) {
            Proof p;
            p.amount = uint64_t(json_num(pr, "amount"));
            p.id = json_str(pr, "id");
            p.secret = json_str(pr, "secret");
            p.C = json_str(pr, "C");
            out.proofs.push_back(p);
        }
    } else if (s.rfind("cashuB", 0) == 0) {
        if (!base64_decode(to_std_b64(s.substr(6)), raw)) {
            err = "token is damaged";
            return false;
        }
        Cbor root;
        const uint8_t* p = raw.data();
        if (!cbor_read(p, raw.data() + raw.size(), root, 0) || root.t != Cbor::MAP) {
            err = "token is damaged";
            return false;
        }
        const Cbor* m = root.get("m");
        const Cbor* u = root.get("u");
        const Cbor* d = root.get("d");
        const Cbor* t = root.get("t");
        if (!m || m->t != Cbor::TEXT || !t || t->t != Cbor::ARRAY) {
            err = "token is damaged";
            return false;
        }
        out.mint = normalize_mint_url(m->s);
        if (u && u->t == Cbor::TEXT) out.unit = u->s;
        if (d && d->t == Cbor::TEXT) out.memo = d->s;
        for (auto& ks : t->a) {
            const Cbor* i = ks.get("i");
            const Cbor* ps = ks.get("p");
            if (!i || i->t != Cbor::BYTES || !ps || ps->t != Cbor::ARRAY) {
                err = "token is damaged";
                return false;
            }
            std::string id = to_hex(reinterpret_cast<const uint8_t*>(i->s.data()), i->s.size());
            for (auto& pp : ps->a) {
                const Cbor* a = pp.get("a");
                const Cbor* sec = pp.get("s");
                const Cbor* c = pp.get("c");
                if (!a || a->t != Cbor::UINT || !sec || sec->t != Cbor::TEXT || !c || c->t != Cbor::BYTES) {
                    err = "token is damaged";
                    return false;
                }
                Proof pf;
                pf.amount = a->u;
                pf.id = id;
                pf.secret = sec->s;
                pf.C = to_hex(reinterpret_cast<const uint8_t*>(c->s.data()), c->s.size());
                out.proofs.push_back(pf);
            }
        }
    } else {
        err = "not a Cashu token";
        return false;
    }
    if (out.mint.empty() || out.proofs.empty()) {
        err = "token is empty";
        return false;
    }
    for (auto& p : out.proofs)
        if (!valid_proof(p)) {
            err = "token has a bad proof";
            return false;
        }
    return true;
}

std::string encode_token(const Token& t) {
    // Group proofs by keyset, keeping first-seen order.
    std::vector<Proof> proofs = t.proofs;
    for (auto& p : proofs)
        if (p.id.size() == 66 && p.id.compare(0, 2, "01") == 0) p.id = p.id.substr(0, 16);
    std::vector<std::string> ids;
    for (auto& p : proofs)
        if (std::find(ids.begin(), ids.end(), p.id) == ids.end()) ids.push_back(p.id);
    Bytes o;
    cbor_head(o, 5, t.memo.empty() ? 3 : 4);
    cbor_text(o, "t");
    cbor_head(o, 4, ids.size());
    for (auto& id : ids) {
        size_t n = 0;
        for (auto& p : proofs) n += p.id == id;
        cbor_head(o, 5, 2);
        cbor_text(o, "i");
        Bytes idb;
        from_hex(id, idb);
        cbor_bytes(o, idb);
        cbor_text(o, "p");
        cbor_head(o, 4, n);
        for (auto& p : proofs) {
            if (p.id != id) continue;
            cbor_head(o, 5, 3);
            cbor_text(o, "a");
            cbor_head(o, 0, p.amount);
            cbor_text(o, "s");
            cbor_text(o, p.secret);
            cbor_text(o, "c");
            Bytes cb;
            from_hex(p.C, cb);
            cbor_bytes(o, cb);
        }
    }
    if (!t.memo.empty()) {
        cbor_text(o, "d");
        cbor_text(o, t.memo);
    }
    cbor_text(o, "m");
    cbor_text(o, t.mint);
    cbor_text(o, "u");
    cbor_text(o, t.unit);
    return "cashuB" + to_url_b64(o);
}

// ---------------------------------------------------------------- BDHKE

static const char kDomain[] = "Secp256k1_HashToCurve_Cashu_";

bool hash_to_curve(const uint8_t* msg, size_t n, Bytes& Y) {
    Bytes m(kDomain, kDomain + sizeof kDomain - 1);
    m.insert(m.end(), msg, msg + n);
    Key32 h = sha256(m);
    for (uint32_t counter = 0; counter < 65536; counter++) {
        uint8_t buf[36];
        memcpy(buf, h.data(), 32);
        buf[32] = uint8_t(counter);
        buf[33] = uint8_t(counter >> 8);
        buf[34] = uint8_t(counter >> 16);
        buf[35] = uint8_t(counter >> 24);
        Key32 x = sha256(buf, 36);
        uint8_t cand[33];
        cand[0] = 0x02;
        memcpy(cand + 1, x.data(), 32);
        secp256k1_pubkey pk;
        if (secp256k1_ec_pubkey_parse(secp_context(), &pk, cand, 33)) {
            Y.assign(cand, cand + 33);
            return true;
        }
    }
    return false;
}

static bool parse_point(const Bytes& b, secp256k1_pubkey& out) {
    return b.size() == 33 && secp256k1_ec_pubkey_parse(secp_context(), &out, b.data(), 33) == 1;
}
static Bytes ser_point(const secp256k1_pubkey& p) {
    Bytes o(33);
    size_t n = 33;
    secp256k1_ec_pubkey_serialize(secp_context(), o.data(), &n, &p, SECP256K1_EC_COMPRESSED);
    return o;
}

bool blind(const std::string& secret, const Key32& r, Bytes& B_) {
    Bytes Yb;
    if (!hash_to_curve(reinterpret_cast<const uint8_t*>(secret.data()), secret.size(), Yb)) return false;
    secp256k1_pubkey Y, rG;
    if (!parse_point(Yb, Y) || !secp256k1_ec_pubkey_create(secp_context(), &rG, r.data())) return false;
    const secp256k1_pubkey* ins[2] = {&Y, &rG};
    secp256k1_pubkey sum;
    if (!secp256k1_ec_pubkey_combine(secp_context(), &sum, ins, 2)) return false;
    B_ = ser_point(sum);
    return true;
}

bool unblind(const Bytes& C_b, const Key32& r, const Bytes& Kb, Bytes& C) {
    secp256k1_pubkey C_, rK;
    if (!parse_point(C_b, C_) || !parse_point(Kb, rK)) return false;
    if (!secp256k1_ec_pubkey_tweak_mul(secp_context(), &rK, r.data())) return false;
    if (!secp256k1_ec_pubkey_negate(secp_context(), &rK)) return false;
    const secp256k1_pubkey* ins[2] = {&C_, &rK};
    secp256k1_pubkey out;
    if (!secp256k1_ec_pubkey_combine(secp_context(), &out, ins, 2)) return false;
    C = ser_point(out);
    return true;
}

std::vector<uint64_t> split_amount(uint64_t amount) {
    std::vector<uint64_t> o;
    for (int i = 63; i >= 0; i--)
        if (amount >> i & 1) o.push_back(uint64_t(1) << i);
    return o;
}

// ---------------------------------------------------------------- mint client

MintClient::MintClient(std::string url) : url_(normalize_mint_url(url)) {}

static std::string mint_error(const HttpResponse& r) {
    Json j = json_parse(r.body);
    std::string d = j ? json_str(j.get(), "detail") : "";
    if (d.empty() && j) d = json_str(j.get(), "error");
    if (d.empty()) d = "mint error " + std::to_string(r.status);
    return d;
}

bool MintClient::load_keysets(std::string& err) {
    if (!keysets_.empty()) return true;
    HttpResponse r;
    if (!http_get(url_ + "/v1/keysets", 15000, r, err)) return false;
    if (r.status != 200) {
        err = mint_error(r);
        return false;
    }
    Json j = json_parse(r.body);
    const cJSON* ks = j ? cJSON_GetObjectItemCaseSensitive(j.get(), "keysets") : nullptr;
    const cJSON* k;
    cJSON_ArrayForEach(k, ks) {
        Keyset s;
        s.id = json_str(k, "id");
        s.unit = json_str(k, "unit");
        const cJSON* a = cJSON_GetObjectItemCaseSensitive(k, "active");
        s.active = cJSON_IsTrue(a);
        s.input_fee_ppk = uint64_t(json_num(k, "input_fee_ppk"));
        if (!s.id.empty()) keysets_.push_back(s);
    }
    if (keysets_.empty()) {
        err = "mint has no keysets";
        return false;
    }
    return true;
}

bool MintClient::keysets(std::vector<Keyset>& out, std::string& err) {
    if (!load_keysets(err)) return false;
    out = keysets_;
    return true;
}

bool MintClient::keys(const std::string& id, std::map<uint64_t, Bytes>& out, std::string& err) {
    auto it = keys_.find(id);
    if (it != keys_.end()) {
        out = it->second;
        return true;
    }
    HttpResponse r;
    if (!http_get(url_ + "/v1/keys/" + id, 15000, r, err)) return false;
    if (r.status != 200) {
        err = mint_error(r);
        return false;
    }
    Json j = json_parse(r.body);
    const cJSON* ks = j ? cJSON_GetObjectItemCaseSensitive(j.get(), "keysets") : nullptr;
    const cJSON* k;
    cJSON_ArrayForEach(k, ks) {
        if (json_str(k, "id") != id) continue;
        const cJSON* e;
        cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(k, "keys")) {
            Bytes pk;
            if (!cJSON_IsString(e) || !from_hex(e->valuestring, pk) || pk.size() != 33) continue;
            out[std::strtoull(e->string, nullptr, 10)] = pk;
        }
    }
    if (out.empty()) {
        err = "mint did not send its keys";
        return false;
    }
    keys_[id] = out;
    return true;
}

bool MintClient::resolve_ids(std::vector<Proof>& proofs, std::string& err) {
    if (!load_keysets(err)) return false;
    for (auto& p : proofs) {
        std::string id = p.id;
        for (char& ch : id) ch = char(tolower(ch));
        const Keyset* match = nullptr;
        int n = 0;
        for (auto& k : keysets_)
            if (k.id == id || (id.size() >= 16 && k.id.compare(0, id.size(), id) == 0)) {
                match = &k;
                n++;
            }
        if (n != 1) {
            err = "token is from a keyset this mint does not know";
            return false;
        }
        p.id = match->id;
    }
    return true;
}

bool MintClient::fee_for(const std::vector<Proof>& in, uint64_t& fee, std::string& err) {
    std::vector<Proof> inputs = in;
    if (!resolve_ids(inputs, err)) return false;
    uint64_t ppk = 0;
    for (auto& p : inputs) {
        bool found = false;
        for (auto& k : keysets_)
            if (k.id == p.id) {
                ppk += k.input_fee_ppk;
                found = true;
            }
        if (!found) {
            err = "token is from a keyset this mint does not know";
            return false;
        }
    }
    fee = (ppk + 999) / 1000;
    return true;
}

static cJSON* proof_json(const Proof& p) {
    cJSON* o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "amount", double(p.amount));
    cJSON_AddStringToObject(o, "id", p.id.c_str());
    cJSON_AddStringToObject(o, "secret", p.secret.c_str());
    cJSON_AddStringToObject(o, "C", p.C.c_str());
    return o;
}
static bool proof_from(const cJSON* j, Proof& p) {
    p.amount = uint64_t(json_num(j, "amount"));
    p.id = json_str(j, "id");
    p.secret = json_str(j, "secret");
    p.C = json_str(j, "C");
    return valid_proof(p);
}

std::string PendingSwap::to_json() const {
    Json j(cJSON_CreateObject());
    cJSON_AddStringToObject(j.get(), "mint", mint.c_str());
    cJSON_AddStringToObject(j.get(), "keyset", keyset_id.c_str());
    cJSON* in = cJSON_AddArrayToObject(j.get(), "inputs");
    for (auto& p : inputs) cJSON_AddItemToArray(in, proof_json(p));
    cJSON* os = cJSON_AddArrayToObject(j.get(), "outputs");
    for (auto& o : outputs) {
        cJSON* x = cJSON_CreateObject();
        cJSON_AddNumberToObject(x, "amount", double(o.amount));
        cJSON_AddStringToObject(x, "secret", o.secret.c_str());
        cJSON_AddStringToObject(x, "r", o.r.c_str());
        cJSON_AddStringToObject(x, "B_", o.B_.c_str());
        cJSON_AddItemToArray(os, x);
    }
    return json_print(j.get());
}

bool PendingSwap::from_json(const std::string& s, PendingSwap& ps) {
    Json j = json_parse(s);
    if (!j) return false;
    ps = PendingSwap{};
    ps.mint = json_str(j.get(), "mint");
    ps.keyset_id = json_str(j.get(), "keyset");
    const cJSON* e;
    cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(j.get(), "inputs")) {
        Proof p;
        if (proof_from(e, p)) ps.inputs.push_back(p);
    }
    cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(j.get(), "outputs")) {
        Out o;
        o.amount = uint64_t(json_num(e, "amount"));
        o.secret = json_str(e, "secret");
        o.r = json_str(e, "r");
        o.B_ = json_str(e, "B_");
        ps.outputs.push_back(o);
    }
    return !ps.mint.empty() && !ps.outputs.empty();
}

bool MintClient::prepare_swap(const std::vector<Proof>& inputs, const std::vector<uint64_t>& amounts_in,
                              PendingSwap& ps, std::string& err) {
    if (!load_keysets(err)) return false;
    const Keyset* ks = nullptr;
    for (auto& k : keysets_)
        if (k.active && k.unit == "sat" && (!ks || k.input_fee_ppk < ks->input_fee_ppk)) ks = &k;
    if (!ks) {
        err = "mint has no active sat keyset";
        return false;
    }
    std::map<uint64_t, Bytes> keys;
    if (!this->keys(ks->id, keys, err)) return false;
    std::vector<uint64_t> amounts = amounts_in;
    std::sort(amounts.begin(), amounts.end());  // NUT-03: ascending order
    ps = PendingSwap{};
    ps.mint = url_;
    ps.keyset_id = ks->id;
    ps.inputs = inputs;
    if (!resolve_ids(ps.inputs, err)) return false;
    for (uint64_t a : amounts) {
        if (!keys.count(a)) {
            err = "mint cannot sign that amount";
            return false;
        }
        PendingSwap::Out o;
        o.amount = a;
        o.secret = to_hex(random_bytes(32));
        Key32 r;
        do {
            Bytes rb = random_bytes(32);
            std::copy(rb.begin(), rb.end(), r.begin());
        } while (!seckey_valid(r));
        Bytes B_;
        if (!blind(o.secret, r, B_)) {
            err = "blinding failed";
            return false;
        }
        o.r = to_hex(r);
        o.B_ = to_hex(B_);
        secure_zero(r.data(), 32);
        ps.outputs.push_back(o);
    }
    return true;
}

static cJSON* outputs_json(const PendingSwap& ps) {
    cJSON* os = cJSON_CreateArray();
    for (auto& o : ps.outputs) {
        cJSON* j = cJSON_CreateObject();
        cJSON_AddNumberToObject(j, "amount", double(o.amount));
        cJSON_AddStringToObject(j, "id", ps.keyset_id.c_str());
        cJSON_AddStringToObject(j, "B_", o.B_.c_str());
        cJSON_AddItemToArray(os, j);
    }
    return os;
}

bool MintClient::finish(const PendingSwap& ps, const cJSON* sigs, std::vector<Proof>& out, std::string& err) {
    std::map<uint64_t, Bytes> keys;
    if (!this->keys(ps.keyset_id, keys, err)) return false;
    if (!cJSON_IsArray(sigs) || cJSON_GetArraySize(sigs) != int(ps.outputs.size())) {
        err = "mint sent a bad reply";
        return false;
    }
    out.clear();
    for (size_t i = 0; i < ps.outputs.size(); i++) {
        const cJSON* s = cJSON_GetArrayItem(sigs, int(i));
        const auto& o = ps.outputs[i];
        Bytes C_, C;
        Key32 r;
        if (uint64_t(json_num(s, "amount")) != o.amount || !from_hex(json_str(s, "C_"), C_) ||
            !from_hex32(o.r, r) || !keys.count(o.amount) || !unblind(C_, r, keys[o.amount], C)) {
            err = "mint sent a bad signature";
            return false;
        }
        secure_zero(r.data(), 32);
        Proof p;
        p.amount = o.amount;
        p.id = json_str(s, "id", ps.keyset_id);
        p.secret = o.secret;
        p.C = to_hex(C);
        out.push_back(p);
    }
    return true;
}

bool MintClient::send_swap(const PendingSwap& ps, std::vector<Proof>& out, std::string& err) {
    Json body(cJSON_CreateObject());
    cJSON* ins = cJSON_AddArrayToObject(body.get(), "inputs");
    for (auto& p : ps.inputs) cJSON_AddItemToArray(ins, proof_json(p));
    cJSON_AddItemToObject(body.get(), "outputs", outputs_json(ps));
    HttpResponse r;
    if (!http_post_json(url_ + "/v1/swap", json_print(body.get()), 30000, r, err)) return false;
    if (r.status != 200) {
        err = mint_error(r);
        return false;
    }
    Json j = json_parse(r.body);
    return finish(ps, j ? cJSON_GetObjectItemCaseSensitive(j.get(), "signatures") : nullptr, out, err);
}

bool MintClient::restore(const PendingSwap& ps, std::vector<Proof>& out, std::string& err) {
    Json body(cJSON_CreateObject());
    cJSON_AddItemToObject(body.get(), "outputs", outputs_json(ps));
    HttpResponse r;
    if (!http_post_json(url_ + "/v1/restore", json_print(body.get()), 30000, r, err)) return false;
    if (r.status != 200) {
        err = mint_error(r);
        return false;
    }
    Json j = json_parse(r.body);
    const cJSON* sigs = j ? cJSON_GetObjectItemCaseSensitive(j.get(), "signatures") : nullptr;
    const cJSON* outs = j ? cJSON_GetObjectItemCaseSensitive(j.get(), "outputs") : nullptr;
    out.clear();
    if (!cJSON_IsArray(sigs) || cJSON_GetArraySize(sigs) == 0) return true;  // mint never signed them
    // The mint returns only the outputs it knows; match them back by B_.
    PendingSwap sub = ps;
    sub.outputs.clear();
    const cJSON* o;
    cJSON_ArrayForEach(o, outs) {
        std::string b = json_str(o, "B_");
        for (auto& x : ps.outputs)
            if (x.B_ == b) sub.outputs.push_back(x);
    }
    return finish(sub, sigs, out, err);
}

bool MintClient::spent(const std::vector<Proof>& proofs, std::vector<bool>& out, std::string& err) {
    Json body(cJSON_CreateObject());
    cJSON* ys = cJSON_AddArrayToObject(body.get(), "Ys");
    for (auto& p : proofs) {
        Bytes Y;
        hash_to_curve(reinterpret_cast<const uint8_t*>(p.secret.data()), p.secret.size(), Y);
        cJSON_AddItemToArray(ys, cJSON_CreateString(to_hex(Y).c_str()));
    }
    HttpResponse r;
    if (!http_post_json(url_ + "/v1/checkstate", json_print(body.get()), 20000, r, err)) return false;
    if (r.status != 200) {
        err = mint_error(r);
        return false;
    }
    Json j = json_parse(r.body);
    const cJSON* st = j ? cJSON_GetObjectItemCaseSensitive(j.get(), "states") : nullptr;
    if (!cJSON_IsArray(st) || cJSON_GetArraySize(st) != int(proofs.size())) {
        err = "mint sent a bad reply";
        return false;
    }
    out.clear();
    const cJSON* e;
    cJSON_ArrayForEach(e, st) out.push_back(json_str(e, "state") == "SPENT");
    return true;
}

bool MintClient::swap(const std::vector<Proof>& inputs, const std::vector<uint64_t>& amounts,
                      std::vector<Proof>& out, std::string& err) {
    PendingSwap ps;
    return prepare_swap(inputs, amounts, ps, err) && send_swap(ps, out, err);
}

}  // namespace cashu
}  // namespace t5
