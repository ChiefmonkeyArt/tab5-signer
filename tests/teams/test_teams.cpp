// Stage 14 step 4: the Tab5's Teams rooms service (t5::Teams) against a real
// cordn-rs coordinator and a Node admin using Cordn's own code (alice.ts).
// Covers setup from torii-node.json, joining when added, text, replies,
// reactions, edits, deletes, restarts, removal and joining from a room link.
// Run through tests/teams/run.sh.
#include <cstdio>
#include <fstream>
#include <functional>
#include <memory>
#include <sstream>
#include <string>

#include "file_storage.h"
#include "t5/keys.h"
#include "t5/nip19.h"
#include "t5/platform.h"
#include "t5/signer.h"
#include "t5/teams.h"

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

static bool poll_until(std::function<bool()> f, int ms = 60000) {
    for (int t = 0; t < ms; t += 200) {
        if (f()) return true;
        platform_sleep_ms(200);
    }
    return false;
}
static std::string slurp(const std::string& p) {
    std::ifstream f(p);
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}
static const TeamMessage* by_text(const std::vector<TeamMessage>& ms, const std::string& t) {
    for (auto& m : ms)
        if (m.text == t) return &m;
    return nullptr;
}
static const TeamMessage* by_id(const std::vector<TeamMessage>& ms, const std::string& id) {
    for (auto& m : ms)
        if (m.id == id) return &m;
    return nullptr;
}
static std::string room_named(Teams& t, const std::string& name) {
    for (auto& r : t.rooms())
        if (r.name == name) return r.gid;
    return "";
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc < 3) {
        std::printf("usage: test_teams DIR NODE_URL\n");
        return 2;
    }
    std::string dir = argv[1], node = argv[2];

    // Room links: bech32 "cordn" TLVs (0 gid, 1 coordinator, 2 relay).
    {
        Bytes d = {0, 3, 'a', 'b', 'c', 1, 32};
        for (int i = 0; i < 32; i++) d.push_back(0x11);
        std::string url = "wss://r.example";
        d.push_back(2);
        d.push_back((uint8_t)url.size());
        d.insert(d.end(), url.begin(), url.end());
        std::string ref = bech32_encode("cordn", d.data(), d.size());
        RoomLink rl;
        CHECK(parse_room_link("https://teams.x/chat/" + ref + "?c=1", rl) && rl.gid == "abc" &&
              rl.coordinator == std::string(64, '1') && rl.relays.size() == 1 && rl.relays[0] == url);
        CHECK(!parse_room_link("npub1xyz", rl));
        CHECK(!parse_room_link(ref.substr(0, ref.size() - 1) + "q", rl));  // bad checksum
    }

    FileStorage st(dir + "/tab");
    RelayPool spool;
    Signer signer(st, spool, SignerConfig{});
    VaultSecrets vs;
    vs.user_sk = generate_seckey();
    vs.transport_sk = generate_seckey();
    signer.unlock(vs);
    std::string owner = to_hex(signer.user_pubkey());

    // 1. Setup from the team's torii-node.json.
    TeamsConfig cfg;
    std::string err;
    CHECK(!Teams::lookup("", cfg, err) && !err.empty());
    CHECK(Teams::lookup(node, cfg, err) && cfg.configured() && cfg.name == "Test team");
    if (!cfg.configured()) {
        std::printf("lookup: %s\n", err.c_str());
        return 1;
    }
    auto teams = std::make_unique<Teams>(st, signer);
    CHECK(teams->open(err) && teams->status() == "Not set up" && teams->rooms().empty());
    // The Tab5 has its own room key (ADR 0025), stable across restarts.
    std::string me = teams->device_pubkey();
    CHECK(me.size() == 64 && me != owner);
    std::printf("owner %s\ntab %s\n", owner.c_str(), me.c_str());
    std::fflush(stdout);
    CHECK(teams->set_config(cfg, err));
    teams->set_active(true);
    CHECK(poll_until([&] { return teams->status() == "Connected to Test team"; }));
    std::printf("  status: %s\n", teams->status().c_str());

    // 2. Alice adds the Tab5 with the key package it keeps published.
    std::string g1;
    CHECK(poll_until([&] { return !(g1 = room_named(*teams, "Kitsune den")).empty(); }));
    CHECK(poll_until([&] {
        auto ms = teams->messages(g1);
        return by_text(ms, "hello Tab5 \xF0\x9F\xA6\x8A") && by_text(ms, "delete me");
    }));
    auto ms = teams->messages(g1);
    CHECK(teams->unread_total() == 2 && teams->rooms()[0].members.size() == 2);  // claims aren't messages
    CHECK(!ms.empty() && ms[0].kind == 0 && ms[0].from.empty());  // "The Tab5 joined this room"
    teams->mark_read(g1);
    CHECK(teams->unread_total() == 0);
    const TeamMessage* h = by_text(ms, "hello Tab5 \xF0\x9F\xA6\x8A");
    std::string hid = h ? h->id : "", alice = h ? h->from : "";
    CHECK(hid.size() == 64 && alice.size() == 64 && alice != me && !h->mine);
    if (!h) return 1;
    // Alice's claim: she is someone's "Phone" (label cleaned, capped at 24);
    // her claim for the Tab5's key is ignored.
    {
        std::string ownr = slurp(dir + "/owner"), o, l;
        CHECK(teams->device_owner(alice, o, l) && o == ownr && l == "Phone of a very long nam");
        CHECK(!teams->device_owner(me, o, l));
    }

    // 3. Reply and react.
    CHECK(teams->send(g1, "replying", hid, err));
    ms = teams->messages(g1);
    const TeamMessage* rp = by_text(ms, "replying");
    std::string rid = rp ? rp->id : "";
    CHECK(rp && rp->mine && rp->state == 1 && rp->kind == 1111 && rp->reply_to == hid);
    CHECK(teams->react(g1, hid, "\xF0\x9F\x91\x8D", err));
    ms = teams->messages(g1);
    CHECK(by_id(ms, hid)->reactions.at("\xF0\x9F\x91\x8D") == std::vector<std::string>{me});

    // 4. Alice's edit, reaction and delete fold into the messages.
    CHECK(poll_until([&] {
        auto m = teams->messages(g1);
        auto* a = by_id(m, hid);
        auto* b = by_id(m, rid);
        auto* c = by_text(m, "delete me");
        return a && a->edited && a->text == "hello Tab5, edited" && b && b->reactions.count("\xE2\x9D\xA4\xEF\xB8\x8F") &&
               !c;
    }));
    ms = teams->messages(g1);
    int deleted = 0;
    for (auto& m : ms) deleted += m.deleted && m.text.empty();
    CHECK(deleted == 1 && teams->unread_total() == 0);  // annotations aren't new messages
    // Reacting again with the same emoji takes it back.
    CHECK(teams->react(g1, hid, "\xF0\x9F\x91\x8D", err));
    CHECK(teams->messages(g1).size() == ms.size() && by_id(teams->messages(g1), hid)->reactions.empty());

    // 5. Restart: everything comes back from sealed storage.
    teams.reset(new Teams(st, signer));
    CHECK(teams->open(err) && teams->device_pubkey() == me);
    teams->set_active(true);
    {
        std::string o, l;
        CHECK(teams->device_owner(alice, o, l) && l.rfind("Phone", 0) == 0);  // kept, sealed
    }
    ms = teams->messages(g1);
    CHECK(by_id(ms, rid) && by_id(ms, rid)->reply_to == hid && by_id(ms, hid)->edited);
    CHECK(teams->config().coordinator == cfg.coordinator && room_named(*teams, "Kitsune den") == g1);
    {
        std::string raw;
        CHECK(st.get_str("tm.cfg", raw) && raw.find(cfg.coordinator) == std::string::npos);  // sealed
    }
    std::ofstream(dir + "/t5-reopened") << "1";
    CHECK(poll_until([&] { return by_text(teams->messages(g1), "after restart") != nullptr; }));
    CHECK(teams->unread_total() == 1);
    CHECK(teams->send(g1, "got it", "", err));

    // 6. Alice removes the Tab5.
    CHECK(poll_until([&] {
        auto rs = teams->rooms();
        return !rs.empty() && room_named(*teams, "Kitsune den") == g1 && [&] {
            for (auto& r : rs)
                if (r.gid == g1) return r.removed;
            return false;
        }();
    }));
    CHECK(!teams->send(g1, "still here?", "", err) && !err.empty());

    // 7. Join a second room from a link (QR); Alice accepts.
    CHECK(!teams->request_join("not a link", err));
    std::string link;
    CHECK(poll_until([&] { return !(link = slurp(dir + "/link")).empty(); }));
    err.clear();
    CHECK(teams->request_join(link, err));
    if (!err.empty()) std::printf("  err: %s\n", err.c_str());
    std::string g2;
    CHECK(poll_until([&] { return !(g2 = room_named(*teams, "Torii gate")).empty(); }));
    CHECK(poll_until([&] { return by_text(teams->messages(g2), "welcome to room 2") != nullptr; }));
    CHECK(teams->send(g2, "thanks", "", err));

    // 8. Forget the old room.
    teams->forget(g1);
    CHECK(teams->rooms().size() == 1 && teams->rooms()[0].gid == g2);
    platform_sleep_ms(1500);
    teams->close();

    std::printf("\n%d/%d checks passed\n", checks - fails, checks);
    return fails ? 1 : 0;
}
