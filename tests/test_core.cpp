// Core tests: official NIP-44 vectors, NIP-01 ids/signatures, NIP-19,
// the PIN vault, URI parsing and the signer's permission rules.
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>

#include "../sim/src/file_storage.h"
#include "t5/bytes.h"
#include "t5/cashu.h"
#include "t5/nwc.h"
#include "t5/till.h"
#include "t5/event.h"
#include "t5/keys.h"
#include "t5/kinds.h"
#include "t5/nip19.h"
#include "t5/nip44.h"
#include "t5/qr.h"
#include "t5/uri.h"
#include "t5/vault.h"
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

// NUT-00 vectors from github.com/cashubtc/nuts/blob/main/tests/00-tests.md
static Bytes hx(const std::string& h) {
    Bytes b;
    from_hex(h, b);
    return b;
}
static void test_cashu(const std::string& dir) {
    using namespace cashu;
    const char* htc[][2] = {
        {"0000000000000000000000000000000000000000000000000000000000000000", "024cce997d3b518f739663b757deaec95bcd9473c30a14ac2fd04023a739d1a725"},
        {"0000000000000000000000000000000000000000000000000000000000000001", "022e7158e11c9506f1aa4248bf531298daa7febd6194f003edcd9b93ade6253acf"},
        {"0000000000000000000000000000000000000000000000000000000000000002", "026cdbe15362df59cd1dd3c9c11de8aedac2106eca69236ecd9fbe117af897be4f"}};
    for (auto& v : htc) {
        Bytes m = hx(v[0]), pt;
        CHECK(hash_to_curve(m.data(), m.size(), pt) && to_hex(pt) == v[1]);
    }
    const char* bl[][3] = {
        {"d341ee4871f1f889041e63cf0d3823c713eea6aff01e80f1719f08f9e5be98f6", "99fce58439fc37412ab3468b73db0569322588f62fb3a49182d67e23d877824a", "033b1a9737a40cc3fd9b6af4b723632b76a67a36782596304612a6c2bfb5197e6d"},
        {"f1aaf16c2239746f369572c0784d9dd3d032d952c2d992175873fb58fae31a60", "f78476ea7cc9ade20f9e05e58a804cf19533f03ea805ece5fee88c8e2874ba50", "029bdf2d716ee366eddf599ba252786c1033f47e230248a4612a5670ab931f1763"}};
    for (auto& v : bl) {
        Bytes x = hx(v[0]), B_;
        CHECK(blind(x.data(), x.size(), k32(v[1]), B_) && to_hex(B_) == v[2]);
    }
    Bytes C_;
    CHECK(sign_blinded(hx("02a9acc1e48c25eeeb9289b5031cc57da9fe72f3fe2861d264bdc074209b107ba2"),
                       k32("7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f"), C_) &&
          to_hex(C_) == "0398bc70ce8184d27ba89834d19f5199c84443c31131e48d3c1214db24247d005d");
    // Full round trip: unblind(k * (Y + rG)) == k * Y
    {
        Key32 k = k32("7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f7f"), r = generate_seckey().k;
        std::string secret = "407915bc212be61a77e3e6d2aeb4c727980bda51cd06a6afc29e2861768a7837";
        Bytes B, Cb, C, Y, kY, K;
        const uint8_t* sp = reinterpret_cast<const uint8_t*>(secret.data());
        Key32 one{};
        one[31] = 1;
        CHECK(sign_blinded(hx("0279be667ef9dcbbac55a06295ce870b07029bfcdb2dce28d959f2815b16f81798"), k, K));  // K = kG
        CHECK(blind(sp, secret.size(), r, B) && sign_blinded(B, k, Cb) && unblind(Cb, r, K, C));
        CHECK(hash_to_curve(sp, secret.size(), Y) && sign_blinded(Y, k, kY) && C == kY);
    }
    auto s = split_amount(13);
    CHECK(s.size() == 3 && s[0] == 8 && s[1] == 4 && s[2] == 1);

    std::ifstream f(dir + "/cashu.tokens.txt");
    std::string v3, v4a, v4b;
    std::getline(f, v3);
    std::getline(f, v4a);
    std::getline(f, v4b);
    Token t;
    std::string err;
    CHECK(decode_token(v3, t, err));
    CHECK(t.mint == "https://8333.space:3338" && t.total() == 10 && t.proofs.size() == 2 && t.memo == "Thank you.");
    CHECK(t.proofs[0].id == "009a1f293253e41e");
    CHECK(decode_token("cashu:" + v4a, t, err));
    CHECK(t.mint == "http://localhost:3338" && t.total() == 1 && t.memo == "Thank you" &&
          t.proofs[0].id == "00ad268c4d1f5826" &&
          t.proofs[0].C == "038618543ffb6b8695df4ad4babcde92a34a96bdcd97dcee0d7ccf98d472126792");
    std::string enc;
    CHECK(encode_token_v4(t, enc));
    std::string v4n = v4a;
    while (!v4n.empty() && v4n.back() == '=') v4n.pop_back();
    CHECK(enc == v4n);
    CHECK(decode_token(v4b, t, err) && t.proofs.size() == 3 && t.total() == 4);
    CHECK(!decode_token("casshuAeyJ0", t, err));
    CHECK(!decode_token("cashuBzzzz", t, err));
    std::string u;
    CHECK(normalize_mint_url("mint.example.com/", u, err) && u == "https://mint.example.com");
    CHECK(!normalize_mint_url("http://mint.example.com", u, err));
    CHECK(normalize_mint_url("http://192.168.1.5:3338", u, err));
}

static void test_nwc_and_till() {
    NwcUri n;
    std::string err;
    std::string uri = "nostr+walletconnect://b889ff5b1513b641e2a139f661a661364979c5beee91842f8f0ef42ab558e9d4"
                      "?relay=wss%3A%2F%2Frelay.damus.io&secret=71a8c14c1407c113601079c4302dab36460f0ccd0ad506f1f2dc73b5100e4f3c";
    CHECK(parse_nwc_uri(uri, n, err) && n.relays.size() == 1 && n.relays[0] == "wss://relay.damus.io");
    CHECK(!parse_nwc_uri("nostr+walletconnect://abc?relay=wss://x", n, err));
    CHECK(!parse_nwc_uri("bunker://b889ff5b1513b641e2a139f661a661364979c5beee91842f8f0ef42ab558e9d4", n, err));

    char tmpl[] = "/tmp/t5till.XXXXXX";
    std::string dir = mkdtemp(tmpl);
    FileStorage st(dir);
    RelayPool pool;
    SignerConfig cfg;
    Signer sg(st, pool, cfg);
    VaultSecrets vs;
    vs.user_sk = generate_seckey();
    vs.transport_sk = generate_seckey();
    sg.unlock(vs);
    Till till(st, sg);
    CHECK(till.load());
    CHECK(till.set_nwc_uri(uri));
    till.trust_mint("https://mint.example.com", true);
    CHECK(till.add_ecash("https://mint.example.com", {{8, "00aa", "s1", "02aa"}, {2, "00aa", "s2", "02bb"}}));
    Sale s = till.record(10, 10, "ecash", "https://mint.example.com");
    Event r;
    CHECK(Event::from_json(s.receipt, r) && r.verify() && r.kind == 30078 && r.pubkey == to_hex(sg.user_pubkey()));
    till.unload();
    CHECK(till.ecash_balance() == 0 && till.nwc_uri().empty());
    std::string raw;
    CHECK(st.get_str("till.secure", raw) && raw.find("s1") == std::string::npos);  // encrypted at rest
    CHECK(till.load());
    CHECK(till.nwc_uri() == uri && till.ecash_balance() == 10 && till.sales().size() == 1 &&
          till.trusted_mints().count("https://mint.example.com"));
    CHECK(till.ecash_token("https://mint.example.com").total() == 10);
    CHECK(till.drop_ecash("https://mint.example.com") && till.ecash_balance() == 0);
    sg.lock();
    Till other(st, sg);
    CHECK(!other.load());  // locked: nothing can be read
}

int main(int argc, char** argv) {
    setenv("T5_QUIET", "1", 1);
    test_nip44(argc > 1 ? argv[1] : "tests/nip44.vectors.json");
    test_nip04();
    test_event_and_nip19();
    test_vault();
    test_uri();
    {
        std::string p = argc > 1 ? argv[1] : "tests/nip44.vectors.json";
        size_t sl = p.rfind('/');
        test_cashu(sl == std::string::npos ? "." : p.substr(0, sl));
    }
    test_nwc_and_till();
#ifdef T5_TEST_QR
    test_qr();
#endif
    std::printf("%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
