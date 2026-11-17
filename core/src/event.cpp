#include "t5/event.h"

#include <cstdio>
#include <cstring>

#include "t5/crypto.h"
#include "t5/keys.h"
#include "t5/platform.h"

namespace t5 {

std::string json_escape(const std::string& s) {
    std::string o;
    o.reserve(s.size() + 2);
    o += '"';
    for (unsigned char c : s) {
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            case '\b': o += "\\b"; break;
            case '\f': o += "\\f"; break;
            default:
                if (c < 0x20) {
                    char b[8];
                    std::snprintf(b, sizeof b, "\\u%04x", c);
                    o += b;
                } else {
                    o += char(c);
                }
        }
    }
    o += '"';
    return o;
}

std::string Event::serialize_for_id() const {
    std::string s = "[0,";
    s += json_escape(pubkey);
    s += ',';
    s += std::to_string(created_at);
    s += ',';
    s += std::to_string(kind);
    s += ",[";
    for (size_t i = 0; i < tags.size(); i++) {
        if (i) s += ',';
        s += '[';
        for (size_t j = 0; j < tags[i].size(); j++) {
            if (j) s += ',';
            s += json_escape(tags[i][j]);
        }
        s += ']';
    }
    s += "],";
    s += json_escape(content);
    s += ']';
    return s;
}

Key32 Event::compute_id() const { return sha256(serialize_for_id()); }

bool Event::sign(const Key32& sk) {
    Key32 pub;
    if (!xonly_pubkey(sk, pub)) return false;
    pubkey = to_hex(pub);
    if (created_at == 0) created_at = platform_unix_time();
    Key32 h = compute_id();
    uint8_t s[64];
    if (!schnorr_sign(sk, h, s)) return false;
    id = to_hex(h);
    sig = to_hex(s, 64);
    return true;
}

bool Event::verify() const {
    Key32 pub, want;
    Bytes s;
    if (!from_hex32(pubkey, pub) || !from_hex32(id, want) || !from_hex(sig, s) || s.size() != 64) return false;
    Key32 h = compute_id();
    if (!ct_equal(h.data(), want.data(), 32)) return false;
    return schnorr_verify(pub, h, s.data());
}

cJSON* Event::to_cjson() const {
    cJSON* o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "id", id.c_str());
    cJSON_AddStringToObject(o, "pubkey", pubkey.c_str());
    cJSON_AddNumberToObject(o, "created_at", double(created_at));
    cJSON_AddNumberToObject(o, "kind", kind);
    cJSON* t = cJSON_AddArrayToObject(o, "tags");
    for (auto& tag : tags) {
        cJSON* a = cJSON_CreateArray();
        for (auto& v : tag) cJSON_AddItemToArray(a, cJSON_CreateString(v.c_str()));
        cJSON_AddItemToArray(t, a);
    }
    cJSON_AddStringToObject(o, "content", content.c_str());
    if (!sig.empty()) cJSON_AddStringToObject(o, "sig", sig.c_str());  // rumors (NIP-59) have none
    return o;
}

std::string Event::to_json() const {
    Json j(to_cjson());
    return json_print(j.get());
}

bool Event::from_cjson(const cJSON* j, Event& e) {
    if (!cJSON_IsObject(j)) return false;
    e = Event{};
    e.id = json_str(j, "id");
    e.pubkey = json_str(j, "pubkey");
    e.created_at = int64_t(json_num(j, "created_at"));
    e.kind = int(json_num(j, "kind", -1));
    e.content = json_str(j, "content");
    e.sig = json_str(j, "sig");
    const cJSON* tags = cJSON_GetObjectItemCaseSensitive(j, "tags");
    if (cJSON_IsArray(tags)) {
        const cJSON* t;
        cJSON_ArrayForEach(t, tags) {
            if (!cJSON_IsArray(t)) return false;
            Tag tag;
            const cJSON* v;
            cJSON_ArrayForEach(v, t) {
                if (!cJSON_IsString(v)) return false;
                tag.push_back(v->valuestring);
            }
            e.tags.push_back(std::move(tag));
        }
    }
    return e.kind >= 0;
}

bool Event::from_json(const std::string& s, Event& out) {
    Json j = json_parse(s);
    return j && from_cjson(j.get(), out);
}

std::string Event::tag_value(const std::string& name) const {
    for (auto& t : tags)
        if (t.size() >= 2 && t[0] == name) return t[1];
    return "";
}

}  // namespace t5
