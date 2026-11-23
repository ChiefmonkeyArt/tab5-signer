#include "t5/cordn.h"

#include "t5/keys.h"
#include "t5/platform.h"

namespace t5 {
namespace cordn {

static int64_t inum(const cJSON* o, const char* k) {
    const cJSON* v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsNumber(v) ? int64_t(v->valuedouble) : 0;
}
static bool ibool(const cJSON* o, const char* k) { return cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, k)); }
static const cJSON* arr(const cJSON* o, const char* k) {
    const cJSON* v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsArray(v) ? v : nullptr;
}
static bool b64(const cJSON* o, const char* k, Bytes& out) {
    std::string s = json_str(o, k);
    return !s.empty() && base64_decode(s, out) && !out.empty();
}

bool Coordinator::configure(const std::string& server_hex, const std::vector<std::string>& relays,
                            const nip59::Identity& stable, std::string& err, const Secret32* ephemeral,
                            bool encrypt) {
    c_.stop();
    c_.clear_identities();
    Secret32 e;
    if (ephemeral) {
        e = *ephemeral;
    } else {
        do {
            platform_random(e.k.data(), 32);
        } while (!seckey_valid(e.k));
    }
    stable_ = c_.add_identity(stable);
    nip59::Identity ei = cvm::key_identity(e);
    eph_pub_ = ei.pub;
    eph_ = c_.add_identity(ei);
    return c_.configure(server_hex, relays, encrypt, err);
}

bool Coordinator::publish_key_package(const std::string& kp_ref, const Bytes& kp, bool& last_resort,
                                      std::string& err) {
    cJSON* a = cJSON_CreateObject();
    cJSON_AddStringToObject(a, "kp_ref", kp_ref.c_str());
    cJSON_AddStringToObject(a, "kp_64", base64_encode(kp).c_str());
    Json r;
    if (!c_.call(stable_, "kp_publish", a, r, err)) return false;
    last_resort = ibool(r.get(), "last_resort");
    return true;
}

bool Coordinator::remove_key_packages(const std::vector<std::string>& refs, std::string& err) {
    cJSON* a = cJSON_CreateObject();
    cJSON* l = cJSON_AddArrayToObject(a, "kp_refs");
    for (auto& s : refs) cJSON_AddItemToArray(l, cJSON_CreateString(s.c_str()));
    Json r;
    return c_.call(stable_, "kp_remove", a, r, err);
}

bool Coordinator::take_welcomes(const std::vector<std::pair<std::string, int64_t>>& consumed,
                                std::vector<Welcome>& out, std::string& err) {
    cJSON* a = cJSON_CreateObject();
    if (!consumed.empty()) {
        cJSON* l = cJSON_AddArrayToObject(a, "consumed");
        for (auto& c : consumed) {
            cJSON* o = cJSON_CreateObject();
            cJSON_AddStringToObject(o, "kp_ref", c.first.c_str());
            cJSON_AddNumberToObject(o, "at", double(c.second));
            cJSON_AddItemToArray(l, o);
        }
    }
    Json r;
    if (!c_.call(stable_, "welcome_take", a, r, err)) return false;
    out.clear();
    const cJSON* w;
    cJSON_ArrayForEach(w, arr(r.get(), "welcomes")) {
        Welcome x;
        x.kp_ref = json_str(w, "kp_ref");
        x.at = inum(w, "at");
        x.after = inum(w, "after");
        if (b64(w, "welcome_64", x.welcome)) out.push_back(std::move(x));
    }
    return true;
}

bool Coordinator::store_join_request(const std::string& gid, const std::string& kp_ref, std::string& err) {
    cJSON* a = cJSON_CreateObject();
    cJSON_AddStringToObject(a, "gid", gid.c_str());
    cJSON_AddStringToObject(a, "kp_ref", kp_ref.c_str());
    Json r;
    return c_.call(stable_, "join_request_store", a, r, err);
}

bool Coordinator::list_key_packages(std::vector<KeyPackageRef>& out, std::string& err) {
    Json r;
    if (!c_.call(eph_, "kp_list", nullptr, r, err)) return false;
    out.clear();
    const cJSON* k;
    cJSON_ArrayForEach(k, arr(r.get(), "keyPackages")) {
        KeyPackageRef x;
        x.pk = json_str(k, "pk");
        x.kp_ref = json_str(k, "kp_ref");
        x.last_resort = ibool(k, "last_resort");
        x.at = inum(k, "at");
        out.push_back(std::move(x));
    }
    return true;
}

bool Coordinator::take_key_package(const std::string& id, bool& found, KeyPackageRef& ref, Bytes& kp,
                                   std::string& err) {
    cJSON* a = cJSON_CreateObject();
    cJSON_AddStringToObject(a, "id", id.c_str());
    Json r;
    found = false;
    if (!c_.call(eph_, "kp_take", a, r, err)) return false;
    const cJSON* k = cJSON_GetObjectItemCaseSensitive(r.get(), "keyPackage");
    if (!cJSON_IsObject(k)) return true;
    ref.pk = json_str(k, "pk");
    ref.kp_ref = json_str(k, "kp_ref");
    ref.last_resort = ibool(k, "last_resort");
    ref.at = inum(k, "at");
    // The key package comes inside the owner's own signed kp_publish request,
    // so the coordinator cannot swap it.
    Event ev;
    if (!Event::from_cjson(cJSON_GetObjectItemCaseSensitive(k, "event"), ev) || !ev.verify() ||
        ev.pubkey != ref.pk) {
        err = "key package not signed by its owner";
        return false;
    }
    Json c = json_parse(ev.content);
    const cJSON* p = c ? cJSON_GetObjectItemCaseSensitive(c.get(), "params") : nullptr;
    const cJSON* args = cJSON_GetObjectItemCaseSensitive(p, "arguments");
    if (json_str(p, "name") != "kp_publish" || json_str(args, "kp_ref") != ref.kp_ref || !b64(args, "kp_64", kp)) {
        err = "key package does not match";
        return false;
    }
    found = true;
    return true;
}

bool Coordinator::store_welcome(const std::string& target_pk, const std::string& kp_ref, const Bytes& welcome,
                                int64_t after, std::string& err) {
    cJSON* a = cJSON_CreateObject();
    cJSON_AddStringToObject(a, "target_pk", target_pk.c_str());
    cJSON_AddStringToObject(a, "kp_ref", kp_ref.c_str());
    cJSON_AddStringToObject(a, "welcome_64", base64_encode(welcome).c_str());
    if (after > 0) cJSON_AddNumberToObject(a, "after", double(after));
    Json r;
    return c_.call(eph_, "welcome_store", a, r, err);
}

bool Coordinator::take_join_requests(const std::vector<std::string>& gids, std::vector<JoinRequest>& out,
                                     std::string& err) {
    cJSON* a = cJSON_CreateObject();
    cJSON* l = cJSON_AddArrayToObject(a, "groups");
    for (auto& g : gids) {
        cJSON* o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "gid", g.c_str());
        cJSON_AddItemToArray(l, o);
    }
    Json r;
    if (!c_.call(eph_, "join_request_take_many", a, r, err)) return false;
    out.clear();
    const cJSON* q;
    cJSON_ArrayForEach(q, arr(r.get(), "requests")) {
        JoinRequest x;
        x.pk = json_str(q, "pk");
        x.kp_ref = json_str(q, "kp_ref");
        x.gid = json_str(q, "gid");
        x.at = inum(q, "at");
        out.push_back(std::move(x));
    }
    return true;
}

bool Coordinator::post_message(const std::string& gid, const Bytes& msg, int64_t& cursor, std::string& err) {
    cJSON* a = cJSON_CreateObject();
    cJSON_AddStringToObject(a, "msg_64", base64_encode(msg).c_str());
    cJSON_AddStringToObject(a, "gid", gid.c_str());
    Json r;
    if (!c_.call(eph_, "msg_post", a, r, err)) return false;
    cursor = inum(r.get(), "cursor");
    return true;
}

bool Coordinator::fetch_messages(const std::vector<std::pair<std::string, int64_t>>& groups,
                                 std::vector<GroupMessage>& out, std::string& err) {
    cJSON* a = cJSON_CreateObject();
    cJSON* l = cJSON_AddArrayToObject(a, "groups");
    for (auto& g : groups) {
        cJSON* o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "gid", g.first.c_str());
        if (g.second > 0) cJSON_AddNumberToObject(o, "after", double(g.second));
        cJSON_AddItemToArray(l, o);
    }
    Json r;
    if (!c_.call(eph_, "msg_fetch_many", a, r, err)) return false;
    out.clear();
    const cJSON* m;
    cJSON_ArrayForEach(m, arr(r.get(), "messages")) {
        GroupMessage x;
        x.cursor = inum(m, "cursor");
        x.at = inum(m, "at");
        x.gid = json_str(m, "gid");
        if (b64(m, "msg_64", x.msg)) out.push_back(std::move(x));
    }
    return true;
}

}  // namespace cordn
}  // namespace t5
