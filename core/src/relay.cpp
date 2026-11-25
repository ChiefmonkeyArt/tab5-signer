#include "t5/relay.h"

#include <algorithm>
#include <deque>
#include <system_error>

#include "t5/platform.h"
#include "t5/ws.h"

namespace t5 {

struct RelayPool::Conn {
    std::string url;
    std::atomic<bool> stop{false};
    std::atomic<bool> connected{false};
    std::thread th;
    std::mutex mu;
    std::deque<std::string> outbox;
    std::string last_error;
    // NIP-42 state for the current connection only.
    bool auth_sent = false;
    std::string auth_id;
};

RelayPool::RelayPool() { seen_.resize(512); }
RelayPool::~RelayPool() { stop(); }

void RelayPool::stop() {
    std::vector<std::shared_ptr<Conn>> cs;
    {
        std::lock_guard<std::mutex> l(mu_);
        cs.swap(conns_);
    }
    for (auto& c : cs) c->stop = true;
    for (auto& c : cs)
        if (c->th.joinable()) c->th.join();
}

void RelayPool::set_relays(const std::vector<std::string>& urls) {
    std::vector<std::shared_ptr<Conn>> drop;
    {
        std::lock_guard<std::mutex> l(mu_);
        for (auto it = conns_.begin(); it != conns_.end();) {
            if (std::find(urls.begin(), urls.end(), (*it)->url) == urls.end()) {
                (*it)->stop = true;
                drop.push_back(*it);
                it = conns_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto& u : urls) {
            bool have = std::any_of(conns_.begin(), conns_.end(), [&](auto& c) { return c->url == u; });
            if (have) continue;
            auto c = std::make_shared<Conn>();
            c->url = u;
            try {
                c->th = std::thread([this, c] { run(c); });
            } catch (const std::system_error&) {
                // Out of memory for another thread: skip this relay rather than crash.
                continue;
            }
            conns_.push_back(c);
        }
    }
    for (auto& c : drop)
        if (c->th.joinable()) c->th.join();
}

std::vector<std::string> RelayPool::relays() const {
    std::lock_guard<std::mutex> l(mu_);
    std::vector<std::string> v;
    for (auto& c : conns_) v.push_back(c->url);
    return v;
}

static std::string req_msg(const std::string& id, const std::string& filter) {
    return "[\"REQ\"," + json_escape(id) + "," + filter + "]";
}

void RelayPool::subscribe(const std::string& id, const std::string& filter) {
    std::lock_guard<std::mutex> l(mu_);
    subs_[id] = filter;
    for (auto& c : conns_) {
        std::lock_guard<std::mutex> l2(c->mu);
        c->outbox.push_back(req_msg(id, filter));
    }
}

void RelayPool::unsubscribe(const std::string& id) {
    std::lock_guard<std::mutex> l(mu_);
    subs_.erase(id);
    for (auto& c : conns_) {
        std::lock_guard<std::mutex> l2(c->mu);
        c->outbox.push_back("[\"CLOSE\"," + json_escape(id) + "]");
    }
}

void RelayPool::publish(const Event& e) {
    std::string m = "[\"EVENT\"," + e.to_json() + "]";
    std::lock_guard<std::mutex> l(mu_);
    for (auto& c : conns_) {
        std::lock_guard<std::mutex> l2(c->mu);
        if (c->outbox.size() < 200) c->outbox.push_back(m);
    }
}

std::vector<RelayStatus> RelayPool::status() const {
    std::lock_guard<std::mutex> l(mu_);
    std::vector<RelayStatus> v;
    for (auto& c : conns_) {
        std::lock_guard<std::mutex> l2(c->mu);
        v.push_back({c->url, c->connected.load(), c->last_error});
    }
    return v;
}

bool RelayPool::any_connected() const {
    std::lock_guard<std::mutex> l(mu_);
    return std::any_of(conns_.begin(), conns_.end(), [](auto& c) { return c->connected.load(); });
}

size_t RelayPool::connected_count() const {
    std::lock_guard<std::mutex> l(mu_);
    return size_t(std::count_if(conns_.begin(), conns_.end(), [](auto& c) { return c->connected.load(); }));
}

void RelayPool::dispatch(Conn& c, const std::string& msg) {
    Json j = json_parse(msg);
    if (!j || !cJSON_IsArray(j.get())) return;
    const cJSON* t = cJSON_GetArrayItem(j.get(), 0);
    if (!cJSON_IsString(t)) return;
    std::string type = t->valuestring;
    if (type == "EVENT") {
        const cJSON* sid = cJSON_GetArrayItem(j.get(), 1);
        const cJSON* ev = cJSON_GetArrayItem(j.get(), 2);
        Event e;
        if (!cJSON_IsString(sid) || !Event::from_cjson(ev, e)) return;
        {
            std::lock_guard<std::mutex> l(seen_mu_);
            if (std::find(seen_.begin(), seen_.end(), e.id) != seen_.end()) return;
            seen_[seen_pos_++ % seen_.size()] = e.id;
        }
        if (!e.verify()) {
            T5LOG("relay", "%s: dropped event with bad signature", c.url.c_str());
            return;
        }
        if (on_event_) on_event_(c.url, sid->valuestring, e);
    } else if (type == "NOTICE" || type == "CLOSED") {
        const cJSON* m = cJSON_GetArrayItem(j.get(), type == "NOTICE" ? 1 : 2);
        T5LOG("relay", "%s %s: %s", c.url.c_str(), type.c_str(), cJSON_IsString(m) ? m->valuestring : "");
    } else if (type == "OK") {
        const cJSON* id = cJSON_GetArrayItem(j.get(), 1);
        const cJSON* ok = cJSON_GetArrayItem(j.get(), 2);
        const cJSON* m = cJSON_GetArrayItem(j.get(), 3);
        std::string msg = cJSON_IsString(m) ? m->valuestring : "";
        bool is_auth = false;
        if (cJSON_IsString(id)) {
            std::lock_guard<std::mutex> l(c.mu);
            is_auth = !c.auth_id.empty() && c.auth_id == id->valuestring;
        }
        if (is_auth) {
            if (cJSON_IsFalse(ok))
                T5LOG("relay", "%s refused login (%s); using it without login", c.url.c_str(), msg.c_str());
            else
                T5LOG("relay", "%s: logged in", c.url.c_str());
            return;
        }
        if (cJSON_IsFalse(ok)) T5LOG("relay", "%s rejected event: %s", c.url.c_str(), msg.c_str());
        if (on_ok_ && cJSON_IsString(id)) on_ok_(c.url, id->valuestring, cJSON_IsTrue(ok), msg);
    } else if (type == "EOSE") {
        const cJSON* sid = cJSON_GetArrayItem(j.get(), 1);
        if (on_eose_ && cJSON_IsString(sid)) on_eose_(c.url, sid->valuestring);
    } else if (type == "AUTH") {
        const cJSON* ch = cJSON_GetArrayItem(j.get(), 1);
        Event a;
        {
            // Log in once per connection. Answering every challenge (and
            // resubscribing each time) loops forever on relays that refuse
            // the login and then challenge again.
            std::lock_guard<std::mutex> l(c.mu);
            if (c.auth_sent) return;
            c.auth_sent = true;
        }
        if (!on_auth_ || !cJSON_IsString(ch) || !on_auth_(c.url, ch->valuestring, a)) return;
        // Authenticate, then ask again for anything the relay refused before.
        std::lock_guard<std::mutex> l(mu_);
        std::lock_guard<std::mutex> l2(c.mu);
        c.auth_id = a.id;
        c.outbox.push_front("[\"AUTH\"," + a.to_json() + "]");
        for (auto& s : subs_) c.outbox.push_back(req_msg(s.first, s.second));
    }
}

void RelayPool::run(std::shared_ptr<Conn> c) {
    WsClient ws;
    uint32_t backoff = 1000;
    // Log a failing relay once, then only when the reason changes or every
    // 10th try, so a relay that is down doesn't flood the console.
    std::string logged_err;
    unsigned fails = 0;
    while (!c->stop) {
        std::string err;
        if (!ws.connect(c->url, 10000, err)) {
            {
                std::lock_guard<std::mutex> l(c->mu);
                c->last_error = err;
            }
            ++fails;
            if (err != logged_err || fails % 10 == 0) {
                T5LOG("relay", "%s: %s (try %u, retry in %us)", c->url.c_str(), err.c_str(), fails,
                      unsigned(backoff / 1000));
                logged_err = err;
            }
            for (uint32_t w = 0; w < backoff && !c->stop; w += 100) platform_sleep_ms(100);
            backoff = std::min<uint32_t>(backoff * 2, 60000);
            continue;
        }
        backoff = 1000;
        c->connected = true;
        {
            std::lock_guard<std::mutex> l(c->mu);
            c->last_error.clear();
            c->auth_sent = false;
            c->auth_id.clear();
            // Replay subscriptions first; drop stale REQ/CLOSE from the outbox.
            std::deque<std::string> keep;
            for (auto& m : c->outbox)
                if (m.rfind("[\"EVENT\"", 0) == 0) keep.push_back(m);
            c->outbox.swap(keep);
        }
        {
            std::lock_guard<std::mutex> l(mu_);
            for (auto& s : subs_) ws.send_text(req_msg(s.first, s.second));
        }
        if (fails)
            T5LOG("relay", "%s: connected after %u failed tries", c->url.c_str(), fails);
        else
            T5LOG("relay", "%s: connected", c->url.c_str());
        fails = 0;
        logged_err.clear();
        uint64_t last_rx = platform_millis();
        while (!c->stop && ws.is_open()) {
            for (;;) {
                std::string m;
                {
                    std::lock_guard<std::mutex> l(c->mu);
                    if (c->outbox.empty()) break;
                    m = std::move(c->outbox.front());
                    c->outbox.pop_front();
                }
                if (!ws.send_text(m)) break;
            }
            std::string in;
            int r = ws.recv_text(in, 100);
            if (r == 1) {
                last_rx = platform_millis();
                dispatch(*c, in);
            } else if (r < 0) {
                break;
            } else if (platform_millis() - last_rx > 120000) {
                // Quiet for 2 minutes: reconnect to detect dead links.
                break;
            }
        }
        ws.close();
        c->connected = false;
        if (!c->stop) T5LOG("relay", "%s: disconnected", c->url.c_str());
    }
}

}  // namespace t5
