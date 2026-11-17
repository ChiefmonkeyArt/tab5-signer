// cJSON include shim plus a few RAII helpers.
#pragma once
#if __has_include(<cjson/cJSON.h>)
#include <cjson/cJSON.h>
#else
#include <cJSON.h>
#endif
#include <memory>
#include <string>

namespace t5 {

struct JsonDel {
    void operator()(cJSON* j) const { cJSON_Delete(j); }
};
using Json = std::unique_ptr<cJSON, JsonDel>;

inline Json json_parse(const std::string& s) { return Json(cJSON_ParseWithLength(s.data(), s.size())); }

inline std::string json_print(const cJSON* j) {
    char* p = cJSON_PrintUnformatted(j);
    std::string s = p ? p : "";
    cJSON_free(p);
    return s;
}

inline std::string json_str(const cJSON* obj, const char* key, const std::string& def = "") {
    const cJSON* v = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsString(v) && v->valuestring ? std::string(v->valuestring) : def;
}

inline double json_num(const cJSON* obj, const char* key, double def = 0) {
    const cJSON* v = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsNumber(v) ? v->valuedouble : def;
}

// Escapes a string exactly as NIP-01 requires for event id serialisation.
std::string json_escape(const std::string& s);

}  // namespace t5
