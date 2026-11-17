#include "t5/till.h"

#include <cmath>
#include <cstdio>
#include <cstring>

#include "t5/crypto.h"
#include "t5/event.h"
#include "t5/json.h"
#include "t5/net.h"
#include "t5/platform.h"

namespace t5 {

using cashu::Proof;

static const char* kAad = "t5-till-v1";

std::string format_sats(uint64_t sats) {
    std::string d = std::to_string(sats), o;
    for (size_t i = 0; i < d.size(); i++) {
        if (i && (d.size() - i) % 3 == 0) o += ',';
        o += d[i];
    }
    return o + (sats == 1 ? " sat" : " sats");
}

std::string format_fiat(double a, const std::string& c) {
    char b[48];
    if (c == "GBP")
        snprintf(b, sizeof b, "\xC2\xA3%.2f", a);
    else if (c == "EUR")
        snprintf(b, sizeof b, "\xE2\x82\xAC%.2f", a);
    else if (c == "USD")
        snprintf(b, sizeof b, "$%.2f", a);
    else
        snprintf(b, sizeof b, "%.2f %s", a, c.c_str());
    return b;
}

Till::Till(Storage& st, Signer& signer) : st_(st), signer_(signer) {}
Till::~Till() { close(); }

bool Till::is_open() const {
    std::lock_guard<std::recursive_mutex> l(mu_);
    return open_;
}

// blob = iv(12) || tag(16) || ciphertext
bool Till::store(const std::string& key, const std::string& plain) {
    Bytes iv = random_bytes(12), ct;
    uint8_t tag[16];
    if (!aes256_gcm_encrypt(key_.data(), iv.data(), reinterpret_cast<const uint8_t*>(kAad), strlen(kAad),
                            Bytes(plain.begin(), plain.end()), ct, tag))
        return false;
    Bytes blob = iv;
    blob.insert(blob.end(), tag, tag + 16);
    blob.insert(blob.end(), ct.begin(), ct.end());
    return st_.put(key, blob);
}

bool Till::load(const std::string& key, std::string& out) {
    Bytes b, pt;
    if (!st_.get(key, b) || b.size() < 28) return false;
    if (!aes256_gcm_decrypt(key_.data(), b.data(), reinterpret_cast<const uint8_t*>(kAad), strlen(kAad),
                            Bytes(b.begin() + 28, b.end()), b.data() + 12, pt))
        return false;
    out.assign(pt.begin(), pt.end());
    secure_zero(pt.data(), pt.size());
    return true;
}

static cJSON* proof_to(const Proof& p) {
    cJSON* o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "amount", double(p.amount));
    cJSON_AddStringToObject(o, "id", p.id.c_str());
    cJSON_AddStringToObject(o, "secret", p.secret.c_str());
    cJSON_AddStringToObject(o, "C", p.C.c_str());
    return o;
}

bool Till::open(std::string& err) {
    std::lock_guard<std::recursive_mutex> l(mu_);
    if (open_) return true;
    if (!signer_.derive_app_key("till", key_)) {
        err = "unlock the device first";
        return false;
    }
    open_ = true;
    std::string s;
    cfg_ = TillSettings{};
    if (load("till.cfg", s)) {
        Json j = json_parse(s);
        cfg_.stall_name = json_str(j.get(), "name", cfg_.stall_name);
        cfg_.currency = json_str(j.get(), "currency", cfg_.currency);
        cfg_.nwc_uri = json_str(j.get(), "nwc");
        const cJSON* m;
        cJSON_ArrayForEach(m, cJSON_GetObjectItemCaseSensitive(j.get(), "mints")) if (cJSON_IsString(m))
            cfg_.trusted_mints.insert(m->valuestring);
    }
    wallet_.clear();
    if (load("till.wallet", s)) {
        Json j = json_parse(s);
        const cJSON* mint;
        cJSON_ArrayForEach(mint, j.get()) {
            const cJSON* p;
            cJSON_ArrayForEach(p, mint) {
                Proof pr;
                pr.amount = uint64_t(json_num(p, "amount"));
                pr.id = json_str(p, "id");
                pr.secret = json_str(p, "secret");
                pr.C = json_str(p, "C");
                wallet_[mint->string].push_back(pr);
            }
        }
    }
    sales_.clear();
    if (load("till.sales", s)) {
        Json j = json_parse(s);
        const cJSON* e;
        cJSON_ArrayForEach(e, j.get()) {
            Sale x;
            x.id = json_str(e, "id");
            x.at = int64_t(json_num(e, "at"));
            x.sats = uint64_t(json_num(e, "sats"));
            x.method = json_str(e, "method");
            x.fiat = json_str(e, "fiat");
            x.note = json_str(e, "note");
            x.receipt = json_str(e, "receipt");
            sales_.push_back(x);
        }
    }
    exported_.clear();
    if (load("till.exported", s)) {
        Json j = json_parse(s);
        const cJSON* e;
        cJSON_ArrayForEach(e, j.get()) {
            ExportedToken x;
            x.at = int64_t(json_num(e, "at"));
            x.mint = json_str(e, "mint");
            x.token = json_str(e, "token");
            x.sats = uint64_t(json_num(e, "sats"));
            x.claimed = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(e, "claimed"));
            exported_.push_back(x);
        }
    }
    if (!cfg_.nwc_uri.empty()) {
        std::string e;
        nwc_.configure(cfg_.nwc_uri, e);
    }
    return true;
}

void Till::close() {
    nwc_.stop();
    std::lock_guard<std::recursive_mutex> l(mu_);
    open_ = false;
    secure_zero(key_.data(), 32);
    cfg_ = TillSettings{};
    for (auto& m : wallet_)
        for (auto& p : m.second) secure_zero(&p.secret[0], p.secret.size());
    wallet_.clear();
    sales_.clear();
    exported_.clear();
}

TillSettings Till::settings() const {
    std::lock_guard<std::recursive_mutex> l(mu_);
    return cfg_;
}

bool Till::save_settings(const TillSettings& s, std::string& err) {
    std::lock_guard<std::recursive_mutex> l(mu_);
    if (!open_) {
        err = "till is locked";
        return false;
    }
    Json j(cJSON_CreateObject());
    cJSON_AddStringToObject(j.get(), "name", s.stall_name.c_str());
    cJSON_AddStringToObject(j.get(), "currency", s.currency.c_str());
    cJSON_AddStringToObject(j.get(), "nwc", s.nwc_uri.c_str());
    cJSON* m = cJSON_AddArrayToObject(j.get(), "mints");
    for (auto& x : s.trusted_mints) cJSON_AddItemToArray(m, cJSON_CreateString(x.c_str()));
    if (!store("till.cfg", json_print(j.get()))) {
        err = "could not save";
        return false;
    }
    cfg_ = s;
    return true;
}

bool Till::connect_wallet(const std::string& uri, std::string& alias, std::string& err) {
    if (uri.empty()) {
        nwc_.stop();
        TillSettings s = settings();
        s.nwc_uri.clear();
        return save_settings(s, err);
    }
    if (!nwc_.configure(uri, err)) return false;
    std::vector<std::string> methods;
    if (!nwc_.get_info(alias, methods, err)) {
        // Some wallets do not offer get_info; carry on if the code parsed.
        if (err != "wallet did not answer") err.clear();
        else {
            nwc_.stop();
            return false;
        }
    }
    bool can_invoice = methods.empty();
    for (auto& m : methods) can_invoice |= m == "make_invoice";
    if (!can_invoice) {
        nwc_.stop();
        err = "this connection cannot make invoices";
        return false;
    }
    TillSettings s = settings();
    s.nwc_uri = uri;
    return save_settings(s, err);
}

bool Till::wallet_connected() const { return nwc_.configured(); }

uint64_t Till::ecash_balance() const {
    uint64_t t = 0;
    for (auto& m : ecash_by_mint()) t += m.second;
    return t;
}

std::map<std::string, uint64_t> Till::ecash_by_mint() const {
    std::lock_guard<std::recursive_mutex> l(mu_);
    std::map<std::string, uint64_t> o;
    for (auto& m : wallet_) {
        uint64_t t = 0;
        for (auto& p : m.second) t += p.amount;
        if (t) o[m.first] = t;
    }
    return o;
}

bool Till::mint_trusted(const std::string& mint) const {
    std::lock_guard<std::recursive_mutex> l(mu_);
    return cfg_.trusted_mints.count(cashu::normalize_mint_url(mint)) > 0;
}

void Till::trust_mint(const std::string& mint) {
    TillSettings s = settings();
    s.trusted_mints.insert(cashu::normalize_mint_url(mint));
    std::string e;
    save_settings(s, e);
}

void Till::save_wallet() {
    Json j(cJSON_CreateObject());
    for (auto& m : wallet_) {
        if (m.second.empty()) continue;
        cJSON* a = cJSON_AddArrayToObject(j.get(), m.first.c_str());
        for (auto& p : m.second) cJSON_AddItemToArray(a, proof_to(p));
    }
    std::string s = json_print(j.get());
    if (!store("till.wallet", s)) T5LOG("till", "could not save the ecash wallet");
    secure_zero(&s[0], s.size());
}

bool Till::has_pending() const {
    Bytes b;
    return const_cast<Storage&>(st_).get("till.pending", b);
}

static bool already_spent(const std::string& err) {
    return err.find("spent") != std::string::npos || err.find("11001") != std::string::npos;
}

bool Till::receive_token(const cashu::Token& t, uint64_t& received, std::string& err) {
    received = 0;
    if (!is_open()) {
        err = "till is locked";
        return false;
    }
    if (t.unit != "sat") {
        err = "only sat ecash is accepted";
        return false;
    }
    if (has_pending()) {
        uint64_t r;
        std::string e;
        if (!recover_pending(r, e)) {
            err = "an earlier ecash payment is still being finished; try again in a moment";
            return false;
        }
    }
    cashu::MintClient mint(t.mint);
    uint64_t fee = 0;
    if (!mint.fee_for(t.proofs, fee, err)) return false;
    if (t.total() <= fee) {
        err = "token is smaller than the mint fee";
        return false;
    }
    cashu::PendingSwap ps;
    if (!mint.prepare_swap(t.proofs, cashu::split_amount(t.total() - fee), ps, err)) return false;
    {
        std::lock_guard<std::recursive_mutex> l(mu_);
        if (!store("till.pending", ps.to_json())) {
            err = "could not save";
            return false;
        }
    }
    std::vector<Proof> fresh;
    if (!mint.send_swap(ps, fresh, err)) {
        if (already_spent(err)) {
            st_.erase("till.pending");
            err = "this ecash has already been spent";
            return false;
        }
        // Network trouble: the mint may or may not have done the swap.
        std::string e2;
        if (recover_pending(received, e2) && received) return true;
        return false;
    }
    std::lock_guard<std::recursive_mutex> l(mu_);
    for (auto& p : fresh) received += p.amount;
    auto& v = wallet_[mint.url()];
    v.insert(v.end(), fresh.begin(), fresh.end());
    save_wallet();
    st_.erase("till.pending");
    return true;
}

bool Till::recover_pending(uint64_t& received, std::string& err) {
    received = 0;
    std::string s;
    cashu::PendingSwap ps;
    {
        std::lock_guard<std::recursive_mutex> l(mu_);
        if (!load("till.pending", s)) return true;
    }
    if (!cashu::PendingSwap::from_json(s, ps)) {
        st_.erase("till.pending");
        return true;
    }
    cashu::MintClient mint(ps.mint);
    std::vector<Proof> got;
    if (!mint.restore(ps, got, err)) return false;
    if (got.empty()) {
        // The mint never signed our outputs. Are the customer's proofs still good?
        std::vector<bool> spent;
        if (!mint.spent(ps.inputs, spent, err)) return false;
        bool any = false;
        for (bool b : spent) any |= b;
        if (any) {
            st_.erase("till.pending");
            err = "this ecash has already been spent";
            return false;
        }
        if (!mint.send_swap(ps, got, err)) {
            if (already_spent(err)) st_.erase("till.pending");
            return false;
        }
    }
    std::lock_guard<std::recursive_mutex> l(mu_);
    for (auto& p : got) received += p.amount;
    auto& v = wallet_[mint.url()];
    v.insert(v.end(), got.begin(), got.end());
    save_wallet();
    st_.erase("till.pending");
    return true;
}

void Till::save_exported() {
    Json j(cJSON_CreateArray());
    for (auto& x : exported_) {
        cJSON* o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "at", double(x.at));
        cJSON_AddStringToObject(o, "mint", x.mint.c_str());
        cJSON_AddStringToObject(o, "token", x.token.c_str());
        cJSON_AddNumberToObject(o, "sats", double(x.sats));
        cJSON_AddBoolToObject(o, "claimed", x.claimed);
        cJSON_AddItemToArray(j.get(), o);
    }
    store("till.exported", json_print(j.get()));
}

bool Till::export_mint(const std::string& mint_url, std::string& token, std::string& err) {
    std::lock_guard<std::recursive_mutex> l(mu_);
    std::string m = cashu::normalize_mint_url(mint_url);
    auto it = wallet_.find(m);
    if (it == wallet_.end() || it->second.empty()) {
        err = "no ecash from that mint";
        return false;
    }
    cashu::Token t;
    t.mint = m;
    t.proofs = it->second;
    t.memo = cfg_.stall_name + " takings";
    token = cashu::encode_token(t);
    ExportedToken x;
    x.at = platform_unix_time();
    x.mint = m;
    x.token = token;
    x.sats = t.total();
    exported_.insert(exported_.begin(), x);
    if (exported_.size() > 50) exported_.resize(50);
    save_exported();
    wallet_.erase(it);
    save_wallet();
    return true;
}

std::vector<ExportedToken> Till::exported() const {
    std::lock_guard<std::recursive_mutex> l(mu_);
    return exported_;
}

void Till::refresh_exported() {
    std::vector<ExportedToken> list = exported();
    bool changed = false;
    for (auto& x : list) {
        if (x.claimed) continue;
        cashu::Token t;
        std::string err;
        if (!cashu::decode_token(x.token, t, err)) continue;
        cashu::MintClient mint(x.mint);
        std::vector<bool> spent;
        if (!mint.spent(t.proofs, spent, err)) continue;
        bool all = !spent.empty();
        for (bool b : spent) all &= b;
        if (all) {
            x.claimed = true;
            changed = true;
        }
    }
    if (!changed) return;
    std::lock_guard<std::recursive_mutex> l(mu_);
    for (auto& x : exported_)
        for (auto& y : list)
            if (x.token == y.token) x.claimed = y.claimed;
    save_exported();
}

void Till::save_sales() {
    Json j(cJSON_CreateArray());
    for (auto& x : sales_) {
        cJSON* o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", x.id.c_str());
        cJSON_AddNumberToObject(o, "at", double(x.at));
        cJSON_AddNumberToObject(o, "sats", double(x.sats));
        cJSON_AddStringToObject(o, "method", x.method.c_str());
        cJSON_AddStringToObject(o, "fiat", x.fiat.c_str());
        cJSON_AddStringToObject(o, "note", x.note.c_str());
        cJSON_AddStringToObject(o, "receipt", x.receipt.c_str());
        cJSON_AddItemToArray(j.get(), o);
    }
    store("till.sales", json_print(j.get()));
}

bool Till::record_sale(uint64_t sats, const std::string& method, const std::string& fiat, const std::string& ref,
                       Sale& out, std::string& err) {
    std::lock_guard<std::recursive_mutex> l(mu_);
    if (!open_) {
        err = "till is locked";
        return false;
    }
    // The receipt is a normal signed Nostr note. It is never published; the
    // customer can scan it and keep it, and anyone can check the signature.
    Event e;
    std::string what = method == "lightning" ? "Lightning" : "Cashu ecash";
    e.kind = 1;
    e.content = "Receipt from " + cfg_.stall_name + ": " + format_sats(sats) + (fiat.empty() ? "" : " (" + fiat + ")") +
                " paid by " + what + ". Thank you.";
    e.tags.push_back({"t", "receipt"});
    e.tags.push_back({"amount", std::to_string(sats), "sat"});
    e.tags.push_back({"method", method});
    if (!fiat.empty()) e.tags.push_back({"fiat", fiat});
    if (!ref.empty()) e.tags.push_back({method == "lightning" ? "payment_hash" : "mint", ref});
    if (!signer_.sign_local(e)) {
        err = "could not sign the receipt";
        return false;
    }
    out = Sale{};
    out.id = e.id;
    out.at = e.created_at;
    out.sats = sats;
    out.method = method;
    out.fiat = fiat;
    out.receipt = e.to_json();
    sales_.insert(sales_.begin(), out);
    if (sales_.size() > 300) sales_.resize(300);
    save_sales();
    return true;
}

std::vector<Sale> Till::sales() const {
    std::lock_guard<std::recursive_mutex> l(mu_);
    return sales_;
}

uint64_t Till::takings_today() const {
    std::lock_guard<std::recursive_mutex> l(mu_);
    int64_t now = platform_unix_time(), start = now - now % 86400;
    uint64_t t = 0;
    for (auto& s : sales_)
        if (s.at >= start) t += s.sats;
    return t;
}

bool Till::btc_price(const std::string& cur, double& price, std::string& err) {
    {
        std::lock_guard<std::recursive_mutex> l(mu_);
        auto it = price_cache_.find(cur);
        if (it != price_cache_.end() && platform_millis() - it->second.second < 5 * 60 * 1000) {
            price = it->second.first;
            return true;
        }
    }
    HttpResponse r;
    if (!http_get("https://mempool.space/api/v1/prices", 10000, r, err)) return false;
    Json j = json_parse(r.body);
    price = j ? json_num(j.get(), cur.c_str()) : 0;
    if (r.status != 200 || price <= 0) {
        err = "no price for " + cur;
        return false;
    }
    std::lock_guard<std::recursive_mutex> l(mu_);
    price_cache_[cur] = {price, platform_millis()};
    return true;
}

}  // namespace t5
