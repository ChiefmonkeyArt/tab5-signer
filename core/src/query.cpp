#include "t5/query.h"

#include <condition_variable>
#include <map>
#include <mutex>
#include <set>

#include "t5/relay.h"

namespace t5 {

std::vector<Event> fetch_events(const std::vector<std::string>& relays, const std::string& filter_json,
                                int timeout_ms) {
    struct State {
        std::mutex mu;
        std::condition_variable cv;
        std::vector<Event> evs;
        int eose = 0;
    } st;
    RelayPool pool;
    pool.on_event([&](const std::string&, const std::string& sid, const Event& e) {
        if (sid != "q") return;
        std::lock_guard<std::mutex> l(st.mu);
        st.evs.push_back(e);
    });
    pool.on_eose([&](const std::string&, const std::string& sid) {
        if (sid != "q") return;
        std::lock_guard<std::mutex> l(st.mu);
        st.eose++;
        st.cv.notify_all();
    });
    pool.subscribe("q", filter_json);
    pool.set_relays(relays);
    {
        std::unique_lock<std::mutex> l(st.mu);
        st.cv.wait_for(l, std::chrono::milliseconds(timeout_ms), [&] {
            return st.eose >= 1 && size_t(st.eose) >= pool.connected_count();
        });
    }
    pool.stop();
    std::lock_guard<std::mutex> l(st.mu);
    std::vector<Event> out;
    std::set<std::string> seen;
    for (auto& e : st.evs)
        if (seen.insert(e.id).second) out.push_back(e);
    return out;
}

std::vector<Event> newest_per_author(const std::vector<Event>& evs) {
    std::map<std::pair<std::string, int>, Event> best;
    for (auto& e : evs) {
        auto k = std::make_pair(e.pubkey, e.kind);
        auto it = best.find(k);
        if (it == best.end() || e.created_at > it->second.created_at) best[k] = e;
    }
    std::vector<Event> out;
    for (auto& kv : best) out.push_back(kv.second);
    return out;
}

}  // namespace t5
