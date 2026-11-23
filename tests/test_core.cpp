// Core tests: official NIP-44 vectors, NIP-01 ids/signatures, NIP-19,
// the PIN vault, URI parsing and the signer's permission rules.
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>

#include "../sim/src/file_storage.h"
#include "t5/call.h"
#include "t5/json.h"
#include "t5/cashu.h"
#include "t5/bytes.h"
#include "t5/event.h"
#include "t5/keys.h"
#include "t5/kinds.h"
#include "t5/nip19.h"
#include "t5/nip44.h"
#include "t5/qr.h"
#include "t5/uri.h"
#include "t5/vault.h"
#include "t5/wireguard.h"
#include "t5/ws.h"

using namespace t5;

static int fails = 0, checks = 0;
#define CHECK(c)                                                       \
    do {                                                               \
        checks++;                                                      \
        if (!(c)) {                                                    \
            fails++;                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
        }                                                              \
    } while (0)

static Key32 k32(const std::string& h) {
    Key32 k{};
    from_hex32(h, k);
    return k;
}

static void test_nip44(const char* path) {
    std::ifstream f(path);
    std::stringstream ss;
    ss << f.rdbuf();
    Json root = json_parse(ss.str());
    CHECK(root != nullptr);
    if (!root) return;
    cJSON* v2 = cJSON_GetObjectItem(root.get(), "v2");
    cJSON* valid = cJSON_GetObjectItem(v2, "valid");
    cJSON* invalid = cJSON_GetObjectItem(v2, "invalid");
    cJSON* t;
    int n = 0;
    cJSON_ArrayForEach(t, cJSON_GetObjectItem(valid, "get_conversation_key")) {
        Key32 sk = k32(json_str(t, "sec1")), pub = k32(json_str(t, "pub2")), ck;
        CHECK(nip44::conversation_key(sk, pub, ck));
        CHECK(to_hex(ck) == json_str(t, "conversation_key"));
        n++;
    }
    cJSON_ArrayForEach(t, cJSON_GetObjectItem(valid, "calc_padded_len")) {
        CHECK(nip44::padded_len(size_t(cJSON_GetArrayItem(t, 0)->valuedouble)) ==
              size_t(cJSON_GetArrayItem(t, 1)->valuedouble));
        n++;
    }
    cJSON_ArrayForEach(t, cJSON_GetObjectItem(valid, "encrypt_decrypt")) {
        Key32 s1 = k32(json_str(t, "sec1")), s2 = k32(json_str(t, "sec2")), p2, ck, ck2, p1;
        xonly_pubkey(s2, p2);
        xonly_pubkey(s1, p1);
        CHECK(nip44::conversation_key(s1, p2, ck));
        CHECK(nip44::conversation_key(s2, p1, ck2));
        CHECK(to_hex(ck) == json_str(t, "conversation_key"));
        CHECK(ck == ck2);
        Key32 nonce = k32(json_str(t, "nonce"));
        std::string payload, pt;
        CHECK(nip44::encrypt(ck, json_str(t, "plaintext"), payload, nonce.data()));
        CHECK(payload == json_str(t, "payload"));
        CHECK(nip44::decrypt(ck, json_str(t, "payload"), pt));
        CHECK(pt == json_str(t, "plaintext"));
        n++;
    }
    cJSON_ArrayForEach(t, cJSON_GetObjectItem(invalid, "decrypt")) {
        Key32 ck = k32(json_str(t, "conversation_key"));
        std::string pt;
        CHECK(!nip44::decrypt(ck, json_str(t, "payload"), pt));
        n++;
    }
    cJSON_ArrayForEach(t, cJSON_GetObjectItem(invalid, "get_conversation_key")) {
        Key32 sk = k32(json_str(t, "sec1")), pub = k32(json_str(t, "pub2")), ck;
        CHECK(!nip44::conversation_key(sk, pub, ck) || !seckey_valid(sk));
        n++;
    }
    std::printf("nip44: %d official vectors\n", n);
}

static void test_nip04() {
    Secret32 a = generate_seckey(), b = generate_seckey();
    Key32 pa, pb;
    xonly_pubkey(a.k, pa);
    xonly_pubkey(b.k, pb);
    std::string c, p;
    CHECK(nip04::encrypt(a.k, pb, "hello from the stall", c));
    CHECK(nip04::looks_like(c));
    CHECK(nip04::decrypt(b.k, pa, c, p));
    CHECK(p == "hello from the stall");
}

static void test_event_and_nip19() {
    // BIP-340 test vector 0 (sk = 3).
    Key32 sk = k32("0000000000000000000000000000000000000000000000000000000000000003"), pub;
    CHECK(xonly_pubkey(sk, pub));
    CHECK(to_hex(pub) == "f9308a019258c31049344f85f89d5229b531c845836f99b08601f113bce036f9");

    // NIP-19 vectors from the spec.
    Key32 p2 = k32("7e7e9c42a91bfef19fa929e5fda1b72e0ebc1a4c1141673e2794234d86addf4e");
    CHECK(npub_encode(p2) == "npub10elfcs4fr0l0r8af98jlmgdh9c8tcxjvz9qkw038js35mp4dma8qzvjptg");
    Key32 s2 = k32("67dea2ed018072d675f5415ecfaed7d2597555e202d85b3d65ea4e58d2d92ffa");
    CHECK(nsec_encode(s2) == "nsec1vl029mgpspedva04g90vltkh6fvh240zqtv9k0t9af8935ke9laqsnlfe5");
    Key32 back;
    CHECK(nsec_decode("nsec1vl029mgpspedva04g90vltkh6fvh240zqtv9k0t9af8935ke9laqsnlfe5", back) && back == s2);
    CHECK(!npub_decode("npub10elfcs4fr0l0r8af98jlmgdh9c8tcxjvz9qkw038js35mp4dma8qzvjpth", back));

    Event e;
    e.kind = 1;
    e.created_at = 1700000000;
    e.content = "line\n\"quoted\" \\ tab\t \x01 caf\xC3\xA9";
    e.tags = {{"t", "cornwall"}, {"p", to_hex(p2)}};
    CHECK(e.sign(s2));
    CHECK(e.verify());
    Event round;
    CHECK(Event::from_json(e.to_json(), round));
    CHECK(round.verify());
    round.content += "x";
    CHECK(!round.verify());
    CHECK(e.serialize_for_id().find("\\u0001") != std::string::npos);
}

static void test_vault() {
    char tmpl[] = "/tmp/t5vaultXXXXXX";
    std::string dir = mkdtemp(tmpl);
    FileStorage st(dir + "/store");
    FileDeviceSecret dev(dir + "/device.key");
    Vault v(st, dev, 2000);
    std::string err;
    CHECK(!v.exists());
    CHECK(!v.create("1234", "", err));    // too short, also the LNbits default
    CHECK(!v.create("123456", "", err));  // sequential
    CHECK(!v.create("111111", "", err));  // repeated
    CHECK(v.create("", "nsec1vl029mgpspedva04g90vltkh6fvh240zqtv9k0t9af8935ke9laqsnlfe5", err) == false);
    CHECK(v.create("480715", "nsec1vl029mgpspedva04g90vltkh6fvh240zqtv9k0t9af8935ke9laqsnlfe5", err));

    // The nsec must not appear in storage in any readable form.
    Bytes blob;
    CHECK(st.get("vault.blob", blob));
    std::string raw(blob.begin(), blob.end());
    CHECK(raw.find("67dea2ed") == std::string::npos);
    CHECK(raw.find("nsec1") == std::string::npos);

    VaultSecrets s;
    int left = 0;
    CHECK(!v.unlock("000000", s, left, err) && left == 9);
    CHECK(v.unlock("480715", s, left, err));
    CHECK(to_hex(s.user_sk.k) == "67dea2ed018072d675f5415ecfaed7d2597555e202d85b3d65ea4e58d2d92ffa");
    CHECK(v.failed_attempts() == 0);

    // A different device secret (copied flash on another device) must fail.
    FileDeviceSecret other(dir + "/other.key");
    Vault v2(st, other, 2000);
    VaultSecrets s2;
    CHECK(!v2.unlock("480715", s2, left, err));
    CHECK(v.unlock("480715", s2, left, err));  // reset counter

    CHECK(v.change_pin("480715", "902614", err));
    CHECK(!v.unlock("480715", s, left, err));
    CHECK(v.unlock("902614", s, left, err));

    bool wiped = false;
    v.on_wiped = [&] { wiped = true; };
    for (int i = 0; i < Vault::kMaxAttempts; i++) v.unlock("000001", s, left, err);
    CHECK(wiped);
    CHECK(!v.exists());
    CHECK(!v.unlock("902614", s, left, err));
}

static void test_uri() {
    NostrConnectUri nc;
    std::string err;
    std::string u =
        "nostrconnect://83f3b2ae6aa368e8275397b9c26cf550101d63ebaab900d19dd4a4429f5ad8f5?relay=wss%3A%2F%2Frelay.damus.io"
        "&relay=wss://nos.lol&secret=0s8j2djs&perms=sign_event%3A1%2Cnip44_encrypt&name=Torii+Quest&url=https%3A%2F%2Ftorii.quest";
    CHECK(parse_nostrconnect(u, nc, err));
    CHECK(nc.relays.size() == 2 && nc.relays[0] == "wss://relay.damus.io");
    CHECK(nc.secret == "0s8j2djs");
    CHECK(nc.perms.size() == 2 && nc.perms[0] == "sign_event:1");
    CHECK(nc.name == "Torii Quest");
    CHECK(!parse_nostrconnect("nostrconnect://zz?relay=wss://x&secret=a", nc, err));
    NostrConnectUri bad;
    CHECK(!parse_nostrconnect(
        "nostrconnect://83f3b2ae6aa368e8275397b9c26cf550101d63ebaab900d19dd4a4429f5ad8f5?relay=ws://evil.example&secret=a",
        bad, err));  // plain ws to the internet is refused

    Url url;
    CHECK(Url::parse("wss://relay.example.com", url, err) && url.port == 443 && url.path == "/");
    CHECK(Url::parse("ws://127.0.0.1:7777/x", url, err) && url.port == 7777 && !url.tls);
    CHECK(Url::parse("ws://192.168.1.20:7777", url, err));
    CHECK(Url::parse("ws://[fd12::1]:7777", url, err));
    CHECK(!Url::parse("ws://relay.example.com", url, err));
    CHECK(!Url::parse("https://relay.example.com", url, err));

    CHECK(kind_label(1) == "Post (kind 1)");
    CHECK(kind_is_sensitive(0) && kind_is_sensitive(3) && !kind_is_sensitive(1));

    Bytes b;
    CHECK(base64_decode(base64_encode(reinterpret_cast<const uint8_t*>("abcd"), 4), b) && b.size() == 4);
}

#ifdef T5_TEST_QR
#include "lvgl/src/libs/qrcode/qrcodegen.h"
// Draws a QR code the way a camera might see it (scaled, on a grey page,
// optionally mirrored) and checks QrReader reads it back.
static void test_qr() {
    std::string uri =
        "nostrconnect://c63b6a3cd54b1736638086ee4c53d403c2a2706fc7bbd5f900ff9d9c0b15312c?relay=wss%3A%2F%2Frelay.nsec.app"
        "&secret=o3icq8p29o&name=Torii+Quest";
    std::vector<uint8_t> tmp(qrcodegen_BUFFER_LEN_MAX), qr(qrcodegen_BUFFER_LEN_MAX);
    CHECK(qrcodegen_encodeText(uri.c_str(), tmp.data(), qr.data(), qrcodegen_Ecc_MEDIUM, 1, 40, qrcodegen_Mask_AUTO, true));
    int n = qrcodegen_getSize(qr.data());
    for (int mirror = 0; mirror < 2; mirror++) {
        const int W = 640, H = 360, scale = 4, ox = 120, oy = 20;
        std::vector<uint8_t> img(W * H, 170);
        // RGB565 path: build a colour frame, then convert like the camera code
        std::vector<uint16_t> rgb(W * 2 * H * 2, 0xC618);
        for (int y = 0; y < (n + 8) * scale; y++)
            for (int x = 0; x < (n + 8) * scale; x++) {
                int mx = x / scale - 4, my = y / scale - 4;
                if (mirror) mx = n - 1 - mx;
                bool dark = mx >= 0 && my >= 0 && mx < n && my < n && qrcodegen_getModule(qr.data(), mx, my);
                uint16_t c = dark ? 0x2104 : 0xFFFF;
                for (int dy = 0; dy < 2; dy++)
                    for (int dx = 0; dx < 2; dx++) rgb[(size_t(oy + y) * 2 + dy) * W * 2 + (ox + x) * 2 + dx] = c;
            }
        rgb565_to_gray(rgb.data(), W * 2, H * 2, 2, img.data());
        QrReader r;
        auto got = r.decode(img.data(), W, H);
        CHECK(got.size() == 1 && got[0] == uri);
    }
}
#endif


static std::string unhex_str(const char* h) {
    Bytes b;
    from_hex(h, b);
    return std::string(b.begin(), b.end());
}

static void test_cashu() {
    using namespace cashu;
    const char* h2c[3][2] = {
        {"0000000000000000000000000000000000000000000000000000000000000000",
         "024cce997d3b518f739663b757deaec95bcd9473c30a14ac2fd04023a739d1a725"},
        {"0000000000000000000000000000000000000000000000000000000000000001",
         "022e7158e11c9506f1aa4248bf531298daa7febd6194f003edcd9b93ade6253acf"},
        {"0000000000000000000000000000000000000000000000000000000000000002",
         "026cdbe15362df59cd1dd3c9c11de8aedac2106eca69236ecd9fbe117af897be4f"}};
    for (auto& v : h2c) {
        Bytes m, Y;
        from_hex(v[0], m);
        CHECK(hash_to_curve(m.data(), m.size(), Y) && to_hex(Y) == v[1]);
    }
    const char* bl[2][3] = {
        {"d341ee4871f1f889041e63cf0d3823c713eea6aff01e80f1719f08f9e5be98f6",
         "99fce58439fc37412ab3468b73db0569322588f62fb3a49182d67e23d877824a",
         "033b1a9737a40cc3fd9b6af4b723632b76a67a36782596304612a6c2bfb5197e6d"},
        {"f1aaf16c2239746f369572c0784d9dd3d032d952c2d992175873fb58fae31a60",
         "f78476ea7cc9ade20f9e05e58a804cf19533f03ea805ece5fee88c8e2874ba50",
         "029bdf2d716ee366eddf599ba252786c1033f47e230248a4612a5670ab931f1763"}};
    for (auto& v : bl) {
        Bytes B_;
        CHECK(blind(unhex_str(v[0]), k32(v[1]), B_) && to_hex(B_) == v[2]);
    }
    // Unblinding with a mint key k = 1: C_ = B_, K = G, so C = B_ - rG = Y.
    {
        Key32 r = k32("99fce58439fc37412ab3468b73db0569322588f62fb3a49182d67e23d877824a");
        std::string x = unhex_str("d341ee4871f1f889041e63cf0d3823c713eea6aff01e80f1719f08f9e5be98f6");
        Bytes B_, C, Y, G;
        from_hex("0279be667ef9dcbbac55a06295ce870b07029bfcdb2dce28d959f2815b16f81798", G);
        blind(x, r, B_);
        hash_to_curve(reinterpret_cast<const uint8_t*>(x.data()), x.size(), Y);
        CHECK(unblind(B_, r, G, C) && C == Y);
    }
    Token t;
    std::string err;
    CHECK(decode_token("cashuAeyJ0b2tlbiI6W3sibWludCI6Imh0dHBzOi8vODMzMy5zcGFjZTozMzM4IiwicHJvb2ZzIjpbeyJhbW91bnQiOjIsImlkIjoiMDA5YTFmMjkzMjUzZTQxZSIsInNlY3JldCI6IjQwNzkxNWJjMjEyYmU2MWE3N2UzZTZkMmFlYjRjNzI3OTgwYmRhNTFjZDA2YTZhZmMyOWUyODYxNzY4YTc4MzciLCJDIjoiMDJiYzkwOTc5OTdkODFhZmIyY2M3MzQ2YjVlNDM0NWE5MzQ2YmQyYTUwNmViNzk1ODU5OGE3MmYwY2Y4NTE2M2VhIn0seyJhbW91bnQiOjgsImlkIjoiMDA5YTFmMjkzMjUzZTQxZSIsInNlY3JldCI6ImZlMTUxMDkzMTRlNjFkNzc1NmIwZjhlZTBmMjNhNjI0YWNhYTNmNGUwNDJmNjE0MzNjNzI4YzcwNTdiOTMxYmUiLCJDIjoiMDI5ZThlNTA1MGI4OTBhN2Q2YzA5NjhkYjE2YmMxZDVkNWZhMDQwZWExZGUyODRmNmVjNjlkNjEyOTlmNjcxMDU5In1dfV0sInVuaXQiOiJzYXQiLCJtZW1vIjoiVGhhbmsgeW91LiJ9", t, err) && t.mint == "https://8333.space:3338" && t.total() == 10 &&
          t.memo == "Thank you." && t.proofs[1].C == "029e8e5050b890a7d6c0968db16bc1d5d5fa040ea1de284f6ec69d61299f671059");
    CHECK(!decode_token("casshuA" + std::string("cashuAeyJ0b2tlbiI6W3sibWludCI6Imh0dHBzOi8vODMzMy5zcGFjZTozMzM4IiwicHJvb2ZzIjpbeyJhbW91bnQiOjIsImlkIjoiMDA5YTFmMjkzMjUzZTQxZSIsInNlY3JldCI6IjQwNzkxNWJjMjEyYmU2MWE3N2UzZTZkMmFlYjRjNzI3OTgwYmRhNTFjZDA2YTZhZmMyOWUyODYxNzY4YTc4MzciLCJDIjoiMDJiYzkwOTc5OTdkODFhZmIyY2M3MzQ2YjVlNDM0NWE5MzQ2YmQyYTUwNmViNzk1ODU5OGE3MmYwY2Y4NTE2M2VhIn0seyJhbW91bnQiOjgsImlkIjoiMDA5YTFmMjkzMjUzZTQxZSIsInNlY3JldCI6ImZlMTUxMDkzMTRlNjFkNzc1NmIwZjhlZTBmMjNhNjI0YWNhYTNmNGUwNDJmNjE0MzNjNzI4YzcwNTdiOTMxYmUiLCJDIjoiMDI5ZThlNTA1MGI4OTBhN2Q2YzA5NjhkYjE2YmMxZDVkNWZhMDQwZWExZGUyODRmNmVjNjlkNjEyOTlmNjcxMDU5In1dfV0sInVuaXQiOiJzYXQiLCJtZW1vIjoiVGhhbmsgeW91LiJ9").substr(6), t, err));
    CHECK(decode_token("cashu:cashuBpGF0gaJhaUgArSaMTR9YJmFwgaNhYQFhc3hAOWE2ZGJiODQ3YmQyMzJiYTc2ZGIwZGYxOTcyMTZiMjlkM2I4Y2MxNDU1M2NkMjc4MjdmYzFjYzk0MmZlZGI0ZWFjWCEDhhhUP_trhpXfStS6vN6So0qWvc2X3O4NfM-Y1HISZ5JhZGlUaGFuayB5b3VhbXVodHRwOi8vbG9jYWxob3N0OjMzMzhhdWNzYXQ=", t, err) && t.mint == "http://localhost:3338" && t.total() == 1 &&
          t.proofs[0].id == "00ad268c4d1f5826" && t.memo == "Thank you");
    std::string enc = encode_token(t), want = "cashuBpGF0gaJhaUgArSaMTR9YJmFwgaNhYQFhc3hAOWE2ZGJiODQ3YmQyMzJiYTc2ZGIwZGYxOTcyMTZiMjlkM2I4Y2MxNDU1M2NkMjc4MjdmYzFjYzk0MmZlZGI0ZWFjWCEDhhhUP_trhpXfStS6vN6So0qWvc2X3O4NfM-Y1HISZ5JhZGlUaGFuayB5b3VhbXVodHRwOi8vbG9jYWxob3N0OjMzMzhhdWNzYXQ=";
    while (want.back() == '=') want.pop_back();
    CHECK(enc == want);
    CHECK(decode_token("cashuBo2F0gqJhaUgA_9SLj17PgGFwgaNhYQFhc3hAYWNjMTI0MzVlN2I4NDg0YzNjZjE4NTAxNDkyMThhZjkwZjcxNmE1MmJmNGE1ZWQzNDdlNDhlY2MxM2Y3NzM4OGFjWCECRFODGd5IXVW-07KaZCvuWHk3WrnnpiDhHki6SCQh88-iYWlIAK0mjE0fWCZhcIKjYWECYXN4QDEzMjNkM2Q0NzA3YTU4YWQyZTIzYWRhNGU5ZjFmNDlmNWE1YjRhYzdiNzA4ZWIwZDYxZjczOGY0ODMwN2U4ZWVhY1ghAjRWqhENhLSsdHrr2Cw7AFrKUL9Ffr1XN6RBT6w659lNo2FhAWFzeEA1NmJjYmNiYjdjYzY0MDZiM2ZhNWQ1N2QyMTc0ZjRlZmY4YjQ0MDJiMTc2OTI2ZDNhNTdkM2MzZGNiYjU5ZDU3YWNYIQJzEpxXGeWZN5qXSmJjY8MzxWyvwObQGr5G1YCCgHicY2FtdWh0dHA6Ly9sb2NhbGhvc3Q6MzMzOGF1Y3NhdA", t, err) && t.total() == 4 && t.proofs.size() == 3 && t.proofs[0].id == "00ffd48b8f5ecf80");
    Token t2;
    CHECK(decode_token(encode_token(t), t2, err) && t2.total() == 4 && t2.proofs[2].secret == t.proofs[2].secret);
    auto sp = split_amount(13);
    CHECK(sp.size() == 3 && sp[0] == 8 && sp[1] == 4 && sp[2] == 1);
    CHECK(normalize_mint_url("HTTPS://Mint.Example/Bitcoin/") == "https://mint.example/Bitcoin");
    PendingSwap ps, ps2;
    ps.mint = "https://m";
    ps.keyset_id = "00ad";
    ps.inputs = t.proofs;
    ps.outputs.push_back({8, "aa", "bb", "cc"});
    CHECK(PendingSwap::from_json(ps.to_json(), ps2) && ps2.inputs.size() == 3 && ps2.outputs[0].B_ == "cc");
}

static void test_wireguard() {
    // RFC 7748 section 6.1: Alice's key pair.
    Bytes sk;
    from_hex("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a", sk);
    Bytes pk;
    from_hex("8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a", pk);
    CHECK(wg_public_key(base64_encode(sk)) == base64_encode(pk));
    std::string k1 = wg_new_private_key(), k2 = wg_new_private_key();
    CHECK(k1 != k2 && wg_key_ok(k1) && wg_key_ok(wg_public_key(k1)));
    CHECK(!wg_key_ok("abc") && wg_public_key("nope").empty());

    std::string peer = base64_encode(pk);
    std::string conf = "# phone export\n[Interface]\nPrivateKey = " + k1 +
                       "\nAddress = 10.8.0.2/32, fd00::2/128\nDNS = fd00::1, 10.8.0.1\n\n[Peer]\n"
                       "PublicKey = " + peer + "\nEndpoint = torii.example:51999\n"
                       "AllowedIPs = 10.8.0.0/24, 192.168.1.0/24, ::/0\nPersistentKeepalive = 15\n";
    WgConfig c;
    std::string err;
    CHECK(wg_parse(conf, c, err) && wg_valid(c, err));
    CHECK(c.address == "10.8.0.2/32" && c.dns == "10.8.0.1" && c.host == "torii.example" && c.port == 51999);
    CHECK(c.allowed_ips.size() == 2 && c.keepalive == 15 && !wg_full_tunnel(c));
    std::string ip, mask;
    CHECK(wg_interface(c, ip, mask) && ip == "10.8.0.2" && mask == "255.255.255.0");
    auto un = wg_unrouted(c);
    CHECK(un.size() == 1 && un[0] == "192.168.1.0/24");

    WgConfig f;
    CHECK(wg_parse("[Interface]\nAddress=10.9.0.5/24\n[Peer]\nPublicKey=" + peer +
                       "\nEndpoint=[2001:db8::1]:51820\nAllowedIPs=0.0.0.0/0\n",
                   f, err));
    CHECK(f.private_key.empty() && f.host == "2001:db8::1" && f.port == 51820 && f.keepalive == 25);
    CHECK(wg_full_tunnel(f) && wg_unrouted(f).empty() && !wg_valid(f, err));
    CHECK(wg_interface(f, ip, mask) && mask == "255.255.255.0");
    f.private_key = k2;
    CHECK(wg_valid(f, err));
    WgConfig d;  // no AllowedIPs means everything
    CHECK(wg_parse("[Interface]\nAddress=10.1.1.1\n[Peer]\nPublicKey=" + peer + "\nEndpoint=1.2.3.4\n", d, err) &&
          wg_full_tunnel(d));

    CHECK(!wg_parse("hello", c, err));
    CHECK(!wg_parse("[Interface]\n[Peer]\nEndpoint=a:1\n[Peer]\n", c, err) && err.find("one") != std::string::npos);
    CHECK(!wg_parse("[Interface]\n[Peer]\nPublicKey=x\n", c, err));
    WgConfig bad = f;
    bad.allowed_ips = {"10.0.0.0/33"};
    CHECK(!wg_valid(bad, err));
    bad = f;
    bad.dns = "fd00::1";
    CHECK(!wg_valid(bad, err));

    Key32 key = k32("0101010101010101010101010101010101010101010101010101010101010101");
    Key32 other = k32("0202020202020202020202020202020202020202020202020202020202020202");
    std::string blob;
    f.block_if_down = true;
    f.enabled = false;
    CHECK(wg_seal(key, f, blob) && blob.find(k2) == std::string::npos);
    WgConfig g;
    CHECK(wg_open(key, blob, g) && g.private_key == k2 && g.host == f.host && g.allowed_ips == f.allowed_ips &&
          g.block_if_down && !g.enabled && g.keepalive == 25);
    CHECK(!wg_open(other, blob, g));
    blob[60] = blob[60] == '0' ? '1' : '0';
    CHECK(!wg_open(key, blob, g));
}

// ------------------------------------------------------------ calls

static bool wait_for(std::function<bool()> f, int ms = 2000) {
    for (int i = 0; i < ms; i++) {
        if (f()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return f();
}

static const char* kOfferSdp =
    "v=0\r\no=- 1 2 IN IP4 127.0.0.1\r\ns=-\r\nt=0 0\r\na=group:BUNDLE 0 1\r\n"
    "m=audio 9 UDP/TLS/RTP/SAVPF 111 8 0\r\nc=IN IP4 0.0.0.0\r\na=mid:0\r\na=rtpmap:111 opus/48000/2\r\n"
    "a=rtpmap:8 PCMA/8000\r\na=sendrecv\r\n"
    "m=video 9 UDP/TLS/RTP/SAVPF 96\r\nc=IN IP4 0.0.0.0\r\na=mid:1\r\na=rtpmap:96 VP8/90000\r\n";

// What the state machine sees of the media: the test drives the hooks.
struct FakeCtl {
    std::mutex mu;
    int made = 0, stopped = 0;
    std::string remote;
    std::vector<std::string> cands;
    CallMedia::Hooks hooks;
    bool fail_start = false;
};

struct FakeMedia : CallMedia {
    std::shared_ptr<FakeCtl> c;
    explicit FakeMedia(std::shared_ptr<FakeCtl> ctl) : c(std::move(ctl)) {}
    bool start(bool offerer, const CallSettings&, Hooks h, std::string& err) override {
        {
            std::lock_guard<std::mutex> l(c->mu);
            c->hooks = h;
            if (c->fail_start) {
                err = "no audio";
                return false;
            }
        }
        if (offerer && h.local_sdp) h.local_sdp(kOfferSdp);
        return true;
    }
    void set_remote(const std::string& sdp, bool is_offer) override {
        Hooks h;
        {
            std::lock_guard<std::mutex> l(c->mu);
            c->remote = sdp;
            h = c->hooks;
        }
        if (is_offer && h.local_sdp) h.local_sdp("v=0\r\nm=audio 9 UDP/TLS/RTP/SAVPF 8\r\n");
    }
    void add_candidate(const std::string& cand) override {
        std::lock_guard<std::mutex> l(c->mu);
        c->cands.push_back(cand);
    }
    void set_muted(bool) override {}
    void set_speaker(bool) override {}
    void stop() override {
        std::lock_guard<std::mutex> l(c->mu);
        c->stopped++;
    }
    void counts(uint32_t& s, uint32_t& g) const override { s = g = 7; }
};

// Two phones joined by a fake messenger.
struct Phone {
    Key32 sk{}, pk{};
    std::string hex;
    std::shared_ptr<FakeCtl> ctl = std::make_shared<FakeCtl>();
    std::mutex mu;
    std::vector<Event> outbox;  // rumors sent
    std::vector<int> kinds;
    std::set<std::string> contacts;
    std::unique_ptr<Calls> calls;
    std::atomic<uint64_t> ms{1000};
    std::atomic<int64_t> now{1700000000};
    explicit Phone(uint8_t seed) {
        sk.fill(seed);
        xonly_pubkey(sk, pk);
        hex = to_hex(pk);
        auto ctl_ = ctl;
        calls.reset(new Calls(
            pk,
            [this](const std::string& to, const Event& r, int wk, std::string&) {
                std::lock_guard<std::mutex> l(mu);
                outbox.push_back(r);
                kinds.push_back(wk);
                (void)to;
                return true;
            },
            [ctl_] {
                {
                    std::lock_guard<std::mutex> l(ctl_->mu);
                    ctl_->made++;
                }
                return std::unique_ptr<CallMedia>(new FakeMedia(ctl_));
            },
            [this](const std::string& p) { return contacts.count(p) > 0; }));
        calls->set_clock([this] { return ms.load(); }, [this] { return now.load(); });
    }
    size_t sent() {
        std::lock_guard<std::mutex> l(mu);
        return outbox.size();
    }
    Event last() {
        std::lock_guard<std::mutex> l(mu);
        return outbox.back();
    }
    // Hands every new rumor to `to`.
    size_t pumped = 0;
    void pump(Phone& to) {
        std::vector<Event> evs;
        {
            std::lock_guard<std::mutex> l(mu);
            evs.assign(outbox.begin() + pumped, outbox.end());
            pumped = outbox.size();
        }
        for (auto& e : evs) to.calls->on_rumor(e);
    }
};

static void test_calls() {
    // G.711 A-law: reference values and every code round-trips.
    CHECK(alaw_encode(0) == 0xD5);
    CHECK(alaw_decode(0xD5) == 8 && alaw_decode(0x55) == -8);
    CHECK(alaw_encode(32767) == 0xAA && alaw_encode(-32768) == 0x2A);
    CHECK(alaw_decode(0xAA) == 32256 && alaw_decode(0x2A) == -32256);
    bool rt = true;
    for (int a = 0; a < 256; a++) rt &= alaw_encode(alaw_decode(uint8_t(a))) == a;
    CHECK(rt);
    CHECK(alaw_encode(1000) == alaw_encode(1001));

    // Signals look exactly like 0xchat's.
    Key32 me = k32("79be667ef9dcbbac55a06295ce870b07029bfcdb2dce28d959f2815b16f81798");
    std::string them = std::string(64, 'a');
    CallSignal s;
    s.type = SignalType::Offer;
    s.to = them;
    s.session_id = to_hex(me) + "-" + them;
    s.sdp = kOfferSdp;
    s.media = "audio";
    s.at = 1700000000;
    Event r = signal_rumor(me, s);
    CHECK(r.kind == 25050 && r.sig.empty() && r.id == to_hex(r.compute_id()));
    CHECK(r.tags.size() == 3 && r.tags[0] == Tag({"type", "offer"}) && r.tags[1] == Tag({"p", them}) &&
          r.tags[2] == Tag({"e", ""}));
    Json c = json_parse(r.content);
    CHECK(c && json_str(cJSON_GetObjectItem(c.get(), "description"), "type") == "offer" &&
          json_str(c.get(), "media") == "audio" && json_str(c.get(), "session_id") == s.session_id);
    CallSignal back;
    CHECK(parse_signal(r, them, back) && back.type == SignalType::Offer && back.sdp == kOfferSdp &&
          back.offer_id == r.id && back.from == to_hex(me) && back.session_id == s.session_id);
    CHECK(!parse_signal(r, std::string(64, 'b'), back));  // not for us
    CHECK(signal_wrap_kind(SignalType::Offer) == 25050 && signal_wrap_kind(SignalType::Answer) == 25051);

    // A candidate and a hang-up written by hand the way 0xchat writes them.
    Event oc;
    oc.pubkey = them;
    oc.created_at = 1700000001;
    oc.kind = 25050;
    oc.tags = {{"type", "candidate"}, {"p", to_hex(me)}, {"e", r.id}};
    oc.content =
        "{\"candidate\":{\"sdpMLineIndex\":0,\"sdpMid\":\"0\",\"candidate\":\"candidate:1 1 udp 2122260223 "
        "192.168.1.5 50000 typ host\"},\"session_id\":\"x-y\"}";
    oc.id = to_hex(oc.compute_id());
    CHECK(parse_signal(oc, to_hex(me), back) && back.type == SignalType::Candidate && back.offer_id == r.id &&
          back.sdp_mid == "0" && back.candidate.find("typ host") != std::string::npos && back.session_id == "x-y");
    oc.tags[0][1] = "disconnect";
    oc.content = "{\"session_id\":\"x-y\",\"reason\":\"inCalling\"}";
    CHECK(parse_signal(oc, to_hex(me), back) && back.reason == hangup::kBusy);
    oc.tags.push_back({"h", "group"});
    CHECK(!parse_signal(oc, to_hex(me), back));  // group calls aren't supported
    oc.tags.pop_back();
    oc.content = "{\"reason\":\"hangUp\"}";
    CHECK(!parse_signal(oc, to_hex(me), back));  // needs a session

    // Settings and server addresses.
    CallSettings cs;
    cs.anyone = true;
    cs.relay_only = true;
    cs.ice = {{"turn:vps.example.org:3478", "t5", "pw"}, {"stun:vps.example.org", "", ""}};
    CallSettings cs2;
    CHECK(parse_call_settings(call_settings_json(cs), cs2) && cs2.anyone && cs2.relay_only && cs2.enabled &&
          cs2.ice.size() == 2 && cs2.ice[0].pass == "pw" && cs2.ice[1].url == "stun:vps.example.org");
    std::string blob;
    Key32 sk = k32("0000000000000000000000000000000000000000000000000000000000000003");
    CHECK(call_settings_seal(sk, cs, blob) && blob.find("pw") == std::string::npos);
    CHECK(call_settings_open(sk, blob, cs2) && cs2.ice[0].pass == "pw");
    sk[0] ^= 1;
    CHECK(!call_settings_open(sk, blob, cs2));
    std::string e;
    CHECK(ice_url_valid("turn:1.2.3.4:3478", e) && ice_url_valid("stun:host", e) &&
          ice_url_valid("turn:host:3478?transport=udp", e));
    CHECK(!ice_url_valid("turns:host:5349", e) && e.find("TLS") != std::string::npos);
    CHECK(!ice_url_valid("turn:host:3478?transport=tcp", e) && !ice_url_valid("http://x", e) &&
          !ice_url_valid("turn:", e) && !ice_url_valid("turn:host:99999", e) && !ice_url_valid("turn:a b", e));

    // SDP: answer in the offer's shape, video refused, audio accepted.
    std::string libpeer_answer =
        "v=0\r\no=- 1 1 IN IP4 0.0.0.0\r\ns=-\r\nt=0 0\r\na=group:BUNDLE 2\r\na=ice-ufrag:abcd\r\n"
        "a=ice-pwd:0123456789abcdefghijkl\r\na=fingerprint:sha-256 AA:BB\r\na=setup:passive\r\n"
        "m=audio 9 UDP/TLS/RTP/SAVPF 8\r\nc=IN IP4 0.0.0.0\r\na=rtpmap:8 PCMA/8000\r\na=mid:2\r\na=sendrecv\r\n"
        "a=candidate:1 1 UDP 2 10.0.0.2 4000 typ host\r\n";
    std::string fit = sdp_fit_answer(libpeer_answer, kOfferSdp);
    size_t ma = fit.find("m=audio"), mv = fit.find("m=video 0 ");
    CHECK(ma != std::string::npos && mv != std::string::npos && ma < mv);
    CHECK(fit.find("a=group:BUNDLE 0\r\n") != std::string::npos && fit.find("a=mid:2") == std::string::npos);
    CHECK(fit.find("a=group:BUNDLE") == fit.rfind("a=group:BUNDLE"));  // only one BUNDLE line
    CHECK(fit.find("a=rtpmap:96 ", mv) != std::string::npos);           // refused section keeps a codec
    CHECK(fit.find("a=mid:0", ma) < mv && fit.find("a=mid:1", mv) != std::string::npos);
    CHECK(fit.find("a=ice-ufrag:abcd", ma) < mv && fit.find("a=candidate:1", ma) < mv);
    CHECK(sdp_audio_mid(kOfferSdp) == "0" && sdp_has_pcma(kOfferSdp));
    CHECK(!sdp_has_pcma("v=0\r\nm=audio 9 RTP/SAVPF 111\r\na=rtpmap:111 opus/48000/2\r\n"));
    CHECK(sdp_has_pcma("v=0\r\nm=audio 9 RTP/SAVPF 0 8\r\n"));
    std::string ro = sdp_relay_only(
        "a=candidate:1 1 UDP 2 10.0.0.2 4000 typ host\r\na=candidate:2 1 UDP 1 5.6.7.8 50000 typ relay raddr "
        "0.0.0.0 rport 0\r\n");
    CHECK(ro.find("typ host") == std::string::npos && ro.find("typ relay") != std::string::npos);

    // The state machine, two phones.
    {
        Phone a(1), b(2);
        b.contacts.insert(a.hex);
        std::string err;
        CHECK(a.calls->call(b.hex, err) && a.calls->info().state == CallState::Calling);
        CHECK(wait_for([&] { return a.sent() == 1; }));
        Event offer = a.last();
        CHECK(offer.tag_value("type") == "offer" && offer.tag_value("e").empty());
        a.pump(b);
        CHECK(b.calls->info().state == CallState::Ringing && b.calls->info().peer == a.hex && !b.calls->info().outgoing);
        CHECK(!b.calls->call(a.hex, err));  // busy
        CHECK(b.calls->answer(err) && b.calls->info().state == CallState::Connecting);
        CHECK(wait_for([&] { return b.sent() == 1; }));
        Event ans = b.last();
        CHECK(ans.tag_value("type") == "answer" && ans.tag_value("e") == offer.id);
        {
            std::lock_guard<std::mutex> l(b.ctl->mu);
            CHECK(b.ctl->remote == kOfferSdp);
        }
        b.pump(a);
        CHECK(a.calls->info().state == CallState::Connecting);
        CHECK(wait_for([&] {
            std::lock_guard<std::mutex> l(a.ctl->mu);
            return !a.ctl->remote.empty();
        }));
        // A late candidate goes straight to the media.
        CallSignal cand;
        cand.type = SignalType::Candidate;
        cand.to = a.hex;
        cand.session_id = a.hex + "-" + b.hex;
        cand.offer_id = offer.id;
        cand.candidate = "candidate:9 1 udp 1 1.2.3.4 5 typ srflx";
        cand.at = a.now;
        a.calls->on_rumor(signal_rumor(b.pk, cand));
        CHECK(wait_for([&] {
            std::lock_guard<std::mutex> l(a.ctl->mu);
            return a.ctl->cands.size() == 1;
        }));
        // Audio up on both.
        CallMedia::Hooks ha, hb;
        {
            std::lock_guard<std::mutex> l(a.ctl->mu);
            ha = a.ctl->hooks;
        }
        {
            std::lock_guard<std::mutex> l(b.ctl->mu);
            hb = b.ctl->hooks;
        }
        ha.state(MediaState::Connected);
        hb.state(MediaState::Connected);
        CHECK(a.calls->info().state == CallState::Active && b.calls->info().state == CallState::Active);
        a.calls->hang_up();
        CHECK(a.calls->info().state == CallState::Ended && a.calls->info().end_text == "Call ended");
        CHECK(wait_for([&] { return a.sent() == 2; }));
        CHECK(a.last().tag_value("type") == "disconnect" && a.last().content.find("hangUp") != std::string::npos);
        a.pump(b);
        CHECK(b.calls->info().state == CallState::Ended);
        CHECK(wait_for([&] {
            std::lock_guard<std::mutex> l(a.ctl->mu);
            return a.ctl->stopped == 1;
        }));
        a.ms += 5000;
        a.calls->tick();
        CHECK(a.calls->info().state == CallState::Idle);
        // A late hook from the finished call changes nothing.
        ha.state(MediaState::Failed);
        CHECK(a.calls->info().state == CallState::Idle);
    }
    {
        // Strangers are ignored without a word unless "anyone" is on.
        Phone a(3), b(4);
        std::string err;
        CHECK(a.calls->call(b.hex, err));
        CHECK(wait_for([&] { return a.sent() == 1; }));
        a.pump(b);
        CHECK(b.calls->info().state == CallState::Idle && b.sent() == 0);
        CallSettings any;
        any.anyone = true;
        b.calls->set_settings(any);
        a.pumped = 0;
        a.pump(b);
        CHECK(b.calls->info().state == CallState::Ringing);
        // A second caller hears "busy".
        Phone c(5);
        CHECK(c.calls->call(b.hex, err));
        CHECK(wait_for([&] { return c.sent() == 1; }));
        c.pump(b);
        CHECK(wait_for([&] { return b.sent() == 1; }));
        CHECK(b.last().content.find("inCalling") != std::string::npos && b.last().tag_value("p") == c.hex);
        b.pump(c);  // only the busy message so far
        CHECK(c.calls->info().state == CallState::Ended && c.calls->info().end_text == "They're on another call");
        // Nobody answers: the caller gives up after a minute, the callee sees a missed call.
        a.ms += 61000;
        a.calls->tick();
        CHECK(a.calls->info().state == CallState::Ended && a.calls->info().end_text == "No answer");
        CHECK(wait_for([&] { return a.sent() == 2; }));
        CHECK(a.last().content.find("\"timeout\"") != std::string::npos);
        a.pump(b);
        CHECK(b.calls->info().state == CallState::Ended && b.calls->info().end_text == "Missed call");
    }
    {
        // Old signals are dropped; declining sends "reject"; calls can be turned off.
        Phone a(6), b(7);
        b.contacts.insert(a.hex);
        std::string err;
        CHECK(a.calls->call(b.hex, err));
        CHECK(wait_for([&] { return a.sent() == 1; }));
        a.pump(b);
        CHECK(b.calls->info().state == CallState::Ringing);
        b.calls->decline();
        CHECK(b.calls->info().end_text == "Declined");
        CHECK(wait_for([&] { return b.sent() == 1; }));
        CHECK(b.last().content.find("\"reject\"") != std::string::npos);
        b.pump(a);
        CHECK(a.calls->info().state == CallState::Ended && a.calls->info().end_text == "They declined");
        Event old = a.last();
        // An offer from three minutes ago doesn't ring.
        b.ms += 10000;
        b.calls->tick();
        CallSignal o;
        o.type = SignalType::Offer;
        o.to = b.hex;
        o.session_id = "s";
        o.sdp = kOfferSdp;
        o.at = b.now - 180;
        b.calls->on_rumor(signal_rumor(a.pk, o));
        CHECK(b.calls->info().state == CallState::Idle);
        CallSettings off;
        off.enabled = false;
        b.calls->set_settings(off);
        o.at = b.now;
        b.calls->on_rumor(signal_rumor(a.pk, o));
        CHECK(b.calls->info().state == CallState::Idle && b.sent() == 1);
        // No G.711 in the offer: declined.
        b.calls->set_settings(CallSettings());
        o.sdp = "v=0\r\nm=audio 9 RTP/SAVPF 111\r\na=rtpmap:111 opus/48000/2\r\n";
        b.calls->on_rumor(signal_rumor(a.pk, o));
        CHECK(b.calls->info().state == CallState::Idle);
        CHECK(wait_for([&] { return b.sent() == 2; }));
        (void)old;
    }
    {
        // Media that can't start ends the call with its reason.
        Phone a(8), b(9);
        a.ctl->fail_start = true;
        std::string err;
        CHECK(a.calls->call(b.hex, err));
        CHECK(wait_for([&] { return a.calls->info().state == CallState::Ended; }));
        CHECK(a.calls->info().end_text == "no audio" && a.sent() == 0);
    }
}

int main(int argc, char** argv) {
    setenv("T5_QUIET", "1", 1);
    test_nip44(argc > 1 ? argv[1] : "tests/nip44.vectors.json");
    test_nip04();
    test_event_and_nip19();
    test_vault();
    test_uri();
    test_cashu();
    test_wireguard();
    test_calls();
#ifdef T5_TEST_QR
    test_qr();
#endif
    std::printf("%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
