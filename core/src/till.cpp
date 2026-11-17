#include "t5/till.h"

#include "t5/crypto.h"
#include "t5/json.h"
#include "t5/platform.h"

namespace t5 {

static const char* K_SECURE = "till.secure";
static const char* K_SALES = "till.sales";
static const size_t MAX_SALES = 300;

Till::Till(Storage& st, Signer& signer) : st_(st), signer_(signer) {}

bool Till::loaded() const {
    std::lock_guard<std::mutex> l(mu_);
    return loaded_;
}

static bool read_blob(Storage& st, Signer& s, const char* key, std::string& out) {
    std::string ct;
    if (!st.get_str(key, ct)) {
        out.clear();
        return true;  // nothing saved yet
    }
    return s.nip44_decrypt_local(s.user_pubkey(), ct, out);
}

static bool write_blob(Storage& st, Signer& s, const char* key, const std::string& pt) {
    std::string ct;
    return s.nip44_encrypt_local(s.user_pubkey(), pt, ct) && st.put_str(key, ct);
}

bool Till::load() {
    std::string sec, sal;
    if (!signer_.unlocked() || !read_blob(st_, signer_, K_SECURE, sec) || !read_blob(st_, signer_, K_SALES, sal))
        return false;
    std::lock_guard<std::mutex> l(mu_);
    sales_.clear();
    mints_.clear();
    ecash_.clear();
    nwc_.clear();
    if (Json j = json_parse(sec)) {
        nwc_ = json_str(j.get(), "nwc");
        cJSON* m;
        cJSON_ArrayForEach(m, cJSON_GetObjectItem(j.get(), "mints")) if (cJSON_IsString(m)) mints_.insert(m->valuestring);
        cJSON* e;
        cJSON_ArrayForEach(e, cJSON_GetObjectItem(j.get(), "ecash")) {
            std::string mint = json_str(e, "mint");
            cJSON* p;
            cJSON_ArrayForEach(p, cJSON_GetObjectItem(e, "proofs")) {
                ecash_[mint].push_back({uint64_t(json_num(p, "amount")), json_str(p, "id"), json_str(p, "secret"),
                                        json_str(p, "C")});
            }
        }
    }
    if (Json j = json_parse(sal)) {
        cJSON* s;
        cJSON_ArrayForEach(s, j.get()) {
            Sale x;
            x.id = json_str(s, "id");
            x.at = int64_t(json_num(s, "at"));
            x.sats = uint64_t(json_num(s, "sats"));
            x.asked = uint64_t(json_num(s, "asked"));
            x.method = json_str(s, "m");
            x.ref = json_str(s, "ref");
            sales_.push_back(x);
        }
    }
    loaded_ = true;
    return true;
}

void Till::unload() {
    std::lock_guard<std::mutex> l(mu_);
    loaded_ = false;
    if (!nwc_.empty()) secure_zero(&nwc_[0], nwc_.size());
    nwc_.clear();
    for (auto& m : ecash_)
        for (auto& p : m.second) secure_zero(&p.secret[0], p.secret.size());
    ecash_.clear();
    sales_.clear();
    mints_.clear();
}

bool Till::save_secure() {
    Json j(cJSON_CreateObject());
    cJSON_AddStringToObject(j.get(), "nwc", nwc_.c_str());
    cJSON* m = cJSON_AddArrayToObject(j.get(), "mints");
    for (auto& u : mints_) cJSON_AddItemToArray(m, cJSON_CreateString(u.c_str()));
    cJSON* e = cJSON_AddArrayToObject(j.get(), "ecash");
    for (auto& kv : ecash_) {
        if (kv.second.empty()) continue;
        cJSON* g = cJSON_CreateObject();
        cJSON_AddStringToObject(g, "mint", kv.first.c_str());
        cJSON* ps = cJSON_AddArrayToObject(g, "proofs");
        for (auto& p : kv.second) {
            cJSON* o = cJSON_CreateObject();
            cJSON_AddNumberToObject(o, "amount", double(p.amount));
            cJSON_AddStringToObject(o, "id", p.id.c_str());
            cJSON_AddStringToObject(o, "secret", p.secret.c_str());
            cJSON_AddStringToObject(o, "C", p.C.c_str());
            cJSON_AddItemToArray(ps, o);
        }
        cJSON_AddItemToArray(e, g);
    }
    std::string pt = json_print(j.get());
    bool ok = write_blob(st_, signer_, K_SECURE, pt);
    secure_zero(&pt[0], pt.size());
    return ok;
}

void Till::save_sales() {
    Json a(cJSON_CreateArray());
    for (auto& s : sales_) {
        cJSON* o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", s.id.c_str());
        cJSON_AddNumberToObject(o, "at", double(s.at));
        cJSON_AddNumberToObject(o, "sats", double(s.sats));
        cJSON_AddNumberToObject(o, "asked", double(s.asked));
        cJSON_AddStringToObject(o, "m", s.method.c_str());
        cJSON_AddStringToObject(o, "ref", s.ref.c_str());
        cJSON_AddItemToArray(a.get(), o);
    }
    write_blob(st_, signer_, K_SALES, json_print(a.get()));
}

std::vector<Sale> Till::sales() const {
    std::lock_guard<std::mutex> l(mu_);
    return sales_;
}

uint64_t Till::total_since(int64_t since) const {
    std::lock_guard<std::mutex> l(mu_);
    uint64_t t = 0;
    for (auto& s : sales_)
        if (s.at >= since) t += s.sats;
    return t;
}

Sale Till::record(uint64_t sats, uint64_t asked, const std::string& method, const std::string& ref) {
    Sale s;
    s.id = to_hex(random_bytes(8));
    s.at = platform_unix_time();
    s.sats = sats;
    s.asked = asked;
    s.method = method;
    s.ref = ref;
    // Signed receipt (NIP-78 app data). Kept on the device and shown as a QR;
    // nothing is published, so sales stay private.
    Event e;
    e.kind = 30078;
    e.created_at = s.at;
    e.tags = {{"d", "tab5-till:" + s.id}, {"amount", std::to_string(sats), "sat"}, {"method", method}};
    Json c(cJSON_CreateObject());
    cJSON_AddStringToObject(c.get(), "type", "receipt");
    cJSON_AddNumberToObject(c.get(), "sats", double(sats));
    cJSON_AddStringToObject(c.get(), "method", method.c_str());
    if (method == "lightning") cJSON_AddStringToObject(c.get(), "payment_hash", ref.c_str());
    else cJSON_AddStringToObject(c.get(), "mint", ref.c_str());
    e.content = json_print(c.get());
    if (signer_.sign_local(e)) s.receipt = e.to_json();
    std::lock_guard<std::mutex> l(mu_);
    sales_.insert(sales_.begin(), s);
    if (sales_.size() > MAX_SALES) sales_.resize(MAX_SALES);
    save_sales();
    return s;
}

std::string Till::nwc_uri() const {
    std::lock_guard<std::mutex> l(mu_);
    return nwc_;
}

bool Till::set_nwc_uri(const std::string& uri) {
    std::lock_guard<std::mutex> l(mu_);
    nwc_ = uri;
    return save_secure();
}

std::set<std::string> Till::trusted_mints() const {
    std::lock_guard<std::mutex> l(mu_);
    return mints_;
}

void Till::trust_mint(const std::string& url, bool on) {
    std::lock_guard<std::mutex> l(mu_);
    if (on) mints_.insert(url);
    else mints_.erase(url);
    save_secure();
}

uint64_t Till::ecash_balance() const {
    std::lock_guard<std::mutex> l(mu_);
    uint64_t t = 0;
    for (auto& m : ecash_)
        for (auto& p : m.second) t += p.amount;
    return t;
}

std::map<std::string, uint64_t> Till::ecash_by_mint() const {
    std::lock_guard<std::mutex> l(mu_);
    std::map<std::string, uint64_t> o;
    for (auto& m : ecash_) {
        uint64_t t = 0;
        for (auto& p : m.second) t += p.amount;
        if (t) o[m.first] = t;
    }
    return o;
}

bool Till::add_ecash(const std::string& mint, const std::vector<cashu::Proof>& proofs) {
    std::lock_guard<std::mutex> l(mu_);
    auto& v = ecash_[mint];
    v.insert(v.end(), proofs.begin(), proofs.end());
    return save_secure();
}

cashu::Token Till::ecash_token(const std::string& mint) const {
    std::lock_guard<std::mutex> l(mu_);
    cashu::Token t;
    t.mint = mint;
    auto it = ecash_.find(mint);
    if (it != ecash_.end()) t.proofs = it->second;
    return t;
}

bool Till::drop_ecash(const std::string& mint) {
    std::lock_guard<std::mutex> l(mu_);
    ecash_.erase(mint);
    return save_secure();
}

}  // namespace t5
