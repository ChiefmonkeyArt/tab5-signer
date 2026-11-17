// Torii Quest companion: the gamestr.io leaderboard for Torii Quest (kind
// 30762, #game=torii-quest), your own score and rank, and which of the people
// you follow are on the board. Read-only: it publishes nothing.
#pragma once
#include <mutex>
#include <string>
#include <vector>

#include "t5/bytes.h"
#include "t5/event.h"

namespace t5 {

struct QuestScore {
    std::string pubkey;  // hex
    uint64_t score = 0;
    int64_t duration = -1;  // seconds, -1 = not given
    int64_t at = 0;
    std::string name;  // from their profile, may be empty
    bool follow = false;
};

// Latest score per player, best first. Only player-signed events count (the
// event's pubkey must match its p tag, as Torii Quest publishes them).
std::vector<QuestScore> quest_leaderboard(const std::vector<Event>& events);

struct QuestConfig {
    std::vector<std::string> score_relays = {"wss://main.relay.gamestr.io", "wss://nos.lol"};
    std::vector<std::string> profile_relays = {"wss://purplepag.es", "wss://relay.damus.io", "wss://nos.lol"};
    size_t top = 10;
};

class QuestCompanion {
   public:
    explicit QuestCompanion(QuestConfig cfg = {});
    // Fetches the board, names for the top players, and your follows. Blocking.
    bool refresh(const Key32& me, std::string& err);

    std::vector<QuestScore> top() const;  // up to cfg.top rows, names filled in
    size_t players() const;               // everyone on the board
    int my_rank() const;                  // 1-based, 0 = not on the board
    QuestScore mine() const;
    int follows_on_board() const;
    int64_t updated() const;  // unix time of the last good refresh, 0 = never

   private:
    QuestConfig cfg_;
    mutable std::mutex mu_;
    std::vector<QuestScore> board_;
    int rank_ = 0, follows_ = 0;
    QuestScore mine_;
    int64_t updated_ = 0;
};

}  // namespace t5
