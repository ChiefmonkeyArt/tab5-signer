#include "t5/dm.h"
#include "t5/fips.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <set>
#include <thread>

#include "t5/crypto.h"
#include "t5/json.h"
#include "t5/keys.h"
#include "t5/nip19.h"
#include "t5/nip44.h"
#include "t5/platform.h"

namespace t5 {

// ------------------------------------------------------------------ NIP-59

namespace nip59 {

Identity from_signer(Signer& s) {
    Identity id;
    id.pub = s.user_pubkey();
    id.sign = [&s](Event& e) { return s.sign_local(e); };
    id.encrypt = [&s](const Key32& p, const std::string& in, std::string& out) {
        return s.nip44_encrypt_local(p, in, out);
    };
    id.decrypt = [&s](const Key32& p, const std::string& in, std::string& out) {
        return s.nip44_decrypt_local(p, in, out);
    };
    return id;
}

Event rumor(const Key32& me, int kind, const std::vector<Tag>& tags, const std::string& content) {
    Event e;
    e.pubkey = to_hex(me.data(), 32);
    e.created_at = platform_unix_time();
    e.kind = kind;
    e.tags = tags;
    e.content = content;
    Key32 id = e.compute_id();
    e.id = to_hex(id.data(), 32);
    return e;
}

// Up to two days in the past, so relays can't line messages up by time.
static int64_t fuzzed_now() {
    uint32_t r;
    platform_random(reinterpret_cast<uint8_t*>(&r), sizeof r);
    return platform_unix_time() - int64_t(r % (2 * 24 * 3600));
}

bool wrap(const Identity& me, const Event& rumor, const Key32& to, Event& out, std::string& err,
          const std::vector<Tag>& extra) {
    Event seal;
    seal.kind = 13;
    seal.created_at = fuzzed_now();
    if (!me.encrypt(to, rumor.to_json(), seal.content) || !me.sign(seal)) {
        err = "could not seal the message (locked?)";
        return false;
    }
    Secret32 eph;
    Key32 ck;
    do {
        platform_random(eph.k.data(), 32);
    } while (!seckey_valid(eph.k));
    Event gift;
    gift.kind = 1059;
    gift.created_at = fuzzed_now();
    gift.tags = {{"p", to_hex(to.data(), 32)}};
    for (auto& t : extra) gift.tags.push_back(t);
    bool ok = nip44::conversation_key(eph.k, to, ck) && nip44::encrypt(ck, seal.to_json(), gift.content) &&
              gift.sign(eph.k);
    secure_zero(ck.data(), 32);
    if (!ok) {
        err = "could not wrap the message";
        return false;
    }
    out = gift;
    return true;
}

bool unwrap(const Identity& me, const Event& gift, Event& rumor, std::string& err) {
    Key32 wp, sp;
    std::string seal_json, rumor_json;
    if (gift.kind != 1059 || !from_hex32(gift.pubkey, wp) || !me.decrypt(wp, gift.content, seal_json)) {
        err = "not for us";
        return false;
    }
    Event seal;
    if (!Event::from_json(seal_json, seal) || seal.kind != 13 || !seal.verify()) {
        err = "bad seal";
        return false;
    }
    if (!from_hex32(seal.pubkey, sp) || !me.decrypt(sp, seal.content, rumor_json) ||
        !Event::from_json(rumor_json, rumor)) {
        err = "bad rumor";
        return false;
    }
    // The seal's signer is the real sender; the rumor must say the same.
    if (rumor.pubkey != seal.pubkey) {
        err = "sender mismatch";
        return false;
    }
    Key32 id = rumor.compute_id();
    if (rumor.id != to_hex(id.data(), 32)) {
        err = "bad rumor id";
        return false;
    }
    return true;
}

}  // namespace nip59

// ------------------------------------------------------------------ store

static const char* kAad = "t5-msg-v1";
static const size_t kKeepPerThread = 200;
static const std::vector<std::string> kLookupRelays = {"wss://purplepag.es", "wss://relay.damus.io", "wss://nos.lol"};

struct Messenger::Impl {
    Storage& st;
    Signer& signer;
    nip59::Identity me;
    std::string me_hex;
    mutable std::recursive_mutex mu;
    bool open = false;
    Key32 key{};

    struct Thread {
        std::string name;  // people: from their profile; groups: the subject
        int64_t read_at = 0, name_at = 0;
        std::vector<std::string> members;  // groups only, sorted, without me
        std::vector<DmMessage> msgs;
    };
    std::map<std::string, std::string> names;  // group members' profile names
    std::map<std::string, int64_t> names_at;
    std::map<std::string, Thread> threads;
    std::set<std::string> seen;
    std::set<std::string> signal_seen;  // call signals, in memory only
    std::vector<std::string> relays;
    bool published = false;
    int64_t since = 0;
    std::map<std::string, std::vector<std::string>> peer_relays;
    Fips* fips = nullptr;
    // 0 failed, 1 a relay took it, 2 their FIPS node took it.
    int deliver(const std::string& to, const Event& gift);
    bool send(const std::string& peer, const std::string& text, const std::string& subject, std::string& err);

    std::unique_ptr<RelayPool> inbox, lookup;

    // Blocking queries and publish acknowledgements.
    std::mutex qmu;
    std::condition_variable qcv;
    std::map<std::string, std::vector<Event>> qevents;
    std::map<std::string, int> qeose;
    std::map<std::string, int> oks;  // event id -> 1 accepted, -1 refused
    uint32_t qn = 0;

    // Background worker for profile lookups.
    std::thread worker;
    std::atomic<bool> stop{false};
    std::deque<std::string> want_names;
    std::set<std::string> asked;  // want_name: once per session
    std::condition_variable_any wcv;

    std::function<void()>* on_change = nullptr;
    std::function<void(const Event&)>* on_signal = nullptr;

    Impl(Storage& s, Signer& g) : st(s), signer(g) {}

    void changed() {
        if (on_change && *on_change) (*on_change)();
    }

    bool store(const std::string& k, const std::string& plain) {
        Bytes iv = random_bytes(12), ct;
        uint8_t tag[16];
        if (!aes256_gcm_encrypt(key.data(), iv.data(), reinterpret_cast<const uint8_t*>(kAad), strlen(kAad),
                                Bytes(plain.begin(), plain.end()), ct, tag))
            return false;
        Bytes blob = iv;
        blob.insert(blob.end(), tag, tag + 16);
        blob.insert(blob.end(), ct.begin(), ct.end());
        return st.put(k, blob);
    }
    bool load(const std::string& k, std::string& out) {
        Bytes b, pt;
        if (!st.get(k, b) || b.size() < 28) return false;
        if (!aes256_gcm_decrypt(key.data(), b.data(), reinterpret_cast<const uint8_t*>(kAad), strlen(kAad),
                                Bytes(b.begin() + 28, b.end()), b.data() + 12, pt))
            return false;
        out.assign(pt.begin(), pt.end());
        secure_zero(pt.data(), pt.size());
        return true;
    }
    static std::string tkey(const std::string& peer) {
        return is_group_id(peer) ? "msg.t.g" + peer.substr(2, 7) : "msg.t." + peer.substr(0, 8);
    }
    std::string group_id(std::vector<std::string> others) const {
        others.push_back(me_hex);
        std::sort(others.begin(), others.end());
        std::string all;
        for (auto& m : others) all += m + ",";
        Key32 h = sha256(all);
        return "g:" + to_hex(h.data(), 16);
    }

    void save_index() {
        Json j(cJSON_CreateObject());
        cJSON_AddNumberToObject(j.get(), "since", double(since));
        cJSON_AddBoolToObject(j.get(), "published", published);
        cJSON* r = cJSON_AddArrayToObject(j.get(), "relays");
        for (auto& u : relays) cJSON_AddItemToArray(r, cJSON_CreateString(u.c_str()));
        cJSON* t = cJSON_AddArrayToObject(j.get(), "threads");
        for (auto& kv : threads) {
            cJSON* o = cJSON_CreateObject();
            cJSON_AddStringToObject(o, "peer", kv.first.c_str());
            cJSON_AddStringToObject(o, "name", kv.second.name.c_str());
            cJSON_AddNumberToObject(o, "read", double(kv.second.read_at));
            cJSON_AddNumberToObject(o, "name_at", double(kv.second.name_at));
            if (!kv.second.members.empty()) {
                cJSON* m = cJSON_AddArrayToObject(o, "members");
                for (auto& x : kv.second.members) cJSON_AddItemToArray(m, cJSON_CreateString(x.c_str()));
            }
            cJSON_AddItemToArray(t, o);
        }
        cJSON* n = cJSON_AddArrayToObject(j.get(), "names");
        for (auto& kv : names) {
            cJSON* o = cJSON_CreateObject();
            cJSON_AddStringToObject(o, "pk", kv.first.c_str());
            cJSON_AddStringToObject(o, "name", kv.second.c_str());
            cJSON_AddNumberToObject(o, "at", double(names_at[kv.first]));
            cJSON_AddItemToArray(n, o);
        }
        store("msg.idx", json_print(j.get()));
    }
    void save_thread(const std::string& peer) {
        auto it = threads.find(peer);
        if (it == threads.end()) return;
        auto& m = it->second.msgs;
        if (m.size() > kKeepPerThread) m.erase(m.begin(), m.end() - kKeepPerThread);
        Json j(cJSON_CreateObject());
        cJSON_AddStringToObject(j.get(), "peer", peer.c_str());
        cJSON* a = cJSON_AddArrayToObject(j.get(), "msgs");
        for (auto& x : m) {
            cJSON* o = cJSON_CreateObject();
            cJSON_AddStringToObject(o, "id", x.id.c_str());
            cJSON_AddNumberToObject(o, "at", double(x.at));
            cJSON_AddBoolToObject(o, "mine", x.mine);
            if (!x.from.empty() && is_group_id(peer)) cJSON_AddStringToObject(o, "from", x.from.c_str());
            cJSON_AddStringToObject(o, "text", x.text.c_str());
            cJSON_AddNumberToObject(o, "state", x.state == 0 ? 2 : x.state);  // unsent at shutdown = failed
            if (x.fips) cJSON_AddBoolToObject(o, "fips", true);
            cJSON_AddItemToArray(a, o);
        }
        store(tkey(peer), json_print(j.get()));
    }
    void load_all() {
        threads.clear();
        seen.clear();
        names.clear();
        names_at.clear();
        std::string s;
        if (!load("msg.idx", s)) return;
        Json j = json_parse(s);
        since = int64_t(json_num(j.get(), "since"));
        published = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(j.get(), "published"));
        const cJSON* x;
        std::vector<std::string> rl;
        cJSON_ArrayForEach(x, cJSON_GetObjectItemCaseSensitive(j.get(), "relays")) if (cJSON_IsString(x))
            rl.push_back(x->valuestring);
        if (!rl.empty()) relays = rl;
        cJSON_ArrayForEach(x, cJSON_GetObjectItemCaseSensitive(j.get(), "names")) {
            std::string pk = json_str(x, "pk");
            if (pk.size() != 64) continue;
            names[pk] = json_str(x, "name");
            names_at[pk] = int64_t(json_num(x, "at"));
        }
        cJSON_ArrayForEach(x, cJSON_GetObjectItemCaseSensitive(j.get(), "threads")) {
            std::string peer = json_str(x, "peer");
            std::vector<std::string> mem;
            const cJSON* mm;
            cJSON_ArrayForEach(mm, cJSON_GetObjectItemCaseSensitive(x, "members")) if (cJSON_IsString(mm) &&
                                                                                       strlen(mm->valuestring) == 64)
                mem.push_back(mm->valuestring);
            if (is_group_id(peer)) {
                if (mem.size() < 2 || group_id(mem) != peer) continue;
            } else if (peer.size() != 64) {
                continue;
            }
            Thread& t = threads[peer];
            t.members = mem;
            t.name = json_str(x, "name");
            t.read_at = int64_t(json_num(x, "read"));
            t.name_at = int64_t(json_num(x, "name_at"));
            std::string ts;
            if (!load(tkey(peer), ts)) continue;
            Json tj = json_parse(ts);
            if (json_str(tj.get(), "peer") != peer) continue;
            const cJSON* m;
            cJSON_ArrayForEach(m, cJSON_GetObjectItemCaseSensitive(tj.get(), "msgs")) {
                DmMessage d;
                d.id = json_str(m, "id");
                d.at = int64_t(json_num(m, "at"));
                d.mine = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(m, "mine"));
                d.from = d.mine ? me_hex : json_str(m, "from", peer);
                d.text = json_str(m, "text");
                d.state = int(json_num(m, "state", 1));
                d.fips = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(m, "fips"));
                seen.insert(d.id);
                t.msgs.push_back(d);
            }
        }
    }

    // -------------------------------------------------------------- network

    void setup_pool(RelayPool& p) {
        p.on_event([this](const std::string&, const std::string& sid, const Event& e) {
            if (sid == "dm-inbox") {
                on_gift(e);
                return;
            }
            std::lock_guard<std::mutex> l(qmu);
            auto it = qevents.find(sid);
            if (it != qevents.end()) it->second.push_back(e);
            qcv.notify_all();
        });
        p.on_eose([this](const std::string&, const std::string& sid) {
            std::lock_guard<std::mutex> l(qmu);
            if (qeose.count(sid)) qeose[sid]++;
            qcv.notify_all();
        });
        p.on_ok([this](const std::string&, const std::string& id, bool ok, const std::string&) {
            std::lock_guard<std::mutex> l(qmu);
            auto it = oks.find(id);
            if (it != oks.end() && it->second != 1) it->second = ok ? 1 : -1;
            qcv.notify_all();
        });
        p.on_auth([this](const std::string& relay, const std::string& challenge, Event& out) {
            out = Event{};
            out.kind = 22242;
            out.created_at = platform_unix_time();
            out.tags = {{"relay", relay}, {"challenge", challenge}};
            return signer.sign_local(out);
        });
    }

    // Asks `pool` and waits for every relay to finish (or `ms`).
    std::vector<Event> query(RelayPool& p, const std::string& filter, int ms) {
        std::string sid;
        {
            std::lock_guard<std::mutex> l(qmu);
            sid = "q" + std::to_string(++qn);
            qevents[sid];
            qeose[sid] = 0;
        }
        p.subscribe(sid, filter);
        std::vector<Event> out;
        {
            std::unique_lock<std::mutex> l(qmu);
            // Done when every connected relay has answered (relays that are
            // down never will; give them until the timeout).
            qcv.wait_for(l, std::chrono::milliseconds(ms), [&] {
                return stop || (qeose[sid] >= 1 && size_t(qeose[sid]) >= p.connected_count());
            });
            out = qevents[sid];
            qevents.erase(sid);
            qeose.erase(sid);
        }
        p.unsubscribe(sid);
        return out;
    }

    // Newest replaceable event of `kind` by `author`.
    bool latest(int kind, const std::string& author, Event& out) {
        std::string f = "{\"kinds\":[" + std::to_string(kind) + "],\"authors\":[\"" + author + "\"],\"limit\":3}";
        auto evs = query(*lookup, f, 5000);
        auto more = query(*inbox, f, 3000);
        evs.insert(evs.end(), more.begin(), more.end());
        bool got = false;
        for (auto& e : evs)
            if (e.pubkey == author && e.kind == kind && (!got || e.created_at > out.created_at)) {
                out = e;
                got = true;
            }
        return got;
    }

    static std::vector<std::string> relay_tags(const Event& e) {
        std::vector<std::string> v;
        for (auto& t : e.tags)
            if (t.size() >= 2 && t[0] == "relay" && (t[1].rfind("wss://", 0) == 0 || t[1].rfind("ws://", 0) == 0) &&
                std::find(v.begin(), v.end(), t[1]) == v.end())
                v.push_back(t[1]);
        return v;
    }

    // Publishes and waits for one relay to accept.
    bool publish_wait(RelayPool& p, const Event& e, int ms) {
        {
            std::lock_guard<std::mutex> l(qmu);
            oks[e.id] = 0;
        }
        p.publish(e);
        std::unique_lock<std::mutex> l(qmu);
        qcv.wait_for(l, std::chrono::milliseconds(ms), [&] { return stop || oks[e.id] == 1; });
        bool ok = oks[e.id] == 1;
        oks.erase(e.id);
        return ok;
    }

    void on_gift(const Event& gift) {
        Event r;
        std::string err;
        if (!nip59::unwrap(me, gift, r, err)) {
            T5LOG("dm", "skipped a gift wrap: %s", err.c_str());
            return;
        }
        if (r.kind == 25050) {
            // A call signal. The same wrap can come over FIPS and relays.
            std::function<void(const Event&)> cb;
            {
                std::lock_guard<std::recursive_mutex> l(mu);
                if (!open || r.pubkey == me_hex || signal_seen.count(r.id)) return;
                if (signal_seen.size() > 500) signal_seen.clear();
                signal_seen.insert(r.id);
                if (on_signal) cb = *on_signal;
            }
            if (cb) cb(r);
            return;
        }
        if (r.kind != 14 && r.kind != 15) return;
        std::vector<std::string> others;
        for (auto& t : r.tags)
            if (t.size() >= 2 && t[0] == "p" && t[1] != me_hex &&
                std::find(others.begin(), others.end(), t[1]) == others.end())
                others.push_back(t[1]);
        bool mine = r.pubkey == me_hex;
        // Everyone in the room except me: the sender plus every p tag.
        if (!mine && std::find(others.begin(), others.end(), r.pubkey) == others.end()) others.push_back(r.pubkey);
        std::sort(others.begin(), others.end());
        for (auto& o : others)
            if (o.size() != 64) return;
        if (others.size() > kMaxGroupMembers) {
            T5LOG("dm", "skipped a group message with %u people", unsigned(others.size()));
            return;
        }
        bool group = others.size() > 1;
        std::string peer = group ? group_id(others) : others.empty() ? me_hex : others[0];
        std::string subject = r.tag_value("subject");
        if (subject.size() > 64) subject = subject.substr(0, 64);
        DmMessage m;
        m.id = r.id;
        m.from = r.pubkey;
        m.at = r.created_at;
        m.mine = mine;
        m.state = 1;
        m.text = r.kind == 14 ? r.content : "[file] " + r.content;
        if (m.text.size() > 4000) m.text = m.text.substr(0, 4000) + "…";
        bool new_thread;
        {
            std::lock_guard<std::recursive_mutex> l(mu);
            if (!open || seen.count(m.id)) return;
            seen.insert(m.id);
            new_thread = !threads.count(peer);
            Thread& th = threads[peer];
            if (group) {
                th.members = others;
                // Newest subject wins (NIP-17).
                if (!subject.empty() && r.created_at >= th.name_at) {
                    th.name = subject;
                    th.name_at = r.created_at;
                    save_index();
                }
            }
            auto& msgs = th.msgs;
            auto pos = std::upper_bound(msgs.begin(), msgs.end(), m,
                                        [](const DmMessage& a, const DmMessage& b) { return a.at < b.at; });
            msgs.insert(pos, m);
            save_thread(peer);
            if (new_thread) save_index();
        }
        if (new_thread) {
            if (group)
                for (auto& o : others) want_name(o);
            else
                want_name(peer);
        }
        changed();
    }

    void want_name(const std::string& peer) {
        std::lock_guard<std::recursive_mutex> l(mu);
        want_names.push_back(peer);
        wcv.notify_all();
    }

    void work() {
        // Our own message relays: listen there too, and remember they exist.
        Event mine;
        if (!stop && latest(10050, me_hex, mine)) {
            auto rl = relay_tags(mine);
            std::lock_guard<std::recursive_mutex> l(mu);
            if (open && !rl.empty()) {
                for (auto& u : relays)
                    if (rl.size() < 4 && std::find(rl.begin(), rl.end(), u) == rl.end()) rl.push_back(u);
                rl.resize(std::min<size_t>(rl.size(), 4));
                relays = rl;
                published = true;
                inbox->set_relays(relays);
                save_index();
            }
            changed();
        }
        while (!stop) {
            std::string peer;
            {
                std::unique_lock<std::recursive_mutex> l(mu);
                wcv.wait_for(l, std::chrono::seconds(5), [&] { return stop || !want_names.empty(); });
                if (stop) return;
                if (want_names.empty()) continue;
                peer = want_names.front();
                want_names.pop_front();
            }
            Event p;
            if (!latest(0, peer, p)) continue;
            Json j = json_parse(p.content);
            std::string name = json_str(j.get(), "display_name");
            if (name.empty()) name = json_str(j.get(), "name");
            if (name.size() > 48) name = name.substr(0, 48);
            {
                std::lock_guard<std::recursive_mutex> l(mu);
                if (!open) continue;
                bool any = false;
                auto it = threads.find(peer);
                if (it != threads.end() && p.created_at > it->second.name_at) {
                    it->second.name = name;
                    it->second.name_at = p.created_at;
                    any = true;
                }
                if (p.created_at > names_at[peer]) {  // for showing who said what in groups
                    names[peer] = name;
                    names_at[peer] = p.created_at;
                    any = true;
                }
                if (!any) continue;
                save_index();
            }
            changed();
        }
    }
};

Messenger::Messenger(Storage& st, Signer& signer) : d_(new Impl(st, signer)) {
    d_->on_change = &on_change;
    d_->on_signal = &on_signal;
}
Messenger::~Messenger() {
    set_fips(nullptr);
    close();
}

bool Messenger::open(const std::vector<std::string>& relays, std::string& err,
                     const std::vector<std::string>& lookup) {
    {
        std::lock_guard<std::recursive_mutex> l(d_->mu);
        if (d_->open) return true;
        if (!d_->signer.derive_app_key("messages", d_->key)) {
            err = "unlock the device first";
            return false;
        }
        d_->me = nip59::from_signer(d_->signer);
        d_->me_hex = to_hex(d_->me.pub.data(), 32);
        d_->relays = relays;
        d_->published = false;
        d_->since = 0;
        d_->open = true;
        d_->load_all();
        d_->stop = false;
        d_->inbox.reset(new RelayPool());
        d_->lookup.reset(new RelayPool());
        d_->setup_pool(*d_->inbox);
        d_->setup_pool(*d_->lookup);
    }
    // Gift wraps are back-dated up to two days, so look a little further back.
    int64_t now = platform_unix_time();
    int64_t from = d_->since ? d_->since - 3 * 24 * 3600 : now - 30 * 24 * 3600;
    d_->inbox->subscribe("dm-inbox", "{\"kinds\":[1059],\"#p\":[\"" + d_->me_hex + "\"],\"since\":" +
                                         std::to_string(from) + ",\"limit\":500}");
    d_->inbox->set_relays(d_->relays);
    d_->lookup->set_relays(lookup.empty() ? kLookupRelays : lookup);
    {
        std::lock_guard<std::recursive_mutex> l(d_->mu);
        d_->since = now;
        d_->save_index();
        for (auto& kv : d_->threads) {
            if (is_group_id(kv.first)) {
                for (auto& m : kv.second.members)
                    if (!d_->names.count(m) || d_->names[m].empty()) d_->want_names.push_back(m);
            } else if (kv.second.name.empty()) {
                d_->want_names.push_back(kv.first);
            }
        }
    }
    d_->worker = std::thread([this] { d_->work(); });
    return true;
}

void Messenger::close() {
    {
        std::lock_guard<std::recursive_mutex> l(d_->mu);
        if (!d_->open) return;
        d_->stop = true;
        d_->wcv.notify_all();
    }
    d_->qcv.notify_all();
    if (d_->worker.joinable()) d_->worker.join();
    if (d_->inbox) d_->inbox->stop();
    if (d_->lookup) d_->lookup->stop();
    std::lock_guard<std::recursive_mutex> l(d_->mu);
    for (auto& kv : d_->threads)
        for (auto& m : kv.second.msgs)
            if (m.state == 0) m.state = 2;
    d_->open = false;
    d_->threads.clear();
    d_->seen.clear();
    d_->want_names.clear();
    d_->asked.clear();
    secure_zero(d_->key.data(), 32);
}

bool Messenger::is_open() const {
    std::lock_guard<std::recursive_mutex> l(d_->mu);
    return d_->open;
}

std::vector<DmThread> Messenger::threads() const {
    std::lock_guard<std::recursive_mutex> l(d_->mu);
    std::vector<DmThread> v;
    for (auto& kv : d_->threads) {
        DmThread t;
        t.peer = kv.first;
        t.group = is_group_id(kv.first);
        t.members = kv.second.members;
        t.name = name_of(kv.first);
        if (!kv.second.msgs.empty()) {
            t.last_text = kv.second.msgs.back().text;
            t.last_at = kv.second.msgs.back().at;
        }
        for (auto& m : kv.second.msgs)
            if (!m.mine && m.at > kv.second.read_at) t.unread++;
        v.push_back(t);
    }
    std::sort(v.begin(), v.end(), [](const DmThread& a, const DmThread& b) { return a.last_at > b.last_at; });
    return v;
}

std::vector<DmMessage> Messenger::messages(const std::string& peer) const {
    std::lock_guard<std::recursive_mutex> l(d_->mu);
    auto it = d_->threads.find(peer);
    return it == d_->threads.end() ? std::vector<DmMessage>{} : it->second.msgs;
}

void Messenger::mark_read(const std::string& peer) {
    std::lock_guard<std::recursive_mutex> l(d_->mu);
    auto it = d_->threads.find(peer);
    if (it == d_->threads.end() || it->second.msgs.empty()) return;
    int64_t last = it->second.msgs.back().at;
    if (last <= it->second.read_at) return;
    it->second.read_at = last;
    d_->save_index();
}

int Messenger::unread_total() const {
    int n = 0;
    for (auto& t : threads()) n += t.unread;
    return n;
}

void Messenger::want_name(const std::string& peer) {
    {
        std::lock_guard<std::recursive_mutex> l(d_->mu);
        if (!d_->open || peer == d_->me_hex || !d_->asked.insert(peer).second) return;
        auto n = d_->names.find(peer);
        if (n != d_->names.end() && !n->second.empty()) return;
    }
    d_->want_name(peer);
}

std::string Messenger::name_of(const std::string& peer) const {
    std::lock_guard<std::recursive_mutex> l(d_->mu);
    if (peer == d_->me_hex) return "Note to self";
    auto it = d_->threads.find(peer);
    if (is_group_id(peer)) {
        if (it == d_->threads.end()) return "Group";
        if (!it->second.name.empty()) return it->second.name;
        // "Alice, Bob +2"
        std::string s;
        size_t shown = 0;
        for (auto& m : it->second.members) {
            if (shown == 2) break;
            auto n = d_->names.find(m);
            Key32 k;
            std::string one = n != d_->names.end() && !n->second.empty() ? n->second
                              : from_hex32(m, k)                         ? short_npub(k)
                                                                         : m.substr(0, 8);
            s += (shown++ ? ", " : "") + one;
        }
        if (it->second.members.size() > shown) s += " +" + std::to_string(it->second.members.size() - shown);
        return s;
    }
    if (it == d_->threads.end()) {
        auto n = d_->names.find(peer);
        if (n != d_->names.end() && !n->second.empty()) return n->second;
    }
    if (it != d_->threads.end() && !it->second.name.empty()) return it->second.name;
    Key32 k;
    return from_hex32(peer, k) ? short_npub(k) : peer;
}

bool Messenger::add_contact(const std::string& who, std::string& peer, std::string& err) {
    std::string s = who;
    while (!s.empty() && isspace(uint8_t(s.back()))) s.pop_back();
    while (!s.empty() && isspace(uint8_t(s.front()))) s.erase(0, 1);
    if (s.rfind("nostr:", 0) == 0) s = s.substr(6);
    Key32 k;
    if (!parse_pubkey(s, k) || !xonly_valid(k)) {
        err = "Not a Nostr public key (npub)";
        return false;
    }
    peer = to_hex(k.data(), 32);
    std::lock_guard<std::recursive_mutex> l(d_->mu);
    if (!d_->open) {
        err = "locked";
        return false;
    }
    if (!d_->threads.count(peer)) {
        d_->threads[peer];
        d_->save_thread(peer);
        d_->save_index();
        d_->want_name(peer);
    }
    return true;
}

void Messenger::forget(const std::string& peer) {
    std::lock_guard<std::recursive_mutex> l(d_->mu);
    if (!d_->threads.erase(peer)) return;
    d_->st.erase(Impl::tkey(peer));
    d_->save_index();
}

// Publishes one gift wrap where `to` reads messages (their kind 10050), else
// on our own relays.
int Messenger::Impl::deliver(const std::string& to, const Event& gift) {
    Fips* f;
    {
        std::lock_guard<std::recursive_mutex> l(mu);
        f = fips;
    }
    if (f && to != me_hex && f->state() == Fips::Up) {
        if (f->send(to, gift.to_json(), 8000)) {
            T5LOG("dm", "delivered over FIPS");
            return 2;
        }
        T5LOG("dm", "FIPS did not reach them, using relays");
    }
    std::vector<std::string> theirs;
    {
        std::lock_guard<std::recursive_mutex> l(mu);
        auto it = peer_relays.find(to);
        if (it != peer_relays.end()) theirs = it->second;
    }
    if (theirs.empty() && to != me_hex) {
        Event e;
        if (latest(10050, to, e)) theirs = relay_tags(e);
        if (theirs.size() > 3) theirs.resize(3);
        std::lock_guard<std::recursive_mutex> l(mu);
        if (!theirs.empty()) peer_relays[to] = theirs;
    }
    if (theirs.empty()) return publish_wait(*inbox, gift, 10000) ? 1 : 0;
    RelayPool out;
    setup_pool(out);
    out.set_relays(theirs);
    bool ok = publish_wait(out, gift, 10000);
    out.stop();
    return ok ? 1 : 0;
}

bool Messenger::send_signal(const std::string& to, const Event& rumor, int wrap_kind, std::string& err) {
    Key32 k;
    if (!from_hex32(to, k) || to == d_->me_hex) {
        err = "bad recipient";
        return false;
    }
    Event gift;
    std::vector<Tag> extra = {{"k", std::to_string(wrap_kind)},
                              {"expiration", std::to_string(platform_unix_time() + 60)}};
    if (!nip59::wrap(d_->me, rumor, k, gift, err, extra)) return false;
    if (d_->deliver(to, gift) == 0) {
        err = "couldn't reach their relays";
        return false;
    }
    return true;
}

bool Messenger::is_contact(const std::string& peer) const {
    std::lock_guard<std::recursive_mutex> l(d_->mu);
    // Someone you've written to, not just anyone who wrote to you.
    auto it = d_->threads.find(peer);
    if (it == d_->threads.end() || is_group_id(peer)) return false;
    for (auto& m : it->second.msgs)
        if (m.mine) return true;
    return false;
}

void Messenger::set_fips(Fips* f) {
    Fips* old;
    {
        std::lock_guard<std::recursive_mutex> l(d_->mu);
        old = d_->fips;
        d_->fips = f;
    }
    if (old && old != f) old->set_on_message(nullptr);
    if (!f) return;
    Impl* d = d_.get();
    f->set_on_message([d](const std::string& from, const std::string& bytes) {
        Event e;
        if (!Event::from_json(bytes, e) || e.kind != 1059 || !e.verify()) {
            T5LOG("dm", "ignored a FIPS message that is not a gift wrap");
            return;
        }
        T5LOG("dm", "gift wrap over FIPS from %.8s", from.empty() ? "?" : from.c_str());
        d->on_gift(e);
    });
}

bool Messenger::send(const std::string& peer, const std::string& text, std::string& err) {
    return d_->send(peer, text, "", err);
}

bool Messenger::Impl::send(const std::string& peer, const std::string& text, const std::string& subject,
                           std::string& err) {
    err.clear();
    bool group = is_group_id(peer);
    std::string sub = subject;
    Key32 to;
    if ((!group && !from_hex32(peer, to)) || text.empty()) {
        err = "nothing to send";
        return false;
    }
    Event r, gift_me;
    std::vector<std::pair<std::string, Event>> gifts;  // recipient hex, wrap
    {
        std::lock_guard<std::recursive_mutex> l(mu);
        if (!open) {
            err = "locked";
            return false;
        }
        std::vector<std::string> who;
        if (group) {
            auto it = threads.find(peer);
            if (it == threads.end() || it->second.members.size() < 2) {
                err = "No such group";
                return false;
            }
            who = it->second.members;
            // Keep the name on every message so people added later, and
            // apps that missed the rename, still show it.
            if (sub.empty()) sub = it->second.name;
        } else {
            who = {peer};
        }
        std::vector<std::vector<std::string>> tags;
        for (auto& w : who) tags.push_back({"p", w});
        if (!sub.empty()) tags.push_back({"subject", sub});
        r = nip59::rumor(me.pub, 14, tags, text);
        for (auto& w : who) {
            Key32 k;
            Event g;
            if (!from_hex32(w, k) || !nip59::wrap(me, r, k, g, err)) return false;
            gifts.push_back({w, g});
        }
        if (peer != me_hex && !nip59::wrap(me, r, me.pub, gift_me, err)) return false;
        DmMessage m;
        m.id = r.id;
        m.from = me_hex;
        m.at = r.created_at;
        m.mine = true;
        m.text = text;
        m.state = 0;
        seen.insert(r.id);
        Thread& th = threads[peer];
        th.msgs.push_back(m);
        if (!subject.empty()) {
            th.name = sub;
            th.name_at = r.created_at;
        }
    }
    changed();

    // A few at a time, so a big group doesn't take minutes or all the memory.
    std::vector<int> got(gifts.size(), 0);
    for (size_t i = 0; i < gifts.size(); i += 4) {
        std::vector<std::thread> ts;
        for (size_t j = i; j < gifts.size() && j < i + 4; j++)
            ts.emplace_back([this, &gifts, &got, j] { got[j] = deliver(gifts[j].first, gifts[j].second); });
        for (auto& t : ts) t.join();
    }
    size_t n_ok = got.size() - std::count(got.begin(), got.end(), 0);
    bool ok = n_ok > 0;
    bool all_fips = ok && std::count(got.begin(), got.end(), 2) == long(got.size());
    if (ok && !gift_me.id.empty()) publish_wait(*inbox, gift_me, 8000);  // our copy, best effort
    {
        std::lock_guard<std::recursive_mutex> l(mu);
        auto it = threads.find(peer);
        if (it != threads.end()) {
            for (auto& m : it->second.msgs)
                if (m.id == r.id) {
                    m.state = ok ? 1 : 2;
                    m.fips = all_fips;
                }
            save_thread(peer);
            save_index();
        }
    }
    changed();
    if (!ok)
        err = "No relay took the message. Check Wi-Fi.";
    else if (n_ok < gifts.size())
        err = "Not delivered to " + std::to_string(gifts.size() - n_ok) + " of " + std::to_string(gifts.size()) +
              " people";
    return ok;
}

bool Messenger::create_group(const std::vector<std::string>& who, const std::string& subject, std::string& id,
                             std::string& err) {
    std::vector<std::string> others;
    for (auto& w : who) {
        std::string s = w;
        while (!s.empty() && isspace(uint8_t(s.back()))) s.pop_back();
        while (!s.empty() && isspace(uint8_t(s.front()))) s.erase(0, 1);
        if (s.rfind("nostr:", 0) == 0) s = s.substr(6);
        Key32 k;
        if (!parse_pubkey(s, k) || !xonly_valid(k)) {
            err = "Not a Nostr public key (npub)";
            return false;
        }
        others.push_back(to_hex(k.data(), 32));
    }
    std::lock_guard<std::recursive_mutex> l(d_->mu);
    if (!d_->open) {
        err = "locked";
        return false;
    }
    others.erase(std::remove(others.begin(), others.end(), d_->me_hex), others.end());
    std::sort(others.begin(), others.end());
    others.erase(std::unique(others.begin(), others.end()), others.end());
    if (others.size() < 2) {
        err = "Add at least two other people";
        return false;
    }
    if (others.size() > kMaxGroupMembers) {
        err = "Up to " + std::to_string(kMaxGroupMembers) + " people per group";
        return false;
    }
    id = d_->group_id(others);
    Impl::Thread& t = d_->threads[id];
    t.members = others;
    std::string sub = subject.substr(0, 64);
    if (!sub.empty() && t.name.empty()) {
        t.name = sub;
        t.name_at = platform_unix_time();
    }
    d_->save_thread(id);
    d_->save_index();
    for (auto& o : others) d_->want_name(o);
    return true;
}

std::vector<std::string> Messenger::members(const std::string& id) const {
    std::lock_guard<std::recursive_mutex> l(d_->mu);
    auto it = d_->threads.find(id);
    return it == d_->threads.end() ? std::vector<std::string>{} : it->second.members;
}

bool Messenger::rename_group(const std::string& id, const std::string& subject, std::string& err) {
    std::string sub = subject.substr(0, 64);
    if (!is_group_id(id) || sub.empty()) {
        err = "Give the group a name";
        return false;
    }
    return d_->send(id, "Renamed the group to \"" + sub + "\"", sub, err);
}

std::vector<std::string> Messenger::relays() const {
    std::lock_guard<std::recursive_mutex> l(d_->mu);
    return d_->relays;
}

bool Messenger::relays_published() const {
    std::lock_guard<std::recursive_mutex> l(d_->mu);
    return d_->published;
}

bool Messenger::publish_relays(std::string& err) {
    Event e;
    e.kind = 10050;
    e.created_at = platform_unix_time();
    for (auto& u : relays()) e.tags.push_back({"relay", u});
    if (!d_->signer.sign_local(e)) {
        err = "locked";
        return false;
    }
    bool a = d_->publish_wait(*d_->inbox, e, 8000);
    bool b = d_->publish_wait(*d_->lookup, e, 8000);
    if (!a && !b) {
        err = "No relay took the list. Check Wi-Fi.";
        return false;
    }
    std::lock_guard<std::recursive_mutex> l(d_->mu);
    d_->published = true;
    d_->save_index();
    return true;
}

}  // namespace t5
