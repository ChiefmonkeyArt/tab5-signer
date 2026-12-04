#include "t5/signer.h"

#include <algorithm>

#include "t5/crypto.h"
#include "t5/keys.h"
#include "t5/kinds.h"
#include "t5/nip19.h"
#include "t5/nip44.h"
#include "t5/platform.h"

namespace t5 {

static const char* K_CLIENTS = "signer.clients";
static const char* SUB_ID = "t5-nip46";
static const int KIND_NIP46 = 24133;

std::string PendingRequest::summary() const {
    if (method == "sign_event") return "Sign: " + kind_label(unsigned_event.kind);
    if (method == "nip44_encrypt" || method == "nip04_encrypt") return "Encrypt a message";
    if (method == "nip44_decrypt" || method == "nip04_decrypt") return "Read an encrypted message";
    return method;
}

Signer::Signer(Storage& st, RelayPool& pool, SignerConfig cfg) : st_(st), pool_(pool), cfg_(std::move(cfg)) {
    load_clients();
    pool_.on_event([this](const std::string&, const std::string& sub, const Event& e) {
        if (sub == SUB_ID) handle(e);
    });
}

Signer::~Signer() {
    pool_.on_event(nullptr);
    lock();
}

void Signer::notify() {
    if (on_change) on_change();
}

void Signer::unlock(const VaultSecrets& s) {
    {
        std::lock_guard<std::recursive_mutex> l(mu_);
        user_sk_ = s.user_sk;
        transport_sk_ = s.transport_sk;
        xonly_pubkey(user_sk_.k, user_pub_);
        xonly_pubkey(transport_sk_.k, transport_pub_);
        unlocked_ = true;
        if (bunker_secret_.empty()) rotate_bunker_secret();
    }
    refresh_relays();
    std::string f = "{\"kinds\":[24133],\"#p\":[\"" + to_hex(transport_pub_) +
                    "\"],\"since\":" + std::to_string(platform_unix_time() - 30) + "}";
    pool_.subscribe(SUB_ID, f);
    notify();
}

void Signer::lock() {
    {
        std::lock_guard<std::recursive_mutex> l(mu_);
        if (!unlocked_) return;
        for (auto& r : pending_) reply(r.client_pubkey, r.rpc_id, "", "device locked", r.used_nip04);
        pending_.clear();
        unlocked_ = false;
        secure_zero(user_sk_.data(), 32);
        secure_zero(transport_sk_.data(), 32);
    }
    pool_.unsubscribe(SUB_ID);
    notify();
}

bool Signer::unlocked() const {
    std::lock_guard<std::recursive_mutex> l(mu_);
    return unlocked_;
}
Key32 Signer::user_pubkey() const {
    std::lock_guard<std::recursive_mutex> l(mu_);
    return user_pub_;
}
Key32 Signer::transport_pubkey() const {
    std::lock_guard<std::recursive_mutex> l(mu_);
    return transport_pub_;
}

void Signer::rotate_bunker_secret() {
    std::lock_guard<std::recursive_mutex> l(mu_);
    bunker_secret_ = to_hex(random_bytes(16));
}

std::string Signer::bunker_uri() {
    std::lock_guard<std::recursive_mutex> l(mu_);
    return make_bunker_uri(transport_pub_, cfg_.relays, bunker_secret_);
}

void Signer::refresh_relays() {
    std::vector<std::string> all;
    {
        std::lock_guard<std::recursive_mutex> l(mu_);
        all = cfg_.relays;
        for (auto& c : clients_)
            for (auto& r : c.second.relays)
                if (std::find(all.begin(), all.end(), r) == all.end()) all.push_back(r);
    }
    pool_.set_relays(all);
}

// ---------- persistence ----------

void Signer::load_clients() {
    std::string s;
    if (!st_.get_str(K_CLIENTS, s)) return;
    Json j = json_parse(s);
    if (!j || !cJSON_IsArray(j.get())) return;
    const cJSON* c;
    cJSON_ArrayForEach(c, j.get()) {
        ClientApp a;
        a.pubkey = json_str(c, "pubkey");
        a.name = json_str(c, "name");
        a.url = json_str(c, "url");
        a.connected_at = int64_t(json_num(c, "connected_at"));
        a.last_seen = int64_t(json_num(c, "last_seen"));
        a.signed_count = uint32_t(json_num(c, "signed"));
        const cJSON* x;
        cJSON_ArrayForEach(x, cJSON_GetObjectItem(c, "relays")) if (cJSON_IsString(x)) a.relays.push_back(x->valuestring);
        cJSON_ArrayForEach(x, cJSON_GetObjectItem(c, "methods")) if (cJSON_IsString(x)) a.always_methods.insert(x->valuestring);
        cJSON_ArrayForEach(x, cJSON_GetObjectItem(c, "kinds")) if (cJSON_IsNumber(x)) a.always_kinds.insert(x->valueint);
        if (a.pubkey.size() == 64) clients_[a.pubkey] = a;
    }
}

void Signer::save_clients() {
    Json arr(cJSON_CreateArray());
    for (auto& kv : clients_) {
        const ClientApp& a = kv.second;
        cJSON* o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "pubkey", a.pubkey.c_str());
        cJSON_AddStringToObject(o, "name", a.name.c_str());
        cJSON_AddStringToObject(o, "url", a.url.c_str());
        cJSON_AddNumberToObject(o, "connected_at", double(a.connected_at));
        cJSON_AddNumberToObject(o, "last_seen", double(a.last_seen));
        cJSON_AddNumberToObject(o, "signed", a.signed_count);
        cJSON* r = cJSON_AddArrayToObject(o, "relays");
        for (auto& x : a.relays) cJSON_AddItemToArray(r, cJSON_CreateString(x.c_str()));
        cJSON* m = cJSON_AddArrayToObject(o, "methods");
        for (auto& x : a.always_methods) cJSON_AddItemToArray(m, cJSON_CreateString(x.c_str()));
        cJSON* k = cJSON_AddArrayToObject(o, "kinds");
        for (int x : a.always_kinds) cJSON_AddItemToArray(k, cJSON_CreateNumber(x));
        cJSON_AddItemToArray(arr.get(), o);
    }
    st_.put_str(K_CLIENTS, json_print(arr.get()));
}

std::vector<ClientApp> Signer::clients() const {
    std::lock_guard<std::recursive_mutex> l(mu_);
    std::vector<ClientApp> v;
    for (auto& kv : clients_) v.push_back(kv.second);
    std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.last_seen > b.last_seen; });
    return v;
}

void Signer::forget_client(const std::string& pk) {
    {
        std::lock_guard<std::recursive_mutex> l(mu_);
        clients_.erase(pk);
        save_clients();
    }
    refresh_relays();
    notify();
}

void Signer::set_always(const std::string& pk, int kind, bool on) {
    std::lock_guard<std::recursive_mutex> l(mu_);
    auto it = clients_.find(pk);
    if (it == clients_.end()) return;
    if (on && !kind_is_sensitive(kind))
        it->second.always_kinds.insert(kind);
    else
        it->second.always_kinds.erase(kind);
    save_clients();
}

// ---------- nostrconnect:// (Tab5 scans the app's QR code) ----------

bool Signer::connect_nostrconnect(const std::string& uri, std::string& err) {
    NostrConnectUri nc;
    if (!parse_nostrconnect(uri, nc, err)) return false;
    std::string pk = to_hex(nc.client_pubkey);
    {
        std::lock_guard<std::recursive_mutex> l(mu_);
        if (!unlocked_) {
            err = "Unlock first";
            return false;
        }
        ClientApp& a = clients_[pk];
        a.pubkey = pk;
        a.name = nc.name.empty() ? short_npub(nc.client_pubkey) : nc.name;
        a.url = nc.url;
        a.relays = nc.relays;
        a.connected_at = a.last_seen = platform_unix_time();
        save_clients();
    }
    refresh_relays();
    // Give fresh relay connections a moment, then announce ourselves.
    for (int i = 0; i < 30 && !pool_.any_connected(); i++) platform_sleep_ms(100);
    reply(pk, to_hex(random_bytes(8)), nc.secret, "", false);
    notify();
    return true;
}

// ---------- request handling ----------

void Signer::reply(const std::string& client_hex, const std::string& rpc_id, const std::string& result,
                   const std::string& error, bool nip04) {
    std::lock_guard<std::recursive_mutex> l(mu_);
    if (!unlocked_) return;
    Key32 peer;
    if (!from_hex32(client_hex, peer)) return;
    Json o(cJSON_CreateObject());
    cJSON_AddStringToObject(o.get(), "id", rpc_id.c_str());
    cJSON_AddStringToObject(o.get(), "result", result.c_str());
    if (!error.empty()) cJSON_AddStringToObject(o.get(), "error", error.c_str());
    std::string body = json_print(o.get());
    Event e;
    e.kind = KIND_NIP46;
    e.tags.push_back({"p", client_hex});
    bool ok;
    if (nip04) {
        ok = nip04::encrypt(transport_sk_.k, peer, body, e.content);
    } else {
        Key32 ck;
        ok = nip44::conversation_key(transport_sk_.k, peer, ck) && nip44::encrypt(ck, body, e.content);
        secure_zero(ck.data(), 32);
    }
    if (!ok || !e.sign(transport_sk_.k)) {
        T5LOG("signer", "could not build reply");
        return;
    }
    pool_.publish(e);
}

bool Signer::allowed_without_asking(const ClientApp& c, const PendingRequest& r) const {
    if (r.method == "sign_event")
        return !kind_is_sensitive(r.unsigned_event.kind) && c.always_kinds.count(r.unsigned_event.kind);
    return c.always_methods.count(r.method) > 0;
}

void Signer::handle(const Event& e) {
    std::lock_guard<std::recursive_mutex> l(mu_);
    if (!unlocked_ || e.kind != KIND_NIP46) return;
    if (e.created_at < platform_unix_time() - 300) return;  // stale replay
    Key32 sender;
    if (!from_hex32(e.pubkey, sender)) return;

    std::string body;
    bool nip04 = nip04::looks_like(e.content);
    bool ok;
    if (nip04) {
        ok = nip04::decrypt(transport_sk_.k, sender, e.content, body);
    } else {
        Key32 ck;
        ok = nip44::conversation_key(transport_sk_.k, sender, ck) && nip44::decrypt(ck, e.content, body);
        secure_zero(ck.data(), 32);
    }
    if (!ok) return;
    Json j = json_parse(body);
    if (!j) return;
    PendingRequest r;
    r.client_pubkey = e.pubkey;
    r.rpc_id = json_str(j.get(), "id");
    r.method = json_str(j.get(), "method");
    r.used_nip04 = nip04;
    std::vector<std::string> params;
    const cJSON* p;
    cJSON_ArrayForEach(p, cJSON_GetObjectItem(j.get(), "params")) params.push_back(cJSON_IsString(p) ? p->valuestring : "");
    if (r.rpc_id.empty() || r.method.empty()) return;

    auto it = clients_.find(e.pubkey);

    if (r.method == "connect") {
        // params: [remote_signer_pubkey, secret?, perms?]
        if (params.empty() || params[0] != to_hex(transport_pub_)) {
            reply(e.pubkey, r.rpc_id, "", "wrong signer", nip04);
            return;
        }
        bool known = it != clients_.end();
        std::string secret = params.size() > 1 ? params[1] : "";
        bool secret_ok = !bunker_secret_.empty() && secret.size() == bunker_secret_.size() &&
                         ct_equal(reinterpret_cast<const uint8_t*>(secret.data()),
                                  reinterpret_cast<const uint8_t*>(bunker_secret_.data()), secret.size());
        if (!known && !secret_ok) {
            T5LOG("signer", "connect from unknown app %.16s...", e.pubkey.c_str());
            reply(e.pubkey, r.rpc_id, "", "unknown app: scan or show a new code", nip04);
            return;
        }
        if (!known) {
            ClientApp a;
            a.pubkey = e.pubkey;
            a.name = "App " + short_npub(sender);
            a.relays = {};
            a.connected_at = platform_unix_time();
            clients_[e.pubkey] = a;
            rotate_bunker_secret();  // one use only
            if (on_activity) on_activity("connect", a.name, true);
        }
        clients_[e.pubkey].last_seen = platform_unix_time();
        save_clients();
        reply(e.pubkey, r.rpc_id, secret_ok ? secret : "ack", "", nip04);
        notify();
        return;
    }

    if (it == clients_.end()) {
        reply(e.pubkey, r.rpc_id, "", "not connected", nip04);
        return;
    }
    ClientApp& c = it->second;
    c.last_seen = platform_unix_time();
    r.client_name = c.name;

    if (r.method == "ping") {
        reply(e.pubkey, r.rpc_id, "pong", "", nip04);
        return;
    }
    if (r.method == "get_public_key") {
        reply(e.pubkey, r.rpc_id, to_hex(user_pub_), "", nip04);
        return;
    }
    if (r.method == "switch_relays") {
        // Keep the current relays; reply with them so the app stays in sync.
        std::string list = "[";
        const auto& rl = c.relays.empty() ? cfg_.relays : c.relays;
        for (size_t i = 0; i < rl.size(); i++) list += (i ? "," : "") + json_escape(rl[i]);
        list += "]";
        reply(e.pubkey, r.rpc_id, list, "", nip04);
        return;
    }
    if (r.method == "logout") {
        clients_.erase(it);
        save_clients();
        reply(e.pubkey, r.rpc_id, "ack", "", nip04);
        notify();
        return;
    }
    if (r.method == "sign_event") {
        if (params.empty() || !Event::from_json(params[0], r.unsigned_event)) {
            reply(e.pubkey, r.rpc_id, "", "bad event", nip04);
            return;
        }
        r.can_always = !kind_is_sensitive(r.unsigned_event.kind);
    } else if (r.method == "nip44_encrypt" || r.method == "nip44_decrypt" || r.method == "nip04_encrypt" ||
               r.method == "nip04_decrypt") {
        if (params.size() < 2) {
            reply(e.pubkey, r.rpc_id, "", "missing params", nip04);
            return;
        }
        r.peer = params[0];
        r.text = params[1];
    } else {
        reply(e.pubkey, r.rpc_id, "", "unsupported method", nip04);
        return;
    }

    if (allowed_without_asking(c, r)) {
        std::string result, error;
        bool done = execute(r, result, error);
        reply(e.pubkey, r.rpc_id, result, error, nip04);
        if (on_activity) on_activity(r.method, c.name, done);
        return;
    }
    size_t per_client = size_t(std::count_if(pending_.begin(), pending_.end(),
                                             [&](auto& x) { return x.client_pubkey == e.pubkey; }));
    if (pending_.size() >= cfg_.max_pending || per_client >= 5) {
        reply(e.pubkey, r.rpc_id, "", "too many requests waiting", nip04);
        return;
    }
    r.local_id = next_id_++;
    r.expires_ms = platform_millis() + cfg_.request_timeout_ms;
    pending_.push_back(std::move(r));
    notify();
}

bool Signer::execute(PendingRequest& r, std::string& result, std::string& error) {
    if (r.method == "sign_event") {
        Event ev = r.unsigned_event;
        if (ev.created_at == 0) ev.created_at = platform_unix_time();
        if (!ev.sign(user_sk_.k)) {
            error = "signing failed";
            return false;
        }
        result = ev.to_json();
        auto it = clients_.find(r.client_pubkey);
        if (it != clients_.end()) it->second.signed_count++;
        save_clients();
        return true;
    }
    Key32 peer;
    if (!parse_pubkey(r.peer, peer)) {
        error = "bad pubkey";
        return false;
    }
    bool ok = false;
    if (r.method == "nip44_encrypt" || r.method == "nip44_decrypt") {
        Key32 ck;
        if (nip44::conversation_key(user_sk_.k, peer, ck))
            ok = r.method == "nip44_encrypt" ? nip44::encrypt(ck, r.text, result) : nip44::decrypt(ck, r.text, result);
        secure_zero(ck.data(), 32);
    } else if (r.method == "nip04_encrypt") {
        ok = nip04::encrypt(user_sk_.k, peer, r.text, result);
    } else if (r.method == "nip04_decrypt") {
        ok = nip04::decrypt(user_sk_.k, peer, r.text, result);
    }
    if (!ok) error = "encryption failed";
    return ok;
}

std::vector<PendingRequest> Signer::pending() const {
    std::lock_guard<std::recursive_mutex> l(mu_);
    return pending_;
}

void Signer::decide(uint32_t id, Decision d) {
    std::string method, name;
    bool ok = false;
    {
        std::lock_guard<std::recursive_mutex> l(mu_);
        auto it = std::find_if(pending_.begin(), pending_.end(), [&](auto& r) { return r.local_id == id; });
        if (it == pending_.end()) return;
        PendingRequest r = *it;
        pending_.erase(it);
        method = r.method;
        name = r.client_name;
        if (d == Decision::Deny) {
            reply(r.client_pubkey, r.rpc_id, "", "rejected on device", r.used_nip04);
        } else {
            if (d == Decision::AllowAlways && r.can_always) {
                auto c = clients_.find(r.client_pubkey);
                if (c != clients_.end()) {
                    if (r.method == "sign_event")
                        c->second.always_kinds.insert(r.unsigned_event.kind);
                    else
                        c->second.always_methods.insert(r.method);
                    save_clients();
                }
            }
            std::string result, error;
            ok = execute(r, result, error);
            reply(r.client_pubkey, r.rpc_id, result, error, r.used_nip04);
        }
    }
    if (on_activity) on_activity(method, name, ok);
    notify();
}

void Signer::tick() {
    bool changed = false;
    {
        std::lock_guard<std::recursive_mutex> l(mu_);
        uint64_t now = platform_millis();
        for (auto it = pending_.begin(); it != pending_.end();) {
            if (now > it->expires_ms) {
                reply(it->client_pubkey, it->rpc_id, "", "timed out waiting for approval", it->used_nip04);
                it = pending_.erase(it);
                changed = true;
            } else {
                ++it;
            }
        }
    }
    if (changed) notify();
}

bool Signer::sign_local(Event& e) {
    std::lock_guard<std::recursive_mutex> l(mu_);
    return unlocked_ && e.sign(user_sk_.k);
}

bool Signer::derive_app_key(const std::string& label, Key32& out) {
    std::lock_guard<std::recursive_mutex> l(mu_);
    if (!unlocked_) return false;
    std::string m = "t5-app-key:" + label;
    out = hmac_sha256(user_sk_.k.data(), 32, reinterpret_cast<const uint8_t*>(m.data()), m.size());
    return true;
}

bool Signer::fips_identity(Key32& out) {
    std::lock_guard<std::recursive_mutex> l(mu_);
    if (!unlocked_) return false;
    out = user_sk_.k;
    return true;
}

bool Signer::local_key(const std::string& purpose, Key32& out) {
    std::lock_guard<std::recursive_mutex> l(mu_);
    if (!unlocked_) return false;
    static const char salt[] = "t5-local-key";
    Key32 prk = hkdf_extract((const uint8_t*)salt, sizeof salt - 1, user_sk_.k.data(), 32);
    bool ok = hkdf_expand(prk.data(), 32, (const uint8_t*)purpose.data(), purpose.size(), out.data(), 32);
    secure_zero(prk.data(), 32);
    return ok;
}

bool Signer::nip44_encrypt_local(const Key32& peer, const std::string& pt, std::string& out) {
    std::lock_guard<std::recursive_mutex> l(mu_);
    Key32 ck;
    bool ok = unlocked_ && nip44::conversation_key(user_sk_.k, peer, ck) && nip44::encrypt(ck, pt, out);
    secure_zero(ck.data(), 32);
    return ok;
}

bool Signer::nip44_decrypt_local(const Key32& peer, const std::string& ct, std::string& out) {
    std::lock_guard<std::recursive_mutex> l(mu_);
    Key32 ck;
    bool ok = unlocked_ && nip44::conversation_key(user_sk_.k, peer, ck) && nip44::decrypt(ck, ct, out);
    secure_zero(ck.data(), 32);
    return ok;
}

}  // namespace t5
