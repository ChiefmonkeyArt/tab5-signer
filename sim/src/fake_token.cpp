// t5faketoken: get a test ecash token from a fake-sats test mint, for trying the till.
//
//   t5faketoken [https://testnut.cashu.space] [amount]
//
// testnut.cashu.space marks every invoice as paid, so no real sats are involved.
#include <cstdio>
#include <cstdlib>
#include <string>

#include "t5/cashu.h"
#include "t5/http.h"
#include "t5/json.h"
#include "t5/keys.h"
#include "t5/crypto.h"
#include "t5/platform.h"

using namespace t5;

static Json get(const std::string& url, const std::string& body) {
    HttpResponse r;
    std::string err;
    if (!http_request(url, body, r, err) || r.status != 200) {
        std::fprintf(stderr, "%s: %s %s\n", url.c_str(), err.c_str(), r.body.substr(0, 200).c_str());
        std::exit(1);
    }
    return json_parse(r.body);
}

int main(int argc, char** argv) {
    setenv("T5_QUIET", "1", 1);
    std::string mint = argc > 1 ? argv[1] : "https://testnut.cashu.space";
    uint64_t amount = argc > 2 ? std::strtoull(argv[2], nullptr, 10) : 2100;
    Json q = get(mint + "/v1/mint/quote/bolt11", "{\"amount\":" + std::to_string(amount) + ",\"unit\":\"sat\"}");
    std::string quote = json_str(q.get(), "quote");
    for (int i = 0; i < 20 && json_str(get(mint + "/v1/mint/quote/bolt11/" + quote, "").get(), "state") != "PAID"; i++)
        platform_sleep_ms(500);
    Json ks = get(mint + "/v1/keysets", "");
    std::string id;
    cJSON* k;
    cJSON_ArrayForEach(k, cJSON_GetObjectItem(ks.get(), "keysets")) if (json_str(k, "unit") == "sat" &&
                                                                         cJSON_IsTrue(cJSON_GetObjectItem(k, "active"))) id = json_str(k, "id");
    Json kj = get(mint + "/v1/keys/" + id, "");
    cJSON* keys = cJSON_GetObjectItem(cJSON_GetArrayItem(cJSON_GetObjectItem(kj.get(), "keysets"), 0), "keys");
    struct O { uint64_t a; std::string s; Key32 r; Bytes K; };
    std::vector<O> outs;
    std::string body = "{\"quote\":\"" + quote + "\",\"outputs\":[";
    for (uint64_t a : cashu::split_amount(amount)) {
        O o{a, to_hex(random_bytes(32)), generate_seckey().k, {}};
        from_hex(json_str(keys, std::to_string(a).c_str()), o.K);
        Bytes B;
        cashu::blind(reinterpret_cast<const uint8_t*>(o.s.data()), o.s.size(), o.r, B);
        if (!outs.empty()) body += ",";
        body += "{\"amount\":" + std::to_string(a) + ",\"id\":\"" + id + "\",\"B_\":\"" + to_hex(B) + "\"}";
        outs.push_back(o);
    }
    body += "]}";
    Json m = get(mint + "/v1/mint/bolt11", body);
    cashu::Token t;
    t.mint = mint;
    cJSON* sigs = cJSON_GetObjectItem(m.get(), "signatures");
    for (size_t i = 0; i < outs.size(); i++) {
        Bytes C_, C;
        from_hex(json_str(cJSON_GetArrayItem(sigs, int(i)), "C_"), C_);
        cashu::unblind(C_, outs[i].r, outs[i].K, C);
        t.proofs.push_back({outs[i].a, id, outs[i].s, to_hex(C)});
    }
    std::string tok;
    cashu::encode_token_v4(t, tok);
    std::printf("%s\n", tok.c_str());
}
