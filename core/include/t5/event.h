// NIP-01 events: serialise, hash, sign, verify, (de)serialise JSON.
#pragma once
#include <string>
#include <vector>

#include "t5/bytes.h"
#include "t5/json.h"

namespace t5 {

using Tag = std::vector<std::string>;

struct Event {
    std::string id;      // hex
    std::string pubkey;  // hex x-only
    int64_t created_at = 0;
    int kind = 0;
    std::vector<Tag> tags;
    std::string content;
    std::string sig;  // hex

    // [0,pubkey,created_at,kind,tags,content]
    std::string serialize_for_id() const;
    Key32 compute_id() const;

    // Fills pubkey, id and sig. Sets created_at to now if zero.
    bool sign(const Key32& sk);
    // Checks id matches content and signature is valid.
    bool verify() const;

    std::string to_json() const;
    cJSON* to_cjson() const;
    static bool from_cjson(const cJSON* j, Event& out);
    static bool from_json(const std::string& s, Event& out);

    // First value of the first tag named `name`, or "".
    std::string tag_value(const std::string& name) const;
};

}  // namespace t5
