#include "t5/nwc.h"

#include "t5/keys.h"
#include "t5/nip44.h"
#include "t5/platform.h"
#include "t5/uri.h"
#include "t5/ws.h"

namespace t5 {

static const char* SUB = "nwc";
static const int KIND_REQUEST = 23194, KIND_RESPONSE = 23195;

bool parse_nwc_uri(const std::string& s, NwcUri& out, std::string& err) {
    ParsedUri u;
    if (!parse_uri(s, u) || (u.scheme != "nostr+walletconnect" && u.scheme != "nostrwalletconnect")) {
        err = "Not a wallet connection code";
        return false;
    }
    if (!from_hex32(u.authority, out.wallet_pubkey) || !xonly_valid(out.wallet_pubkey)) {
        err = "Wallet code has a bad public key";
        return false;
    }
    Key32 sk;
    if (!from_hex32(u.first("secret"), sk) || !seckey_valid(sk)) {
        err = "Wallet code has no valid secret";
        return false;
    }
    out.secret.k = sk;
    secure_zero(sk.data(), 32);
    for (auto& r : u.all("relay")) {
        Url pu;
        std::string e;
        if (Url::parse(r, pu, e)) out.relays.push_back(r);
    }
    if (out.relays.empty()) {
        err = "Wallet code has no usable wss:// relay";
        return false;
    }
    out.lud16 = u.first("lud16");
    return true;
}

NwcClient::NwcClient() = default;
NwcClient::~NwcClient() { clear(); }

bool NwcClient::configure(const std::string& uri, std::string& err) {
    NwcUri n;
    if (!parse_nwc_uri(uri, n, err)) return false;
    clear();
    std::lock_guard<std::mutex> l(mu_);
    wallet_ = n.wallet_pubkey;
    sk_ = n.secret;
    xonly_pubkey(sk_.k, pub_);
    relay_ = n.relays.front();
    pool_.reset(new RelayPool());
    pool_->on_event([this](const std::string&, const std::string& sub, const Event& e) {
        if (sub == SUB) handle(e);
    });
    pool_->set_relays({relay_});
    std::string f = "{\"kinds\":[" + std::to_string(KIND_RESPONSE) + "],\"authors\":[\"" + to_hex(wallet_) +
                    "\"],\"#p\":[\"" + to_hex(pub_) + "\"],\"since\":" + std::to_string(platform_unix_time() - 60) +
                    "}";
    pool_->subscribe(SUB, f);
    configured_ = true;
    return true;
}

void NwcClient::clear() {
    std::unique_ptr<RelayPool> p;
    std::map<std::string, Pending> drop;
    {
        std::lock_guard<std::mutex> l(mu_);
        p.swap(pool_);
        drop.swap(pending_);
        configured_ = false;
        secure_zero(sk_.k.data(), 32);
    }
    if (p) p->stop();
    for (auto& d : drop) d.second.fn(false, {}, "Wallet disconnected");
}

bool NwcClient::configured() const {
    std::lock_guard<std::mutex> l(mu_);
    return configured_;
}

bool NwcClient::connected() const {
    std::lock_guard<std::mutex> l(mu_);
    return pool_ && pool_->any_connected();
}

std::string NwcClient::relay_host() const {
    std::lock_guard<std::mutex> l(mu_);
    Url u;
    std::string e;
    return Url::parse(relay_, u, e) ? u.host : relay_;
}

void NwcClient::request(const std::string& method, cJSON* params, InvoiceFn fn) {
    Json body(cJSON_CreateObject());
    cJSON_AddStringToObject(body.get(), "method", method.c_str());
    cJSON_AddItemToObject(body.get(), "params", params);
    std::lock_guard<std::mutex> l(mu_);
    if (!configured_ || !pool_) {
        fn(false, {}, "Set up a Lightning wallet first");
        return;
    }
    Event e;
    e.kind = KIND_REQUEST;
    e.created_at = platform_unix_time();
    e.tags = {{"p", to_hex(wallet_)}};
    // NIP-04 is what every NWC wallet understands today.
    if (!nip04::encrypt(sk_.k, wallet_, json_print(body.get()), e.content) || !e.sign(sk_.k)) {
        fn(false, {}, "Could not sign the wallet request");
        return;
    }
    pending_[e.id] = {std::move(fn), platform_millis() + 30000};
    pool_->publish(e);
}

void NwcClient::make_invoice(uint64_t msat, const std::string& desc, InvoiceFn fn) {
    cJSON* p = cJSON_CreateObject();
    cJSON_AddNumberToObject(p, "amount", double(msat));
    cJSON_AddStringToObject(p, "description", desc.c_str());
    cJSON_AddNumberToObject(p, "expiry", 900);
    request("make_invoice", p, std::move(fn));
}

void NwcClient::lookup_invoice(const std::string& hash, InvoiceFn fn) {
    cJSON* p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "payment_hash", hash.c_str());
    request("lookup_invoice", p, std::move(fn));
}

void NwcClient::handle(const Event& e) {
    if (e.kind != KIND_RESPONSE || !e.verify()) return;
    std::string req = e.tag_value("e");
    InvoiceFn fn;
    std::string pt;
    {
        std::lock_guard<std::mutex> l(mu_);
        auto it = pending_.find(req);
        if (it == pending_.end() || e.pubkey != to_hex(wallet_)) return;
        fn = std::move(it->second.fn);
        pending_.erase(it);
        bool ok;
        if (nip04::looks_like(e.content)) {
            ok = nip04::decrypt(sk_.k, wallet_, e.content, pt);
        } else {
            Key32 ck;
            ok = nip44::conversation_key(sk_.k, wallet_, ck) && nip44::decrypt(ck, e.content, pt);
            secure_zero(ck.data(), 32);
        }
        if (!ok) {
            fn(false, {}, "Could not read the wallet's reply");
            return;
        }
    }
    Json j = json_parse(pt);
    if (!j) {
        fn(false, {}, "Wallet sent a bad reply");
        return;
    }
    cJSON* er = cJSON_GetObjectItem(j.get(), "error");
    if (cJSON_IsObject(er)) {
        std::string m = json_str(er, "message", json_str(er, "code", "Wallet error"));
        fn(false, {}, m.substr(0, 100));
        return;
    }
    cJSON* r = cJSON_GetObjectItem(j.get(), "result");
    Invoice inv;
    inv.bolt11 = json_str(r, "invoice");
    inv.payment_hash = json_str(r, "payment_hash");
    inv.amount_msat = uint64_t(json_num(r, "amount"));
    std::string state = json_str(r, "state");
    inv.settled = state == "settled" || json_num(r, "settled_at") > 0 ||
                  (!json_str(r, "preimage").empty() && state != "pending" && state != "failed");
    fn(true, inv, "");
}

void NwcClient::tick() {
    std::vector<InvoiceFn> late;
    {
        std::lock_guard<std::mutex> l(mu_);
        uint64_t now = platform_millis();
        for (auto it = pending_.begin(); it != pending_.end();) {
            if (now > it->second.expires_ms) {
                late.push_back(std::move(it->second.fn));
                it = pending_.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (auto& f : late) f(false, {}, "Wallet did not answer");
}

}  // namespace t5
