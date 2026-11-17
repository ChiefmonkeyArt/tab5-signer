#include "t5/nwc.h"

#include <chrono>

#include "t5/event.h"
#include "t5/json.h"
#include "t5/keys.h"
#include "t5/nip44.h"
#include "t5/platform.h"
#include "t5/uri.h"
#include "t5/ws.h"

namespace t5 {

static const int kRequest = 23194, kResponse = 23195, kInfo = 13194;

bool parse_nwc_uri(const std::string& s, NwcUri& out, std::string& err) {
    ParsedUri u;
    if (!parse_uri(s, u) || (u.scheme != "nostr+walletconnect" && u.scheme != "nostrwalletconnect")) {
        err = "not a Nostr Wallet Connect code";
        return false;
    }
    if (!from_hex32(u.authority, out.wallet_pubkey) || !xonly_valid(out.wallet_pubkey)) {
        err = "wallet key in the code is not valid";
        return false;
    }
    Bytes sk;
    if (!from_hex(u.first("secret"), sk) || sk.size() != 32) {
        err = "code has no valid secret";
        return false;
    }
    std::copy(sk.begin(), sk.end(), out.secret.k.begin());
    secure_zero(sk.data(), sk.size());
    if (!seckey_valid(out.secret.k)) {
        err = "code has no valid secret";
        return false;
    }
    out.relays.clear();
    for (auto& r : u.all("relay")) {
        Url pu;
        std::string e;
        if (Url::parse(r, pu, e)) out.relays.push_back(r);
    }
    if (out.relays.empty()) {
        err = "code has no usable relay (wss:// needed)";
        return false;
    }
    out.lud16 = u.first("lud16");
    return true;
}

NwcClient::NwcClient() = default;
NwcClient::~NwcClient() { stop(); }

bool NwcClient::configured() const {
    std::lock_guard<std::mutex> l(mu_);
    return configured_;
}

void NwcClient::stop() {
    std::unique_ptr<RelayPool> p;
    {
        std::lock_guard<std::mutex> l(mu_);
        p.swap(pool_);
        configured_ = false;
        replies_.clear();
    }
    if (p) p->stop();
}

bool NwcClient::configure(const std::string& s, std::string& err) {
    NwcUri u;
    if (!parse_nwc_uri(s, u, err)) return false;
    stop();
    Key32 pub;
    if (!xonly_pubkey(u.secret.k, pub)) {
        err = "code has no valid secret";
        return false;
    }
    auto pool = std::make_unique<RelayPool>();
    pool->on_event([this](const std::string&, const std::string&, const Event& e) { on_event(e); });
    pool->set_relays(u.relays);
    std::string wallet = to_hex(u.wallet_pubkey), me = to_hex(pub);
    pool->subscribe("nwc", "{\"kinds\":[23195],\"authors\":[\"" + wallet + "\"],\"#p\":[\"" + me +
                               "\"],\"since\":" + std::to_string(platform_unix_time() - 60) + "}");
    pool->subscribe("nwcinfo", "{\"kinds\":[13194],\"authors\":[\"" + wallet + "\"],\"limit\":1}");
    std::lock_guard<std::mutex> l(mu_);
    uri_ = u;
    client_pub_ = pub;
    enc_ = 0;
    pool_ = std::move(pool);
    configured_ = true;
    return true;
}

void NwcClient::on_event(const Event& e) {
    if (!e.verify()) return;
    std::lock_guard<std::mutex> l(mu_);
    if (!configured_ || e.pubkey != to_hex(uri_.wallet_pubkey)) return;
    if (e.kind == kInfo) {
        bool n44 = false;
        for (auto& t : e.tags)
            if (t.size() >= 2 && t[0] == "encryption" && t[1].find("nip44_v2") != std::string::npos) n44 = true;
        enc_ = n44 ? 44 : 4;
        cv_.notify_all();
        return;
    }
    if (e.kind != kResponse) return;
    std::string req = e.tag_value("e");
    if (req.empty()) return;
    std::string pt;
    bool ok;
    if (nip04::looks_like(e.content)) {
        ok = nip04::decrypt(uri_.secret.k, uri_.wallet_pubkey, e.content, pt);
    } else {
        Key32 ck;
        ok = nip44::conversation_key(uri_.secret.k, uri_.wallet_pubkey, ck) && nip44::decrypt(ck, e.content, pt);
        secure_zero(ck.data(), 32);
    }
    if (!ok) return;
    replies_[req] = pt;
    cv_.notify_all();
}

void NwcClient::detect_encryption(int timeout_ms) {
    std::unique_lock<std::mutex> l(mu_);
    cv_.wait_for(l, std::chrono::milliseconds(timeout_ms), [this] { return enc_ != 0; });
    if (enc_ == 0) enc_ = 4;  // no info event: NIP-47 says assume NIP-04
}

bool NwcClient::call(const std::string& method, cJSON* params, std::string& result_json, std::string& err,
                     int timeout_ms) {
    Json req(cJSON_CreateObject());
    cJSON_AddStringToObject(req.get(), "method", method.c_str());
    cJSON_AddItemToObject(req.get(), "params", params ? params : cJSON_CreateObject());
    std::string pt = json_print(req.get());
    if (!configured()) {
        err = "wallet not connected";
        return false;
    }
    {
        std::unique_lock<std::mutex> l(mu_);
        if (enc_ == 0) {
            l.unlock();
            detect_encryption(4000);
        }
    }
    Event e;
    std::string id;
    {
        std::lock_guard<std::mutex> l(mu_);
        if (!configured_) {
            err = "wallet not connected";
            return false;
        }
        e.kind = kRequest;
        e.tags.push_back({"p", to_hex(uri_.wallet_pubkey)});
        bool ok;
        if (enc_ == 44) {
            e.tags.push_back({"encryption", "nip44_v2"});
            Key32 ck;
            ok = nip44::conversation_key(uri_.secret.k, uri_.wallet_pubkey, ck) && nip44::encrypt(ck, pt, e.content);
            secure_zero(ck.data(), 32);
        } else {
            ok = nip04::encrypt(uri_.secret.k, uri_.wallet_pubkey, pt, e.content);
        }
        if (!ok || !e.sign(uri_.secret.k)) {
            err = "could not encrypt the request";
            return false;
        }
        id = e.id;
        pool_->publish(e);
    }
    std::string reply;
    {
        std::unique_lock<std::mutex> l(mu_);
        if (!cv_.wait_for(l, std::chrono::milliseconds(timeout_ms), [&] { return replies_.count(id) > 0; })) {
            err = "wallet did not answer";
            return false;
        }
        reply = replies_[id];
        replies_.erase(id);
    }
    Json j = json_parse(reply);
    if (!j) {
        err = "wallet sent a bad reply";
        return false;
    }
    const cJSON* er = cJSON_GetObjectItemCaseSensitive(j.get(), "error");
    if (cJSON_IsObject(er)) {
        err = json_str(er, "message", json_str(er, "code", "wallet error"));
        return false;
    }
    const cJSON* res = cJSON_GetObjectItemCaseSensitive(j.get(), "result");
    if (!cJSON_IsObject(res)) {
        err = "wallet sent no result";
        return false;
    }
    result_json = json_print(res);
    return true;
}

bool NwcClient::get_info(std::string& alias, std::vector<std::string>& methods, std::string& err, int timeout_ms) {
    std::string r;
    if (!call("get_info", nullptr, r, err, timeout_ms)) return false;
    Json j = json_parse(r);
    alias = json_str(j.get(), "alias");
    methods.clear();
    const cJSON* m;
    cJSON_ArrayForEach(m, cJSON_GetObjectItemCaseSensitive(j.get(), "methods")) if (cJSON_IsString(m))
        methods.push_back(m->valuestring);
    return true;
}

static void fill_invoice(const cJSON* j, NwcInvoice& out) {
    out.bolt11 = json_str(j, "invoice", out.bolt11);
    out.payment_hash = json_str(j, "payment_hash", out.payment_hash);
    out.amount_msat = uint64_t(json_num(j, "amount", double(out.amount_msat)));
    out.preimage = json_str(j, "preimage");
    const cJSON* s = cJSON_GetObjectItemCaseSensitive(j, "settled_at");
    std::string state = json_str(j, "state");
    out.paid = (cJSON_IsNumber(s) && s->valuedouble > 0) || state == "settled";
}

bool NwcClient::make_invoice(uint64_t amount_msat, const std::string& desc, NwcInvoice& out, std::string& err,
                             int timeout_ms) {
    cJSON* p = cJSON_CreateObject();
    cJSON_AddNumberToObject(p, "amount", double(amount_msat));
    if (!desc.empty()) cJSON_AddStringToObject(p, "description", desc.c_str());
    cJSON_AddNumberToObject(p, "expiry", 600);
    std::string r;
    if (!call("make_invoice", p, r, err, timeout_ms)) return false;
    Json j = json_parse(r);
    out = NwcInvoice{};
    out.amount_msat = amount_msat;
    fill_invoice(j.get(), out);
    if (out.bolt11.empty() || out.payment_hash.empty()) {
        err = "wallet sent no invoice";
        return false;
    }
    return true;
}

bool NwcClient::lookup_invoice(const std::string& hash, NwcInvoice& out, std::string& err, int timeout_ms) {
    cJSON* p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "payment_hash", hash.c_str());
    std::string r;
    if (!call("lookup_invoice", p, r, err, timeout_ms)) return false;
    Json j = json_parse(r);
    fill_invoice(j.get(), out);
    return true;
}

}  // namespace t5
