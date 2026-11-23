#include "t5/cvm.h"

#include <chrono>
#include <cstring>

#include "t5/crypto.h"
#include "t5/keys.h"
#include "t5/nip44.h"
#include "t5/platform.h"

namespace t5 {
namespace cvm {

static Secret32 one_time_key() {
    Secret32 k;
    do {
        platform_random(k.k.data(), 32);
    } while (!seckey_valid(k.k));
    return k;
}

bool wrap(const Event& inner, const Key32& to, int kind, Event& out, std::string& err) {
    Secret32 eph = one_time_key();
    Key32 ck;
    Event gift;
    gift.kind = kind;
    gift.created_at = platform_unix_time();
    gift.tags = {{"p", to_hex(to)}};
    bool ok = nip44::conversation_key(eph.k, to, ck) && nip44::encrypt(ck, inner.to_json(), gift.content) &&
              gift.sign(eph.k);
    secure_zero(ck.data(), 32);
    if (!ok) {
        err = "could not wrap the request";
        return false;
    }
    out = gift;
    return true;
}

bool unwrap(const nip59::Identity& me, const Event& gift, Event& inner, std::string& err) {
    Key32 wp;
    std::string js;
    if ((gift.kind != kGiftWrap && gift.kind != kEphemeralGiftWrap) || !from_hex32(gift.pubkey, wp) ||
        !me.decrypt(wp, gift.content, js)) {
        err = "not for us";
        return false;
    }
    if (!Event::from_json(js, inner) || !inner.verify()) {
        err = "bad inner event";
        return false;
    }
    return true;
}

nip59::Identity key_identity(const Secret32& sk) {
    nip59::Identity id;
    xonly_pubkey(sk.k, id.pub);
    auto k = std::make_shared<Secret32>(sk);
    id.sign = [k](Event& e) { return e.sign(k->k); };
    id.encrypt = [k](const Key32& p, const std::string& in, std::string& out) {
        Key32 ck;
        bool ok = nip44::conversation_key(k->k, p, ck) && nip44::encrypt(ck, in, out);
        secure_zero(ck.data(), 32);
        return ok;
    };
    id.decrypt = [k](const Key32& p, const std::string& in, std::string& out) {
        Key32 ck;
        bool ok = nip44::conversation_key(k->k, p, ck) && nip44::decrypt(ck, in, out);
        secure_zero(ck.data(), 32);
        return ok;
    };
    return id;
}

Client::Client() = default;
Client::~Client() { stop(); }

int Client::add_identity(const nip59::Identity& who) {
    std::lock_guard<std::mutex> l(mu_);
    ids_.push_back(who);
    return int(ids_.size()) - 1;
}

void Client::clear_identities() {
    std::lock_guard<std::mutex> l(mu_);
    ids_.clear();
}

bool Client::configured() const {
    std::lock_guard<std::mutex> l(mu_);
    return configured_;
}

bool Client::connected() const {
    std::lock_guard<std::mutex> l(mu_);
    return pool_ && pool_->any_connected();
}

void Client::stop() {
    std::unique_ptr<RelayPool> p;
    {
        std::lock_guard<std::mutex> l(mu_);
        p.swap(pool_);
        configured_ = false;
        replies_.clear();
        xfers_.clear();
        pending_.clear();
    }
    if (p) p->stop();
    cv_.notify_all();
}

bool Client::configure(const std::string& server_hex, const std::vector<std::string>& relays, bool encrypt,
                       std::string& err) {
    Key32 sp;
    if (!from_hex32(server_hex, sp) || !xonly_valid(sp)) {
        err = "bad coordinator key";
        return false;
    }
    if (relays.empty()) {
        err = "no relays";
        return false;
    }
    stop();
    std::string pubs;
    {
        std::lock_guard<std::mutex> l(mu_);
        if (ids_.empty()) {
            err = "no identity";
            return false;
        }
        for (auto& i : ids_) pubs += (pubs.empty() ? "\"" : ",\"") + to_hex(i.pub) + "\"";
    }
    auto pool = std::make_unique<RelayPool>();
    pool->on_event([this](const std::string&, const std::string&, const Event& e) { on_event(e); });
    pool->set_relays(relays);
    std::string kinds = encrypt ? "[1059,21059]" : "[25910]";
    pool->subscribe("cvm", "{\"kinds\":" + kinds + ",\"#p\":[" + pubs + "],\"since\":" +
                               std::to_string(platform_unix_time() - 60) + "}");
    std::lock_guard<std::mutex> l(mu_);
    server_ = sp;
    server_hex_ = server_hex;
    encrypt_ = encrypt;
    pool_ = std::move(pool);
    configured_ = true;
    return true;
}

void Client::on_event(const Event& e) {
    if (!e.verify()) return;
    if (e.kind == kMessages) {
        bool enc;
        {
            std::lock_guard<std::mutex> l(mu_);
            enc = encrypt_;
        }
        if (!enc) on_inner(e);
        return;
    }
    if (e.kind != kGiftWrap && e.kind != kEphemeralGiftWrap) return;
    std::string to = e.tag_value("p");
    std::vector<nip59::Identity> ids;
    {
        std::lock_guard<std::mutex> l(mu_);
        ids = ids_;
    }
    for (auto& id : ids) {
        if (to != to_hex(id.pub)) continue;
        Event inner;
        std::string err;
        if (cvm::unwrap(id, e, inner, err)) on_inner(inner);
        return;
    }
}

static int64_t num_of(const cJSON* o, const char* k) {
    const cJSON* v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsNumber(v) ? int64_t(v->valuedouble) : -1;
}

void Client::on_inner(const Event& inner) {
    std::lock_guard<std::mutex> l(mu_);
    if (inner.kind != kMessages || inner.pubkey != server_hex_) return;
    std::string req = inner.tag_value("e");
    if (!pending_.count(req)) return;
    Json j = json_parse(inner.content);
    if (!j) return;
    if (json_str(j.get(), "method") != "notifications/progress") {
        if (cJSON_GetObjectItemCaseSensitive(j.get(), "id")) {
            replies_[req] = inner.content;
            cv_.notify_all();
        }
        return;
    }
    // CEP-22 oversized transfer: start, chunk..., end (or abort).
    const cJSON* p = cJSON_GetObjectItemCaseSensitive(j.get(), "params");
    const cJSON* f = cJSON_GetObjectItemCaseSensitive(p, "cvm");
    if (!cJSON_IsObject(f) || json_str(f, "type") != "oversized-transfer") return;
    std::string ft = json_str(f, "frameType");
    int64_t prog = num_of(p, "progress");
    auto fail = [&](const std::string& why) {
        xfers_.erase(req);
        Json e(cJSON_CreateObject());
        cJSON_AddStringToObject(e.get(), "jsonrpc", "2.0");
        cJSON_AddNumberToObject(e.get(), "id", 0);
        cJSON* er = cJSON_AddObjectToObject(e.get(), "error");
        cJSON_AddNumberToObject(er, "code", -32000);
        cJSON_AddStringToObject(er, "message", ("big reply failed: " + why).c_str());
        replies_[req] = json_print(e.get());
        cv_.notify_all();
    };
    if (ft == "start") {
        Xfer x;
        x.digest = json_str(f, "digest");
        double tb = json_num(f, "totalBytes", -1), tc = json_num(f, "totalChunks", -1);
        if (tb < 0 || tc < 1 || tc > 10000 || x.digest.compare(0, 7, "sha256:") != 0) return fail("bad start");
        if (size_t(tb) > max_reply_) return fail("too big for this device");
        x.total_bytes = size_t(tb);
        x.total_chunks = int64_t(tc);
        x.start = prog;
        xfers_[req] = std::move(x);
        return;
    }
    auto it = xfers_.find(req);
    if (it == xfers_.end()) return;
    Xfer& x = it->second;
    if (ft == "abort") return fail(json_str(f, "reason", "aborted"));
    if (ft == "chunk") {
        const cJSON* d = cJSON_GetObjectItemCaseSensitive(f, "data");
        if (!cJSON_IsString(d) || prog <= x.start || prog > x.start + x.total_chunks + 1) return fail("bad chunk");
        if (x.chunks.count(prog)) return;
        size_t n = std::strlen(d->valuestring);
        if (x.have + n > x.total_bytes) return fail("too many bytes");
        x.have += n;
        x.chunks[prog] = d->valuestring;
        return;
    }
    if (ft == "end") {
        if (int64_t(x.chunks.size()) != x.total_chunks) return fail("missing chunks");
        std::string all;
        all.reserve(x.total_bytes);
        for (auto& c : x.chunks) all += c.second;
        if (all.size() != x.total_bytes) return fail("wrong size");
        if ("sha256:" + to_hex(sha256(all)) != x.digest) return fail("digest mismatch");
        xfers_.erase(it);
        big_replies_++;
        replies_[req] = std::move(all);
        cv_.notify_all();
    }
}

bool Client::call(int who, const std::string& tool, cJSON* args, Json& result, std::string& err, int timeout_ms) {
    Json a(args ? args : cJSON_CreateObject());
    Event inner, out;
    std::string req;
    {
        std::lock_guard<std::mutex> l(mu_);
        if (!configured_) {
            err = "coordinator not set up";
            return false;
        }
        if (who < 0 || who >= int(ids_.size())) {
            err = "no such identity";
            return false;
        }
        int64_t n = next_id_++;
        Json rq(cJSON_CreateObject());
        cJSON_AddStringToObject(rq.get(), "jsonrpc", "2.0");
        cJSON_AddNumberToObject(rq.get(), "id", double(n));
        cJSON_AddStringToObject(rq.get(), "method", "tools/call");
        cJSON* p = cJSON_AddObjectToObject(rq.get(), "params");
        cJSON_AddStringToObject(p, "name", tool.c_str());
        cJSON_AddItemToObject(p, "arguments", a.release());
        cJSON* meta = cJSON_AddObjectToObject(p, "_meta");
        cJSON_AddNumberToObject(meta, "progressToken", double(n));
        inner.kind = kMessages;
        inner.created_at = platform_unix_time();
        inner.tags = {{"p", server_hex_}, {"support_oversized_transfer"}};
        inner.content = json_print(rq.get());
        if (!ids_[who].sign(inner)) {
            err = "could not sign (locked?)";
            return false;
        }
        if (encrypt_) {
            if (!wrap(inner, server_, kEphemeralGiftWrap, out, err)) return false;
        } else {
            out = inner;
        }
        if (out.to_json().size() > kMaxEventBytes) {
            err = "request too big";
            return false;
        }
        req = inner.id;
        pending_[req] = 1;
        pool_->publish(out);
    }
    std::string reply;
    {
        std::unique_lock<std::mutex> l(mu_);
        bool got = cv_.wait_for(l, std::chrono::milliseconds(timeout_ms),
                                [&] { return replies_.count(req) > 0 || !configured_; });
        pending_.erase(req);
        xfers_.erase(req);
        if (!got || !replies_.count(req)) {
            err = configured_ ? "coordinator did not answer" : "stopped";
            return false;
        }
        reply = std::move(replies_[req]);
        replies_.erase(req);
    }
    Json j = json_parse(reply);
    if (!j) {
        err = "bad reply";
        return false;
    }
    const cJSON* er = cJSON_GetObjectItemCaseSensitive(j.get(), "error");
    if (cJSON_IsObject(er)) {
        err = json_str(er, "message", "coordinator error");
        return false;
    }
    const cJSON* res = cJSON_GetObjectItemCaseSensitive(j.get(), "result");
    if (!cJSON_IsObject(res)) {
        err = "no result";
        return false;
    }
    std::string text;
    const cJSON* content = cJSON_GetObjectItemCaseSensitive(res, "content");
    if (cJSON_IsArray(content) && cJSON_GetArraySize(content) > 0)
        text = json_str(cJSON_GetArrayItem(content, 0), "text");
    if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(res, "isError"))) {
        err = text.empty() ? "coordinator error" : text;
        return false;
    }
    const cJSON* sc = cJSON_GetObjectItemCaseSensitive(res, "structuredContent");
    if (cJSON_IsObject(sc)) {
        result.reset(cJSON_Duplicate(sc, 1));
        return true;
    }
    result = json_parse(text);
    if (!result) {
        err = "reply has no data";
        return false;
    }
    return true;
}

}  // namespace cvm
}  // namespace t5
