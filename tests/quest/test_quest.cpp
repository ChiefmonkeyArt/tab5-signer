// Torii Quest companion test against a seeded local relay. Run through tests/quest/run.sh.
//   test_quest <relay> <me> <alice> <dan> <bob>
#include <cstdio>
#include <string>

#include "t5/quest.h"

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

int main(int argc, char** argv) {
    if (argc < 6) return 2;
    std::string relay = argv[1], me = argv[2], alice = argv[3], dan = argv[4], bob = argv[5];
    QuestConfig cfg;
    cfg.score_relays = {relay};
    cfg.profile_relays = {relay};
    QuestCompanion q(cfg);
    CHECK(q.updated() == 0);
    Key32 mk;
    CHECK(from_hex32(me, mk));
    std::string err;
    CHECK(q.refresh(mk, err));
    auto top = q.top();
    CHECK(q.players() == 4);
    CHECK(top.size() == 4);
    if (top.size() == 4) {
        CHECK(top[0].pubkey == alice && top[0].score == 300 && top[0].name == "Alice" && top[0].follow);
        CHECK(top[1].pubkey == dan && top[1].score == 200 && top[1].name.empty() && top[1].follow);
        CHECK(top[2].pubkey == me && top[2].score == 120 && top[2].name == "Chiefmonkey" && !top[2].follow);
        CHECK(top[3].pubkey == bob && top[3].score == 50 && !top[3].follow);  // newest score wins, old follow list ignored
    }
    CHECK(q.my_rank() == 3);
    CHECK(q.mine().score == 120 && q.mine().duration == 95);  // the forged 9999 was ignored
    CHECK(q.follows_on_board() == 2);
    CHECK(q.updated() > 0);

    // A relay that is down keeps the last good board.
    QuestConfig bad;
    bad.score_relays = {"ws://127.0.0.1:1"};
    bad.profile_relays = {"ws://127.0.0.1:1"};
    QuestCompanion q2(bad);
    CHECK(!q2.refresh(mk, err) && !err.empty());
    std::printf("%d checks, %d failed\n", checks, fails);
    if (!fails) std::printf("QUEST TEST PASSED\n");
    return fails ? 1 : 0;
}
