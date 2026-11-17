#include "t5/quest.h"

#include <algorithm>
#include <cstdlib>
#include <map>
#include <set>

#include "t5/json.h"
#include "t5/platform.h"
#include "t5/query.h"

namespace t5 {

static bool non_neg_int(const std::string& s, uint64_t& out) {
    if (s.empty() || s.size() > 18) return false;
    for (char c : s)
        if (c < '0' || c > '9') return false;
    out = std::strtoull(s.c_str(), nullptr, 10);
    return true;
}

std::vector<QuestScore> quest_leaderboard(const std::vector<Event>& events) {
    std::map<std::string, QuestScore> best;
    for (auto& e : events) {
        if (e.kind != 30762 || e.tag_value("game") != "torii-quest") continue;
        std::string p = e.tag_value("p");
        if (!p.empty() && p != e.pubkey) continue;  // someone else's score: ignore
        uint64_t score, dur;
        if (!non_neg_int(e.tag_value("score"), score)) continue;
        QuestScore r;
        r.pubkey = e.pubkey;
        r.score = score;
        r.at = e.created_at;
        if (non_neg_int(e.tag_value("duration"), dur)) r.duration = int64_t(dur);
        auto it = best.find(r.pubkey);
        if (it == best.end() || r.at > it->second.at || (r.at == it->second.at && r.score > it->second.score))
            best[r.pubkey] = r;
    }
    std::vector<QuestScore> v;
    for (auto& kv : best) v.push_back(kv.second);
    std::stable_sort(v.begin(), v.end(), [](const QuestScore& a, const QuestScore& b) {
        return a.score != b.score ? a.score > b.score : a.at < b.at;  // ties: who got there first
    });
    return v;
}

QuestCompanion::QuestCompanion(QuestConfig cfg) : cfg_(std::move(cfg)) {}

static std::string authors_filter(int kind, const std::vector<std::string>& who) {
    std::string f = "{\"kinds\":[" + std::to_string(kind) + "],\"authors\":[";
    for (size_t i = 0; i < who.size(); i++) f += (i ? ",\"" : "\"") + who[i] + "\"";
    return f + "],\"limit\":" + std::to_string(who.size() * 2 + 2) + "}";
}

bool QuestCompanion::refresh(const Key32& me, std::string& err) {
    std::string me_hex = to_hex(me.data(), 32);
    auto evs = fetch_events(cfg_.score_relays, "{\"kinds\":[30762],\"#game\":[\"torii-quest\"],\"limit\":500}", 8000);
    auto board = quest_leaderboard(evs);
    if (evs.empty()) {
        std::lock_guard<std::mutex> l(mu_);
        if (!updated_) {
            err = "No scores came back. Check Wi-Fi.";
            return false;
        }
    }

    // Who you follow (kind 3), to star them on the board.
    std::set<std::string> follows;
    auto f = newest_per_author(fetch_events(cfg_.profile_relays, authors_filter(3, {me_hex}), 5000));
    for (auto& e : f)
        for (auto& t : e.tags)
            if (t.size() >= 2 && t[0] == "p" && t[1].size() == 64) follows.insert(t[1]);

    int rank = 0, nf = 0;
    QuestScore mine;
    std::vector<std::string> want;
    for (size_t i = 0; i < board.size(); i++) {
        board[i].follow = follows.count(board[i].pubkey) > 0;
        nf += board[i].follow;
        if (board[i].pubkey == me_hex) {
            rank = int(i) + 1;
            mine = board[i];
        }
        if (i < cfg_.top || board[i].follow) want.push_back(board[i].pubkey);
    }
    if (want.size() > 40) want.resize(40);
    if (!want.empty()) {
        std::map<std::string, std::string> names;
        for (auto& e : newest_per_author(fetch_events(cfg_.profile_relays, authors_filter(0, want), 5000))) {
            Json j = json_parse(e.content);
            std::string n = json_str(j.get(), "display_name");
            if (n.empty()) n = json_str(j.get(), "name");
            if (n.size() > 40) n = n.substr(0, 40);
            names[e.pubkey] = n;
        }
        for (auto& r : board)
            if (names.count(r.pubkey)) r.name = names[r.pubkey];
        if (rank) mine.name = board[rank - 1].name;
    }

    std::lock_guard<std::mutex> l(mu_);
    board_ = board;
    rank_ = rank;
    mine_ = mine;
    follows_ = nf;
    updated_ = platform_unix_time();
    return true;
}

std::vector<QuestScore> QuestCompanion::top() const {
    std::lock_guard<std::mutex> l(mu_);
    std::vector<QuestScore> v;
    for (size_t i = 0; i < board_.size() && v.size() < cfg_.top; i++) v.push_back(board_[i]);
    return v;
}
size_t QuestCompanion::players() const {
    std::lock_guard<std::mutex> l(mu_);
    return board_.size();
}
int QuestCompanion::my_rank() const {
    std::lock_guard<std::mutex> l(mu_);
    return rank_;
}
QuestScore QuestCompanion::mine() const {
    std::lock_guard<std::mutex> l(mu_);
    return mine_;
}
int QuestCompanion::follows_on_board() const {
    std::lock_guard<std::mutex> l(mu_);
    return follows_;
}
int64_t QuestCompanion::updated() const {
    std::lock_guard<std::mutex> l(mu_);
    return updated_;
}

}  // namespace t5
