// Private messages over FIPS, with relay fallback. Two processes (one FIPS
// node each), a local FIPS daemon and a local relay. Run by tests/fips/dm.sh.
//   test_fips_dm bob   DIR RELAY DAEMON DAEMON_NPUB
//   test_fips_dm alice DIR RELAY DAEMON DAEMON_NPUB BOB_HEX
#include <unistd.h>

#include <cstdio>
#include <functional>
#include <string>

#include "file_storage.h"
#include "t5/dm.h"
#include "t5/fips.h"
#include "t5/keys.h"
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

static bool wait_for(std::function<bool()> f, int ms = 15000) {
    for (int t = 0; t < ms; t += 100) {
        if (f()) return true;
        platform_sleep_ms(100);
    }
    return f();
}

static const DmMessage* find(Messenger& m, const std::string& peer, const std::string& text, bool mine,
                             std::vector<DmMessage>& keep) {
    keep = m.messages(peer);
    for (auto& x : keep)
        if (x.text == text && x.mine == mine) return &x;
    return nullptr;
}

static bool exists(const std::string& p) { return access(p.c_str(), F_OK) == 0; }
static void touch(const std::string& p) {
    if (FILE* f = std::fopen(p.c_str(), "w")) std::fclose(f);
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc < 6) {
        std::printf("usage: test_fips_dm alice|bob DIR RELAY DAEMON DAEMON_NPUB [BOB_HEX]\n");
        return 2;
    }
    std::string role = argv[1], dir = argv[2], relay = argv[3], err;
    FipsConfig fc{argv[4], argv[5]};
    bool alice = role == "alice";

    FileStorage st(dir + "/" + role);
    RelayPool pool;
    Signer signer(st, pool, SignerConfig{});
    Fips fips;
    Messenger dm(st, signer);
    VaultSecrets vs;
    vs.user_sk = generate_seckey();
    vs.transport_sk = generate_seckey();
    signer.unlock(vs);
    std::string me = to_hex(signer.user_pubkey());
    CHECK(Fips::available());
    CHECK(dm.open({relay}, err, {relay}));
    dm.set_fips(&fips);
    Key32 k;
    CHECK(signer.fips_identity(k));
    CHECK(fips.start(k, fc, err));
    CHECK(wait_for([&] { return fips.state() == Fips::Up; }));
    CHECK(fips.node_addr().size() == 32);
    std::printf("     %s %s\n", role.c_str(), me.c_str());
    std::vector<DmMessage> keep;

    if (!alice) {
        // Wait for Alice's message over FIPS, answer over FIPS, then switch
        // FIPS off so her next message has to use the relay.
        std::string from;
        CHECK(wait_for([&] {
            for (auto& t : dm.threads())
                for (auto& m : dm.messages(t.peer))
                    if (m.text == "hello over FIPS" && !m.mine) from = t.peer;
            return !from.empty();
        }, 30000));
        CHECK(dm.send(from, "reply over FIPS", err));
        const DmMessage* r = find(dm, from, "reply over FIPS", true, keep);
        CHECK(r && r->state == 1 && r->fips);
        fips.stop();
        CHECK(fips.state() == Fips::Off);
        touch(dir + "/bob-fips-off");
        CHECK(wait_for([&] { return find(dm, from, "hello over relays", false, keep) != nullptr; }, 40000));
    } else {
        std::string bob = argv[6], peer;
        CHECK(dm.add_contact(bob, peer, err));
        CHECK(dm.send(bob, "hello over FIPS", err));
        const DmMessage* m = find(dm, bob, "hello over FIPS", true, keep);
        CHECK(m && m->state == 1 && m->fips);
        CHECK(wait_for([&] { return find(dm, bob, "reply over FIPS", false, keep) != nullptr; }));
        CHECK(wait_for([&] { return exists(dir + "/bob-fips-off"); }));
        // Bob's node is gone: FIPS times out and the relay takes it.
        CHECK(dm.send(bob, "hello over relays", err));
        m = find(dm, bob, "hello over relays", true, keep);
        CHECK(m && m->state == 1 && !m->fips);
    }
    fips.stop();
    dm.close();
    std::printf("%s: %d checks, %d failed\n", role.c_str(), checks, fails);
    return fails ? 1 : 0;
}
