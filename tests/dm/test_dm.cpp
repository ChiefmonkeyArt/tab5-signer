// NIP-17 messenger test: two Tab5 users plus a nostr-tools user on a local relay.
// Run through tests/dm/run.sh.
#include <cstdio>
#include <functional>
#include <string>

#include "file_storage.h"
#include "t5/dm.h"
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

static bool wait_for(std::function<bool()> f, int ms = 10000) {
    for (int t = 0; t < ms; t += 100) {
        if (f()) return true;
        platform_sleep_ms(100);
    }
    return f();
}

struct User {
    FileStorage st;
    RelayPool pool;
    Signer signer;
    Messenger dm;
    std::string hex;
    User(const std::string& dir, const Secret32* sk = nullptr)
        : st(dir), signer(st, pool, SignerConfig{}), dm(st, signer) {
        VaultSecrets vs;
        vs.user_sk = sk ? *sk : generate_seckey();
        vs.transport_sk = generate_seckey();
        signer.unlock(vs);
        Key32 p = signer.user_pubkey();
        hex = to_hex(p.data(), 32);
    }
};

static bool has(Messenger& m, const std::string& peer, const std::string& text, bool mine) {
    for (auto& x : m.messages(peer))
        if (x.text == text && x.mine == mine) return true;
    return false;
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc < 4) {
        std::printf("usage: test_dm DIR RELAY CAROL_LOG\n");
        return 2;
    }
    std::string dir = argv[1], relay = argv[2], carol_log = argv[3], carol, err;
    std::vector<std::string> rl = {relay};

    Secret32 alice_sk = generate_seckey();
    User alice(dir + "/alice", &alice_sk), bob(dir + "/bob");
    std::printf("     alice %s\n", alice.hex.c_str());
    // The nostr-tools user starts once it knows Alice's key, and logs its own.
    wait_for([&] {
        FILE* f = std::fopen(carol_log.c_str(), "r");
        if (!f) return false;
        char b[80] = {};
        if (std::fscanf(f, "PUB %64s", b) == 1) carol = b;
        std::fclose(f);
        return carol.size() == 64;
    });
    CHECK(carol.size() == 64);

    // Wrap/unwrap on their own.
    {
        auto a = nip59::from_signer(alice.signer), b = nip59::from_signer(bob.signer);
        Event r = nip59::rumor(a.pub, 14, {{"p", bob.hex}}, "sealed"), g, out;
        CHECK(nip59::wrap(a, r, b.pub, g, err));
        CHECK(g.kind == 1059 && g.pubkey != alice.hex && g.tag_value("p") == bob.hex);
        CHECK(g.created_at <= platform_unix_time());
        CHECK(nip59::unwrap(b, g, out, err) && out.content == "sealed" && out.pubkey == alice.hex && out.sig.empty());
        CHECK(!nip59::unwrap(a, g, out, err));  // not addressed to Alice
        Event bad = g;
        bad.content[10] = bad.content[10] == 'A' ? 'B' : 'A';
        CHECK(!nip59::unwrap(b, bad, out, err));
    }

    CHECK(alice.dm.open(rl, err, rl));
    CHECK(bob.dm.open(rl, err, rl));
    CHECK(!bob.dm.relays_published());
    CHECK(bob.dm.publish_relays(err));
    CHECK(bob.dm.relays_published());

    // Carol (nostr-tools) wrote to Alice before Alice was online.
    CHECK(wait_for([&] { return has(alice.dm, carol, "hello from nostr-tools", false); }));
    CHECK(wait_for([&] { return alice.dm.name_of(carol) == "Carol"; }));
    CHECK(alice.dm.unread_total() == 1);
    alice.dm.mark_read(carol);
    CHECK(alice.dm.unread_total() == 0);

    // Alice -> Bob -> Alice.
    std::string peer;
    CHECK(!alice.dm.add_contact("npub1notakey", peer, err));
    CHECK(alice.dm.add_contact("nostr:" + npub_encode(bob.signer.user_pubkey()), peer, err) && peer == bob.hex);
    CHECK(alice.dm.send(bob.hex, "hi bob", err));
    CHECK(wait_for([&] { return has(bob.dm, alice.hex, "hi bob", false); }));
    CHECK(bob.dm.threads().size() == 1 && bob.dm.threads()[0].unread == 1);
    CHECK(bob.dm.send(alice.hex, "hi alice ✓ £5", err));
    CHECK(wait_for([&] { return has(alice.dm, bob.hex, "hi alice ✓ £5", false); }));
    {
        auto m = alice.dm.messages(bob.hex);
        CHECK(m.size() == 2 && m[0].mine && m[0].state == 1 && !m[1].mine);
        auto ts = alice.dm.threads();
        CHECK(ts.size() == 2 && ts[0].last_at >= ts[1].last_at);  // newest first
    }

    // Alice -> Carol (nostr-tools), who answers "pong".
    CHECK(alice.dm.send(carol, "ping", err));
    CHECK(wait_for([&] { return has(alice.dm, carol, "pong", false); }));

    // Group: Alice, Bob and Carol (nostr-tools).
    std::string gid;
    {
        std::string bob_npub = npub_encode(bob.signer.user_pubkey());
        Key32 ck;
        from_hex32(carol, ck);
        std::string carol_npub = npub_encode(ck);
        CHECK(!alice.dm.create_group({bob_npub}, "", gid, err));  // needs two others
        CHECK(!alice.dm.create_group({bob_npub, "npub1nope"}, "", gid, err));
        CHECK(alice.dm.create_group({bob_npub, carol_npub, alice.hex}, "Shrine crew", gid, err));
        CHECK(is_group_id(gid) && alice.dm.members(gid).size() == 2);
        std::string again;
        CHECK(alice.dm.create_group({carol, bob_npub}, "", again, err) && again == gid);  // same people, same room
        CHECK(alice.dm.name_of(gid) == "Shrine crew");
        err.clear();
        bool sent = alice.dm.send(gid, "group ping", err);
        if (!err.empty()) std::printf("     send: %s\n", err.c_str());
        CHECK(sent && err.empty());
        // Bob gets it in the same room (same id), named by the subject.
        CHECK(wait_for([&] { return has(bob.dm, gid, "group ping", false); }));
        CHECK(bob.dm.members(gid).size() == 2);
        {
            auto m = bob.dm.messages(gid);
            bool from_alice = false;
            for (auto& x : m)
                if (x.text == "group ping") from_alice = x.from == alice.hex;
            CHECK(from_alice);
            CHECK(bob.dm.name_of(gid) == "Shrine crew");
            bool found = false;
            for (auto& t : bob.dm.threads())
                if (t.peer == gid) found = t.group && t.members.size() == 2;
            CHECK(found);
        }
        // Carol's app answers the whole group.
        CHECK(wait_for([&] { return has(alice.dm, gid, "group pong", false); }));
        CHECK(wait_for([&] { return has(bob.dm, gid, "group pong", false); }));
        {
            auto m = alice.dm.messages(gid);
            bool from_carol = false;
            for (auto& x : m)
                if (x.text == "group pong") from_carol = x.from == carol;
            CHECK(from_carol);
        }
        // Bob renames it; everyone follows the newest subject.
        platform_sleep_ms(1100);
        CHECK(bob.dm.rename_group(gid, "Night market", err));
        CHECK(wait_for([&] { return alice.dm.name_of(gid) == "Night market"; }));
        // 1:1 chats are untouched.
        CHECK(alice.dm.messages(bob.hex).size() == 2);
    }

    // Reopening reads the encrypted store.
    alice.dm.close();
    CHECK(alice.dm.messages(bob.hex).empty());
    CHECK(alice.dm.open(rl, err, rl));
    CHECK(alice.dm.messages(bob.hex).size() == 2);
    CHECK(alice.dm.name_of(carol) == "Carol");
    CHECK(alice.dm.members(gid).size() == 2 && alice.dm.name_of(gid) == "Night market");
    CHECK(has(alice.dm, gid, "group pong", false));

    // Alice's second device sees her own sent messages (the self copy).
    {
        User phone(dir + "/alice-phone", &alice_sk);
        CHECK(phone.dm.open(rl, err, rl));
        CHECK(wait_for([&] { return has(phone.dm, bob.hex, "hi bob", true); }));
        CHECK(wait_for([&] { return has(phone.dm, carol, "ping", true); }));
        phone.dm.close();
    }

    alice.dm.close();
    bob.dm.close();
    std::printf("%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
