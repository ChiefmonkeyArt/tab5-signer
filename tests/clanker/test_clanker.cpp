// Clanker test against tools/clanker-gateway in mock mode. Run through tests/clanker/run.sh.
#include <sys/stat.h>

#include <cmath>
#include <cstdio>
#include <string>

#include "file_storage.h"
#include "t5/clanker.h"
#include "t5/keys.h"
#include "t5/nip19.h"
#include "t5/platform.h"

using namespace t5;
static int checks = 0, fails = 0;
#define CHECK(c)                                                    \
    do {                                                            \
        checks++;                                                   \
        if (!(c)) {                                                 \
            fails++;                                                \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); \
        } else {                                                    \
            std::printf("ok   %s\n", #c);                          \
        }                                                           \
    } while (0)

struct User {
    FileStorage st;
    RelayPool pool;
    Signer signer;
    Clanker ck;
    User(const std::string& dir, const Secret32& sk) : st(dir), signer(st, pool, SignerConfig{}), ck(st, signer) {
        VaultSecrets vs;
        vs.user_sk = sk;
        vs.transport_sk = generate_seckey();
        signer.unlock(vs);
    }
};

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc < 4) {
        std::printf("usage: test_clanker DIR URL NSEC_HEX_FILE_OUT\n");
        return 2;
    }
    std::string dir = argv[1], url = argv[2];
    mkdir(dir.c_str(), 0700);

    // WAV round trip.
    std::vector<int16_t> tone(16000);
    for (size_t i = 0; i < tone.size(); i++) tone[i] = int16_t(8000 * std::sin(i * 0.17));
    Bytes w = wav_encode(tone, 16000);
    std::vector<int16_t> back;
    int rate = 0;
    CHECK(w.size() == 44 + 32000);
    CHECK(wav_decode(std::string(w.begin(), w.end()), back, rate) && rate == 16000 && back == tone);
    CHECK(!wav_decode("RIFF0000WAVE", back, rate));

    Secret32 sk = generate_seckey();
    User u(dir + "/a", sk);
    Key32 pk = u.signer.user_pubkey();
    // Tell run.sh which npub to allow.
    FILE* f = std::fopen(argv[3], "w");
    std::fprintf(f, "%s\n", npub_encode(pk).c_str());
    std::fclose(f);
    std::printf("npub %s\n", npub_encode(pk).c_str());
    std::fflush(stdout);
    // Wait for run.sh to start the gateway with our npub.
    for (int i = 0; i < 100; i++) {
        HttpResponse r;
        std::string e;
        if (http_request("GET", url + "/models", "", "", 500, r, e)) break;
        platform_sleep_ms(100);
    }

    std::string err, reply, sum;
    CHECK(u.ck.open(err));
    CHECK(!u.ck.configured());
    ClankerSettings s = u.ck.settings();
    s.url = "http://8.8.8.8/v1";
    CHECK(!u.ck.save_settings(s, err) && err.find("local network") != std::string::npos);
    s.url = url + "/";
    s.voice = "nova";
    CHECK(u.ck.save_settings(s, err));
    CHECK(u.ck.settings().url == url);
    CHECK(u.ck.test(sum, err) && sum.find("mock-clanker") != std::string::npos);
    std::printf("     %s\n", sum.c_str());

    CHECK(u.ck.ask("hello clanker", reply, err));
    CHECK(reply == "You said: hello clanker");
    CHECK(u.ck.ask("and again", reply, err));
    auto h = u.ck.history();
    CHECK(h.size() == 4 && h[0].mine && !h[1].mine && h[3].text == "You said: and again");

    std::string text;
    CHECK(u.ck.transcribe(tone, 16000, text, err));
    CHECK(text == "what is the price of a sat");
    CHECK(!u.ck.transcribe(std::vector<int16_t>(100), 16000, text, err));

    std::vector<int16_t> pcm;
    CHECK(u.ck.speak("You said: hello", pcm, rate, err));
    CHECK(rate == 22050 && pcm.size() == 11025);

    // Settings survive a lock; the conversation does not.
    u.ck.close();
    CHECK(u.ck.open(err));
    CHECK(u.ck.settings().url == url && u.ck.settings().voice == "nova");
    CHECK(u.ck.history().empty());

    // Stored settings are encrypted.
    Bytes raw;
    CHECK(u.st.get("clanker.cfg", raw) && std::string(raw.begin(), raw.end()).find("nova") == std::string::npos);

    // Another npub is refused, and so is a Bearer key.
    User v(dir + "/b", generate_seckey());
    CHECK(v.ck.open(err));
    ClankerSettings s2;
    s2.url = url;
    CHECK(v.ck.save_settings(s2, err));
    CHECK(!v.ck.ask("let me in", reply, err) && err.find("npub") != std::string::npos);
    CHECK(v.ck.history().empty());
    s2.auth = "key";
    s2.api_key = "";
    CHECK(!v.ck.save_settings(s2, err));
    s2.api_key = "sk-test";
    CHECK(v.ck.save_settings(s2, err));
    CHECK(!v.ck.test(sum, err) && err.find("key") != std::string::npos);

    // Locked device: nothing to sign with.
    u.ck.close();
    CHECK(!u.ck.ask("locked", reply, err));

    std::printf("%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
