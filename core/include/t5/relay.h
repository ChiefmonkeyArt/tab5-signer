// Nostr relay pool: one background thread per relay, auto-reconnect,
// subscription replay after reconnect, duplicate event suppression.
#pragma once
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "t5/event.h"

namespace t5 {

struct RelayStatus {
    std::string url;
    bool connected = false;
    std::string last_error;
};

class RelayPool {
   public:
    using EventFn = std::function<void(const std::string& relay, const std::string& sub_id, const Event&)>;

    RelayPool();
    ~RelayPool();

    void set_relays(const std::vector<std::string>& urls);
    std::vector<std::string> relays() const;
    // `filter_json` is a NIP-01 filter object.
    void subscribe(const std::string& sub_id, const std::string& filter_json);
    void unsubscribe(const std::string& sub_id);
    void publish(const Event& e);
    void on_event(EventFn fn) { on_event_ = std::move(fn); }
    std::vector<RelayStatus> status() const;
    bool any_connected() const;
    void stop();

   private:
    struct Conn;
    void run(std::shared_ptr<Conn> c);
    void dispatch(Conn& c, const std::string& msg);

    mutable std::mutex mu_;
    std::vector<std::shared_ptr<Conn>> conns_;
    std::map<std::string, std::string> subs_;
    EventFn on_event_;
    std::mutex seen_mu_;
    std::vector<std::string> seen_;  // ring of recent event ids
    size_t seen_pos_ = 0;
};

}  // namespace t5
