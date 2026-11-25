// Torii Teams rooms: see teams.h.
#include "t5/teams.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <set>
#include <thread>

#include "t5/cordn.h"
#include "t5/cvm.h"
#include "t5/crypto.h"
#include "t5/dm.h"
#include "t5/json.h"
#include "t5/keys.h"
#include "t5/mls.h"
#include "t5/net.h"
#include "t5/nip19.h"
#include "t5/platform.h"
#ifdef ESP_PLATFORM
#include "esp_pthread.h"
#endif

namespace t5 {

namespace {

const char* kAad = "t5-teams-v1";
const size_t kKeepPerRoom = 200;
const size_t kKeepReactions = 600;

// Torii Teams kinds (src/lib/chat/kinds.ts).
enum { kText = 9, kReply = 1111, kReaction = 7, kEdit = 1010, kDelete = 5, kPoll = 1068 };
// Torii Teams ADR 0025: a device's claim (hidden room message) and the owner
// note inside it.
enum { kDeviceClaim = 1013, kDeviceNote = 27532 };
const char* const kDeviceTag = "torii-teams-device";

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\n' || s.back() == '/')) s.pop_back();
    size_t i = 0;
    while (i < s.size() && s[i] == ' ') i++;
    return s.substr(i);
}

// First "e" tag value (the message an annotation points at).
std::string target_of(const Event& e) {
    for (auto& t : e.tags)
        if (t.size() >= 2 && t[0] == "e") return t[1];
    return "";
}
std::string tag1(const Event& e, const char* name) {
    for (auto& t : e.tags)
        if (t.size() >= 2 && t[0] == name) return t[1];
    return "";
}

}  // namespace

bool parse_room_link(const std::string& text, RoomLink& out) {
    size_t p = text.find("cordn1");
    if (p == std::string::npos) return false;
    static const char* cs = "qpzry9x8gf2tvdw0s3jn54khce6mua7l";
    size_t e = p + 6;
    while (e < text.size() && std::strchr(cs, text[e]) && text[e]) e++;
    std::string hrp;
    Bytes d;
    if (!bech32_decode(text.substr(p, e - p), hrp, d) || hrp != "cordn") return false;
    RoomLink r;
    size_t i = 0;
    while (i + 2 <= d.size()) {
        uint8_t t = d[i], n = d[i + 1];
        if (i + 2 + n > d.size()) return false;
        std::string v(d.begin() + i + 2, d.begin() + i + 2 + n);
        if (t == 0) r.gid = v;
        if (t == 1) {
            if (n != 32 || !r.coordinator.empty()) return false;
            r.coordinator = to_hex(reinterpret_cast<const uint8_t*>(v.data()), 32);
        }
        if (t == 2) r.relays.push_back(v);
        i += 2 + n;
    }
    if (i != d.size() || r.gid.empty()) return false;
    if (!r.relays.empty() && r.coordinator.empty()) return false;
    out = r;
    return true;
}

// ---------------------------------------------------------------- state

struct RoomState {
    std::string gid, name, description;
    std::vector<std::string> members, admins;
    int64_t cursor = 0;
    int unread = 0;
    bool removed = false;
    std::vector<TeamMessage> msgs;
    // reaction event id -> (message id, emoji, who): lets a deletion undo it
    std::map<std::string, std::vector<std::string>> rx;
    std::set<int64_t> own;  // cursors of our own posts (MLS can't open those)
};

struct Teams::Impl {
    Storage& st;
    Signer& signer;
    Impl(Storage& s, Signer& g) : st(s), signer(g) {}

    mutable std::mutex mu;  // cfg, rooms, status
    TeamsConfig cfg;
    std::map<std::string, RoomState> rooms;
    std::string status = "Not set up";
    std::string me;  // the Tab5's own device key (hex), not the owner's npub
    // Device members (Torii Teams ADR 0025): device hex -> {owner hex, label}.
    std::map<std::string, std::pair<std::string, std::string>> devices;
    std::set<std::string> claim_due;  // rooms that should hear our claim

    std::mutex op;  // MLS member + coordinator
    nip59::Identity dev;  // signs as the device key (coordinator wraps)
    std::unique_ptr<mls::Member> member{new mls::Member()};
    cordn::Coordinator co;
    bool co_ready = false;
    std::vector<std::pair<std::string, int64_t>> acks;  // welcomes handled
    bool need_kp = true;
    uint64_t kp_checked = 0;

    std::thread worker;
    std::atomic<bool> stop{false}, opened{false}, reconnect{false};
    std::atomic<bool> active{false};
    std::mutex wmu;
    std::condition_variable wcv;
    bool poke = false;

    std::function<void()>* on_change = nullptr;
    std::function<std::string(const std::string&)>* name_of = nullptr;

    void changed() {
        if (on_change && *on_change) (*on_change)();
    }
    void wake() {
        std::lock_guard<std::mutex> l(wmu);
        poke = true;
        wcv.notify_all();
    }

    // Sealed blobs (AES-256-GCM with a key from the nsec).
    bool seal_put(const std::string& k, const Bytes& plain) {
        Key32 key;
        if (!signer.local_key("t5-teams-v1", key)) return false;
        Bytes iv = random_bytes(12), ct;
        uint8_t tag[16];
        bool ok = aes256_gcm_encrypt(key.data(), iv.data(), reinterpret_cast<const uint8_t*>(kAad), strlen(kAad),
                                     plain, ct, tag);
        secure_zero(key.data(), key.size());
        if (!ok) return false;
        Bytes blob = iv;
        blob.insert(blob.end(), tag, tag + 16);
        blob.insert(blob.end(), ct.begin(), ct.end());
        return st.put(k, blob);
    }
    bool seal_get(const std::string& k, Bytes& out) {
        Bytes b;
        Key32 key;
        if (!st.get(k, b) || b.size() < 28 || !signer.local_key("t5-teams-v1", key)) return false;
        bool ok = aes256_gcm_decrypt(key.data(), b.data(), reinterpret_cast<const uint8_t*>(kAad), strlen(kAad),
                                     Bytes(b.begin() + 28, b.end()), b.data() + 12, out);
        secure_zero(key.data(), key.size());
        return ok;
    }
    bool seal_put_str(const std::string& k, const std::string& s) { return seal_put(k, Bytes(s.begin(), s.end())); }
    bool seal_get_str(const std::string& k, std::string& s) {
        Bytes b;
        if (!seal_get(k, b)) return false;
        s.assign(b.begin(), b.end());
        secure_zero(b.data(), b.size());
        return true;
    }

    static std::string room_key(const std::string& gid) {
        Key32 h = sha256(gid);
        return "tm.m." + to_hex(h.data(), 4);
    }

    // ---- config
    static std::string cfg_json(const TeamsConfig& c) {
        Json o(cJSON_CreateObject());
        cJSON_AddStringToObject(o.get(), "domain", c.domain.c_str());
        cJSON_AddStringToObject(o.get(), "name", c.name.c_str());
        cJSON_AddStringToObject(o.get(), "coordinator", c.coordinator.c_str());
        cJSON* r = cJSON_AddArrayToObject(o.get(), "relays");
        for (auto& x : c.relays) cJSON_AddItemToArray(r, cJSON_CreateString(x.c_str()));
        return json_print(o.get());
    }
    static bool cfg_parse(const std::string& s, TeamsConfig& c) {
        Json o = json_parse(s);
        if (!o) return false;
        c.domain = json_str(o.get(), "domain");
        c.name = json_str(o.get(), "name");
        c.coordinator = json_str(o.get(), "coordinator");
        c.relays.clear();
        const cJSON* r = cJSON_GetObjectItemCaseSensitive(o.get(), "relays");
        const cJSON* it;
        cJSON_ArrayForEach(it, r) if (cJSON_IsString(it)) c.relays.push_back(it->valuestring);
        return true;
    }

    // ---- rooms (de)serialised as one JSON per room
    static cJSON* msg_json(const TeamMessage& m) {
        cJSON* o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", m.id.c_str());
        cJSON_AddStringToObject(o, "from", m.from.c_str());
        cJSON_AddNumberToObject(o, "at", (double)m.at);
        cJSON_AddNumberToObject(o, "k", m.kind);
        cJSON_AddStringToObject(o, "t", m.text.c_str());
        if (m.mine) cJSON_AddBoolToObject(o, "mine", true);
        if (m.state != 1) cJSON_AddNumberToObject(o, "s", m.state);
        if (!m.reply_to.empty()) cJSON_AddStringToObject(o, "re", m.reply_to.c_str());
        if (m.edited) cJSON_AddBoolToObject(o, "ed", true);
        if (m.deleted) cJSON_AddBoolToObject(o, "del", true);
        if (!m.reactions.empty()) {
            cJSON* r = cJSON_AddObjectToObject(o, "rx");
            for (auto& kv : m.reactions) {
                cJSON* a = cJSON_AddArrayToObject(r, kv.first.c_str());
                for (auto& w : kv.second) cJSON_AddItemToArray(a, cJSON_CreateString(w.c_str()));
            }
        }
        return o;
    }
    static TeamMessage msg_parse(const cJSON* o) {
        TeamMessage m;
        m.id = json_str(o, "id");
        m.from = json_str(o, "from");
        m.at = (int64_t)json_num(o, "at");
        m.kind = (int)json_num(o, "k", 9);
        m.text = json_str(o, "t");
        m.mine = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, "mine"));
        m.state = (int)json_num(o, "s", 1);
        if (m.state == 0) m.state = 2;  // was sending when the Tab5 stopped
        m.reply_to = json_str(o, "re");
        m.edited = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, "ed"));
        m.deleted = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, "del"));
        const cJSON* r = cJSON_GetObjectItemCaseSensitive(o, "rx");
        const cJSON* e;
        cJSON_ArrayForEach(e, r) {
            const cJSON* w;
            cJSON_ArrayForEach(w, e) if (cJSON_IsString(w)) m.reactions[e->string].push_back(w->valuestring);
        }
        return m;
    }
    static std::vector<std::string> str_list(const cJSON* a) {
        std::vector<std::string> v;
        const cJSON* it;
        cJSON_ArrayForEach(it, a) if (cJSON_IsString(it)) v.push_back(it->valuestring);
        return v;
    }
    static void add_list(cJSON* o, const char* k, const std::vector<std::string>& v) {
        cJSON* a = cJSON_AddArrayToObject(o, k);
        for (auto& x : v) cJSON_AddItemToArray(a, cJSON_CreateString(x.c_str()));
    }

    // Caller holds mu.
    void save_room(const RoomState& r) {
        Json o(cJSON_CreateObject());
        cJSON_AddStringToObject(o.get(), "gid", r.gid.c_str());
        cJSON_AddStringToObject(o.get(), "name", r.name.c_str());
        cJSON_AddStringToObject(o.get(), "desc", r.description.c_str());
        add_list(o.get(), "members", r.members);
        add_list(o.get(), "admins", r.admins);
        cJSON_AddNumberToObject(o.get(), "cursor", (double)r.cursor);
        cJSON_AddNumberToObject(o.get(), "unread", r.unread);
        cJSON_AddBoolToObject(o.get(), "removed", r.removed);
        cJSON* ms = cJSON_AddArrayToObject(o.get(), "msgs");
        for (auto& m : r.msgs) cJSON_AddItemToArray(ms, msg_json(m));
        cJSON* rx = cJSON_AddObjectToObject(o.get(), "rx");
        for (auto& kv : r.rx) add_list(rx, kv.first.c_str(), kv.second);
        cJSON* own = cJSON_AddArrayToObject(o.get(), "own");
        for (auto c : r.own)
            if (c > r.cursor) cJSON_AddItemToArray(own, cJSON_CreateNumber((double)c));
        if (!seal_put_str(room_key(r.gid), json_print(o.get()))) T5LOG("teams", "room not saved");
    }
    bool load_room(const std::string& gid, RoomState& r) {
        std::string s;
        if (!seal_get_str(room_key(gid), s)) return false;
        Json o = json_parse(s);
        if (!o || json_str(o.get(), "gid") != gid) return false;
        r.gid = gid;
        r.name = json_str(o.get(), "name");
        r.description = json_str(o.get(), "desc");
        r.members = str_list(cJSON_GetObjectItemCaseSensitive(o.get(), "members"));
        r.admins = str_list(cJSON_GetObjectItemCaseSensitive(o.get(), "admins"));
        r.cursor = (int64_t)json_num(o.get(), "cursor");
        r.unread = (int)json_num(o.get(), "unread");
        r.removed = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o.get(), "removed"));
        const cJSON* it;
        cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(o.get(), "msgs")) r.msgs.push_back(msg_parse(it));
        cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(o.get(), "rx")) r.rx[it->string] = str_list(it);
        cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(o.get(), "own")) r.own.insert((int64_t)it->valuedouble);
        return true;
    }
    void save_index() {
        Json a(cJSON_CreateArray());
        for (auto& kv : rooms) cJSON_AddItemToArray(a.get(), cJSON_CreateString(kv.first.c_str()));
        seal_put_str("tm.rooms", json_print(a.get()));
    }
    // Caller holds op.
    void save_member() {
        Bytes b;
        if (member->save(b)) seal_put("tm.mls", b);
        secure_zero(b.data(), b.size());
    }

    // Copies MLS room info (name, members) into the stored room. Holds op; takes mu.
    void refresh_info(const std::string& gid) {
        mls::RoomInfo ri;
        if (!member->info(gid, ri)) return;
        std::vector<std::string> mem;
        for (auto& m : ri.members)
            if (!m.empty()) mem.push_back(m);
        std::lock_guard<std::mutex> l(mu);
        RoomState& r = rooms[gid];
        r.gid = gid;
        r.name = ri.name.empty() ? gid : ri.name;
        r.description = ri.description;
        r.members = mem;
        r.admins = ri.admins;
    }

    std::string who(const std::string& hex) {
        if (hex == me) return "You";
        auto d = devices.find(hex);
        if (d != devices.end()) return who(d->second.first) + "'s " + d->second.second;
        if (name_of && *name_of) return (*name_of)(hex);
        return npub_short(hex);
    }

    // ---- device claims (ADR 0025)
    // The owner note: kind 27532, signed by the main key, naming this device.
    // Sent only inside rooms, as a hidden kind-1013 message.
    bool claim_event(Event& out) {
        Event note;
        note.kind = kDeviceNote;
        note.created_at = platform_unix_time();
        note.tags = {{"t", kDeviceTag}, {"p", me}, {"label", "Tab5"}};
        if (!nip59::from_signer(signer).sign(note)) return false;
        out = mls::make_envelope(me, note.to_json(), kDeviceClaim, {}, platform_unix_time());
        return true;
    }
    // Someone's claim in a room: the owner must have signed for the sender.
    // Caller holds mu.
    void take_claim(const Event& e, const std::string& from) {
        Event note;
        if (e.content.size() > 4096 || !Event::from_json(e.content, note)) return;
        if (note.kind != kDeviceNote || note.pubkey == from || note.pubkey.size() != 64) return;
        if (tag1(note, "t") != kDeviceTag || tag1(note, "p") != from || !note.verify()) return;
        std::string label;
        for (char c : tag1(note, "label"))
            if (uint8_t(c) >= 0x20 && c != 0x7f) label += c;
        if (label.size() > 24) label.resize(24);
        while (!label.empty() && (uint8_t(label.back()) & 0xC0) == 0x80) label.pop_back();
        if (label.empty()) label = "Tab5";
        auto& d = devices[from];
        if (d.first == note.pubkey && d.second == label) return;
        d = {note.pubkey, label};
        save_devices();
    }
    void save_devices() {
        Json o(cJSON_CreateObject());
        for (auto& kv : devices) {
            cJSON* a = cJSON_AddArrayToObject(o.get(), kv.first.c_str());
            cJSON_AddItemToArray(a, cJSON_CreateString(kv.second.first.c_str()));
            cJSON_AddItemToArray(a, cJSON_CreateString(kv.second.second.c_str()));
        }
        seal_put_str("tm.devs", json_print(o.get()));
    }
    void load_devices() {
        devices.clear();
        std::string s;
        if (!seal_get_str("tm.devs", s)) return;
        Json o = json_parse(s);
        if (!o.get() || !cJSON_IsObject(o.get())) return;
        for (cJSON* it = o.get()->child; it; it = it->next) {
            std::vector<std::string> v = str_list(it);
            if (it->string && v.size() == 2) devices[it->string] = {v[0], v[1]};
        }
    }
    // Posts our claim to rooms that need it. Holds op.
    void send_claims() {
        std::vector<std::string> due;
        {
            std::lock_guard<std::mutex> l(mu);
            for (auto& g : claim_due)
                if (!rooms[g].removed) due.push_back(g);
        }
        for (auto& g : due) {
            Event ev;
            std::string err;
            if (!claim_event(ev) || !post(g, ev, err)) {
                T5LOG("teams", "claim not sent: %s", err.c_str());
                continue;
            }
            std::lock_guard<std::mutex> l(mu);
            claim_due.erase(g);
        }
    }
    static std::string npub_short(const std::string& hex) {
        Key32 k;
        if (!from_hex32(hex, k)) return hex.substr(0, 8);
        std::string n = npub_encode(k);
        return n.substr(0, 10) + "\xE2\x80\xA6" + n.substr(n.size() - 4);
    }

    void prune(RoomState& r) {
        if (r.msgs.size() > kKeepPerRoom) r.msgs.erase(r.msgs.begin(), r.msgs.end() - kKeepPerRoom);
        while (r.rx.size() > kKeepReactions) r.rx.erase(r.rx.begin());
    }
    static TeamMessage* find(RoomState& r, const std::string& id) {
        for (auto it = r.msgs.rbegin(); it != r.msgs.rend(); ++it)
            if (it->id == id) return &*it;
        return nullptr;
    }
    void system_line(RoomState& r, const std::string& text, int64_t at) {
        TeamMessage m;
        m.kind = 0;
        m.text = text;
        m.at = at;
        r.msgs.push_back(m);
    }

    // An opened room message from someone (not us). Caller holds mu.
    void apply(RoomState& r, const Event& e, const std::string& from) {
        if (e.kind == kDeviceClaim) {
            take_claim(e, from);
            return;
        }
        if (e.kind == kText || e.kind == kReply || e.kind == kPoll) {
            if (find(r, e.id)) return;
            TeamMessage m;
            m.id = e.id;
            m.from = from;
            m.at = e.created_at;
            m.kind = e.kind;
            m.text = e.kind == kPoll ? "Poll: " + e.content : e.content;
            m.mine = from == me;
            if (e.kind == kReply) m.reply_to = target_of(e);
            if (m.text.empty() && !tag1(e, "imeta").empty()) m.text = "[picture or file, open Teams to see it]";
            r.msgs.push_back(m);
            if (!m.mine) r.unread++;
            return;
        }
        std::string tid = target_of(e);
        if (e.kind == kReaction) {
            TeamMessage* m = find(r, tid);
            if (!m || e.content.empty()) return;
            auto& v = m->reactions[e.content];
            if (std::find(v.begin(), v.end(), from) == v.end()) v.push_back(from);
            r.rx[e.id] = {tid, e.content, from};
        } else if (e.kind == kEdit) {
            TeamMessage* m = find(r, tid);
            if (m && m->from == from && !m->deleted) {
                m->text = e.content;
                m->edited = true;
            }
        } else if (e.kind == kDelete) {
            auto rx = r.rx.find(tid);
            if (rx != r.rx.end() && rx->second.size() == 3 && rx->second[2] == from) {
                if (TeamMessage* m = find(r, rx->second[0])) {
                    auto& v = m->reactions[rx->second[1]];
                    v.erase(std::remove(v.begin(), v.end(), from), v.end());
                    if (v.empty()) m->reactions.erase(rx->second[1]);
                }
                r.rx.erase(rx);
                return;
            }
            TeamMessage* m = find(r, tid);
            if (m && m->from == from) {
                m->deleted = true;
                m->text.clear();
                m->reactions.clear();
            }
        }
        // Pins, poll votes, actions: Teams-only for now.
    }

    // ---- connection
    bool connect(std::string& err) {
        TeamsConfig c;
        {
            std::lock_guard<std::mutex> l(mu);
            c = cfg;
        }
        co.stop();
        co_ready = false;
        if (!c.configured()) {
            err = "Not set up";
            return false;
        }
        if (!co.configure(c.coordinator, c.relays, dev, err)) return false;
        for (int i = 0; i < 100 && !co.connected() && !stop; i++) platform_sleep_ms(100);
        if (!co.connected()) {
            err = "Can't reach the team's relay";
            return false;
        }
        co_ready = true;
        need_kp = true;
        kp_checked = 0;
        return true;
    }

    // Keeps one key package of ours on the coordinator so Teams can add us.
    void keep_key_package(std::string& err) {
        uint64_t now_ms = platform_millis();
        if (!need_kp && now_ms - kp_checked < 10 * 60 * 1000) return;
        std::vector<cordn::KeyPackageRef> list;
        if (!co.list_key_packages(list, err)) return;
        kp_checked = now_ms;
        int mine = 0;
        for (auto& k : list) mine += k.pk == me;
        need_kp = false;
        if (mine > 0) return;
        Bytes kp;
        std::string ref;
        bool lr = false;
        if (!member->key_package(platform_unix_time(), kp, ref)) {
            err = member->error();
            return;
        }
        save_member();
        if (!co.publish_key_package(ref, kp, lr, err)) need_kp = true;
    }

    void take_welcomes(std::string& err) {
        std::vector<cordn::Welcome> ws;
        if (!co.take_welcomes(acks, ws, err)) return;
        acks.clear();
        for (auto& w : ws) {
            acks.push_back({w.kp_ref, w.at});
            std::string gid;
            if (!member->join(w.welcome, platform_unix_time(), gid)) {
                T5LOG("teams", "welcome not joined: %s", member->error().c_str());
                continue;
            }
            save_member();
            need_kp = true;  // that key package is used up
            refresh_info(gid);
            std::lock_guard<std::mutex> l(mu);
            RoomState& r = rooms[gid];
            r.removed = false;
            r.cursor = std::max(r.cursor, w.after);
            system_line(r, "The Tab5 joined this room", w.at ? w.at : platform_unix_time());
            claim_due.insert(gid);
            save_room(r);
            save_index();
        }
        if (!ws.empty()) changed();
    }

    void fetch(std::string& err) {
        std::vector<std::pair<std::string, int64_t>> want;
        {
            std::lock_guard<std::mutex> l(mu);
            for (auto& kv : rooms)
                if (!kv.second.removed) want.push_back({kv.first, kv.second.cursor});
        }
        if (want.empty()) return;
        std::vector<cordn::GroupMessage> ms;
        if (!co.fetch_messages(want, ms, err)) return;
        bool any = false, state = false;
        for (auto& gm : ms) {
            bool own;
            {
                std::lock_guard<std::mutex> l(mu);
                RoomState& r = rooms[gm.gid];
                if (r.removed || gm.cursor <= r.cursor) continue;
                own = r.own.count(gm.cursor) > 0;
            }
            mls::Incoming in;
            bool ok = own ? false : member->process(gm.gid, gm.msg, platform_unix_time(), in);
            if (!own && !ok) T5LOG("teams", "message %lld: %s", (long long)gm.cursor, member->error().c_str());
            if (ok && in.type != mls::Incoming::App) state = true;
            std::vector<std::string> before;
            if (ok && in.type == mls::Incoming::Commit && !in.removed) {
                std::lock_guard<std::mutex> l(mu);
                before = rooms[gm.gid].members;
            }
            if (ok && in.type == mls::Incoming::Commit && !in.removed) refresh_info(gm.gid);
            std::lock_guard<std::mutex> l(mu);
            RoomState& r = rooms[gm.gid];
            r.cursor = gm.cursor;
            r.own.erase(gm.cursor);
            any = true;
            if (!ok) continue;
            if (in.type == mls::Incoming::App) apply(r, in.event, in.sender);
            if (in.type == mls::Incoming::Commit && in.removed) {
                r.removed = true;
                system_line(r, "The Tab5 was removed from this room", gm.at);
            } else if (in.type == mls::Incoming::Commit) {
                for (auto& m : r.members)
                    if (std::find(before.begin(), before.end(), m) == before.end() && m != me) {
                        system_line(r, who(m) + " joined", gm.at);
                        claim_due.insert(gm.gid);  // newcomers learn whose Tab5 this is
                    }
                for (auto& m : before)
                    if (std::find(r.members.begin(), r.members.end(), m) == r.members.end())
                        system_line(r, who(m) + " left", gm.at);
            }
            prune(r);
        }
        if (state || any) save_member();  // app messages advance the ratchet too
        if (any) {
            std::lock_guard<std::mutex> l(mu);
            for (auto& kv : rooms) save_room(kv.second);
        }
        if (any) changed();
    }

    void set_status(const std::string& s) {
        bool diff;
        {
            std::lock_guard<std::mutex> l(mu);
            diff = status != s;
            status = s;
        }
        if (diff) changed();
    }

    void run() {
        uint64_t backoff = 2000;
        while (!stop) {
            std::string err;
            {
                std::lock_guard<std::mutex> l(op);
                if (reconnect.exchange(false)) co_ready = false;
                if (!co_ready) {
                    set_status("Connecting\xE2\x80\xA6");
                    if (!connect(err)) {
                        set_status(err);
                    }
                }
                if (co_ready) {
                    err.clear();
                    keep_key_package(err);
                    if (!err.empty()) T5LOG("teams", "key package: %s", err.c_str());
                    std::string e2;
                    take_welcomes(e2);
                    if (!e2.empty()) T5LOG("teams", "welcomes: %s", e2.c_str());
                    std::string e3;
                    fetch(e3);
                    if (!e3.empty()) T5LOG("teams", "fetch: %s", e3.c_str());
                    send_claims();
                    if (err.empty()) err = !e2.empty() ? e2 : e3;
                    std::string name;
                    {
                        std::lock_guard<std::mutex> l2(mu);
                        name = cfg.name.empty() ? cfg.domain : cfg.name;
                    }
                    if (!co.connected()) co_ready = false;
                    set_status(err.empty() ? "Connected to " + name : err);
                }
            }
            uint64_t wait = !co_ready ? backoff : active ? 3000 : 20000;
            backoff = co_ready ? 2000 : std::min<uint64_t>(backoff * 2, 60000);
            std::unique_lock<std::mutex> l(wmu);
            wcv.wait_for(l, std::chrono::milliseconds(wait), [this] { return poke || stop.load(); });
            poke = false;
        }
    }

    // Posts an envelope we built. Holds op.
    bool post(const std::string& gid, const Event& ev, std::string& err) {
        Bytes sealed;
        if (!member->send(gid, ev, sealed)) {
            err = member->error();
            return false;
        }
        save_member();
        int64_t cur = 0;
        if (!co.post_message(gid, sealed, cur, err)) return false;
        std::lock_guard<std::mutex> l(mu);
        RoomState& r = rooms[gid];
        if (cur > r.cursor) r.own.insert(cur);
        return true;
    }
};

// ---------------------------------------------------------------- public

Teams::Teams(Storage& st, Signer& signer) : d_(new Impl(st, signer)) {
    d_->on_change = &on_change;
    d_->name_of = &name_of;
}
Teams::~Teams() { close(); }

bool Teams::lookup(const std::string& domain_in, TeamsConfig& out, std::string& err) {
    std::string d = trim(domain_in);
    if (d.empty()) {
        err = "Type the team's domain";
        return false;
    }
    std::string url;
    if (d.rfind("http://", 0) == 0 || d.rfind("https://", 0) == 0)
        url = d.find("torii-node.json") != std::string::npos ? d : d + "/torii-node.json";
    else
        url = "https://" + (d.rfind("teams.", 0) == 0 ? d : "teams." + d) + "/torii-node.json";
    HttpResponse r;
    if (!http_get(url, 15000, r, err)) return false;
    if (r.status != 200) {
        err = "No Torii Teams at " + d + " (" + std::to_string(r.status) + ")";
        return false;
    }
    Json o = json_parse(r.body);
    TeamsConfig c;
    c.domain = d;
    c.name = o ? json_str(o.get(), "name") : "";
    c.coordinator = o ? json_str(o.get(), "coordinator") : "";
    if (o) c.relays = Impl::str_list(cJSON_GetObjectItemCaseSensitive(o.get(), "relays"));
    Bytes k;
    if (!c.configured() || !from_hex(c.coordinator, k)) {
        err = "That team's torii-node.json has no coordinator";
        return false;
    }
    out = c;
    return true;
}

TeamsConfig Teams::config() const {
    std::lock_guard<std::mutex> l(d_->mu);
    return d_->cfg;
}

bool Teams::set_config(const TeamsConfig& c, std::string& err) {
    if (!d_->signer.unlocked()) {
        err = "Unlock first";
        return false;
    }
    bool was_open = is_open();
    if (c.configured()) {
        if (!d_->seal_put_str("tm.cfg", Impl::cfg_json(c))) {
            err = "Could not save";
            return false;
        }
    } else {
        d_->st.erase("tm.cfg");
    }
    if (was_open) close();
    {
        std::lock_guard<std::mutex> l(d_->mu);
        d_->cfg = c;
    }
    return was_open ? open(err) : true;
}

std::string Teams::device_pubkey() const {
    std::lock_guard<std::mutex> l(d_->mu);
    return d_->me;
}

bool Teams::device_owner(const std::string& hex, std::string& owner, std::string& label) const {
    std::lock_guard<std::mutex> l(d_->mu);
    auto it = d_->devices.find(hex);
    if (it == d_->devices.end()) return false;
    owner = it->second.first;
    label = it->second.second;
    return true;
}

bool Teams::open(std::string& err) {
    if (d_->opened) return true;
    if (!d_->signer.unlocked()) {
        err = "Unlock first";
        return false;
    }
    if (!mls::available()) {
        err = "This build has no MLS";
        return false;
    }
    // The Tab5's own key for rooms (ADR 0025): derived from the nsec, so it
    // survives a restore, but not the owner's npub, so rooms can tell them
    // apart and remove a lost Tab5 alone.
    {
        Key32 k;
        if (!d_->signer.local_key("t5-teams-device-v1", k)) {
            err = "Unlock first";
            return false;
        }
        Key32 pub;
        for (int i = 0; i < 8 && !xonly_pubkey(k, pub); i++) k = sha256(k.data(), k.size());
        Secret32 sk;
        sk.k = k;
        secure_zero(k.data(), k.size());
        d_->dev = cvm::key_identity(sk);
        std::lock_guard<std::mutex> l(d_->mu);
        d_->me = to_hex(d_->dev.pub);
        d_->load_devices();
    }
    {
        std::string s;
        TeamsConfig c;
        if (d_->seal_get_str("tm.cfg", s)) Impl::cfg_parse(s, c);
        std::lock_guard<std::mutex> l(d_->mu);
        d_->cfg = c;
        d_->status = c.configured() ? "Connecting\xE2\x80\xA6" : "Not set up";
    }
    {
        std::lock_guard<std::mutex> l(d_->op);
        Bytes b;
        bool loaded = d_->seal_get("tm.mls", b) && d_->member->load(b) && d_->member->pubkey() == d_->me;
        secure_zero(b.data(), b.size());
        if (!loaded && !d_->member->create(d_->me)) {
            err = d_->member->error();
            return false;
        }
        if (!loaded) d_->save_member();
        // Rooms: the stored list, plus any room MLS knows. A new MLS member
        // (first run, or the key changed) is in none of the old rooms.
        std::string idx;
        std::vector<std::string> gids;
        if (loaded && d_->seal_get_str("tm.rooms", idx)) gids = Impl::str_list(json_parse(idx).get());
        for (auto& g : d_->member->rooms())
            if (std::find(gids.begin(), gids.end(), g) == gids.end()) gids.push_back(g);
        std::lock_guard<std::mutex> l2(d_->mu);
        d_->rooms.clear();
        for (auto& g : gids) {
            RoomState r;
            if (!d_->load_room(g, r)) r.gid = g;
            d_->rooms[g] = r;
            d_->claim_due.insert(g);  // once per start, in case a client missed it
        }
    }
    {
        std::lock_guard<std::mutex> l(d_->op);
        for (auto& g : d_->member->rooms()) d_->refresh_info(g);
    }
    d_->stop = false;
    d_->opened = true;
    if (config().configured()) {
#ifdef ESP_PLATFORM
        // MLS (mls-rs) runs on this thread: give it more than the 16 KB pthread default.
        esp_pthread_cfg_t pc = esp_pthread_get_default_config();
        pc.stack_size = 64 * 1024;
        pc.thread_name = "teams";
        esp_pthread_set_cfg(&pc);
#endif
        d_->worker = std::thread([this] { d_->run(); });
#ifdef ESP_PLATFORM
        pc = esp_pthread_get_default_config();
        esp_pthread_set_cfg(&pc);
#endif
    }
    return true;
}

void Teams::close() {
    if (!d_->opened) return;
    d_->stop = true;
    d_->wake();
    if (d_->worker.joinable()) d_->worker.join();
    std::lock_guard<std::mutex> l(d_->op);
    d_->co.stop();
    d_->co_ready = false;
    d_->member.reset(new mls::Member());
    std::lock_guard<std::mutex> l2(d_->mu);
    d_->rooms.clear();
    d_->opened = false;
}

bool Teams::is_open() const { return d_->opened; }

std::string Teams::status() const {
    std::lock_guard<std::mutex> l(d_->mu);
    return d_->status;
}

std::vector<TeamRoom> Teams::rooms() const {
    std::vector<TeamRoom> v;
    std::lock_guard<std::mutex> l(d_->mu);
    for (auto& kv : d_->rooms) {
        const RoomState& r = kv.second;
        TeamRoom t;
        t.gid = r.gid;
        t.name = r.name.empty() ? r.gid : r.name;
        t.description = r.description;
        t.members = r.members;
        t.admins = r.admins;
        t.unread = r.unread;
        t.removed = r.removed;
        for (auto it = r.msgs.rbegin(); it != r.msgs.rend(); ++it) {
            if (it->deleted) continue;
            t.last_text = it->text;
            t.last_at = it->at;
            break;
        }
        v.push_back(t);
    }
    std::sort(v.begin(), v.end(), [](const TeamRoom& a, const TeamRoom& b) { return a.last_at > b.last_at; });
    return v;
}

std::vector<TeamMessage> Teams::messages(const std::string& gid) const {
    std::lock_guard<std::mutex> l(d_->mu);
    auto it = d_->rooms.find(gid);
    return it == d_->rooms.end() ? std::vector<TeamMessage>{} : it->second.msgs;
}

void Teams::mark_read(const std::string& gid) {
    std::lock_guard<std::mutex> l(d_->mu);
    auto it = d_->rooms.find(gid);
    if (it == d_->rooms.end() || !it->second.unread) return;
    it->second.unread = 0;
    d_->save_room(it->second);
}

int Teams::unread_total() const {
    std::lock_guard<std::mutex> l(d_->mu);
    int n = 0;
    for (auto& kv : d_->rooms) n += kv.second.unread;
    return n;
}

void Teams::set_active(bool on) {
    d_->active = on;
    if (on) d_->wake();
}

bool Teams::send(const std::string& gid, const std::string& text, const std::string& reply_to, std::string& err) {
    if (!d_->opened) {
        err = "Unlock first";
        return false;
    }
    std::vector<Tag> tags;
    int kind = kText;
    if (!reply_to.empty()) {
        // NIP-22 shape, as Torii Teams writes it: root (E/K/P) and parent (e/k/p).
        std::lock_guard<std::mutex> l(d_->mu);
        RoomState& r = d_->rooms[gid];
        TeamMessage* t = Impl::find(r, reply_to);
        if (t) {
            std::string root = t->id, root_pk = t->from, root_k = std::to_string(t->kind);
            if (t->kind == kReply && !t->reply_to.empty()) {
                // Walk up to the thread's root, as far as we still have it.
                TeamMessage* p = t;
                while (p && p->kind == kReply && !p->reply_to.empty()) p = Impl::find(r, p->reply_to);
                if (p) {
                    root = p->id;
                    root_pk = p->from;
                    root_k = std::to_string(p->kind);
                }
            }
            kind = kReply;
            tags = {{"E", root, "", root_pk}, {"K", root_k},
                    {"P", root_pk},          {"e", t->id, "", t->from},
                    {"k", std::to_string(t->kind)}, {"p", t->from}};
        }
    }
    Event ev = mls::make_envelope(d_->me, text, kind, tags, platform_unix_time());
    {
        std::lock_guard<std::mutex> l(d_->mu);
        RoomState& r = d_->rooms[gid];
        if (r.removed) {
            err = "The Tab5 is no longer in this room";
            return false;
        }
        TeamMessage m;
        m.id = ev.id;
        m.from = d_->me;
        m.at = ev.created_at;
        m.kind = kind;
        m.text = text;
        m.mine = true;
        m.state = 0;
        if (kind == kReply) m.reply_to = reply_to;
        r.msgs.push_back(m);
        d_->prune(r);
    }
    d_->changed();
    bool ok;
    {
        std::lock_guard<std::mutex> l(d_->op);
        ok = d_->co_ready ? d_->post(gid, ev, err) : (err = "Not connected to the team", false);
    }
    {
        std::lock_guard<std::mutex> l(d_->mu);
        RoomState& r = d_->rooms[gid];
        if (TeamMessage* m = Impl::find(r, ev.id)) m->state = ok ? 1 : 2;
        d_->save_room(r);
    }
    d_->changed();
    return ok;
}

bool Teams::react(const std::string& gid, const std::string& msg_id, const std::string& emoji, std::string& err) {
    if (!d_->opened) {
        err = "Unlock first";
        return false;
    }
    std::string pk, k, undo;
    {
        std::lock_guard<std::mutex> l(d_->mu);
        RoomState& r = d_->rooms[gid];
        TeamMessage* m = Impl::find(r, msg_id);
        if (!m || m->id.empty()) {
            err = "Message not found";
            return false;
        }
        pk = m->from;
        k = std::to_string(m->kind);
        // Reacting again with the same emoji takes it back (as in Teams).
        for (auto& kv : r.rx)
            if (kv.second.size() == 3 && kv.second[0] == msg_id && kv.second[1] == emoji && kv.second[2] == d_->me)
                undo = kv.first;
    }
    Event ev = undo.empty() ? mls::make_envelope(d_->me, emoji, kReaction, {{"e", msg_id, "", pk}, {"p", pk}, {"k", k}},
                                                 platform_unix_time())
                            : mls::make_envelope(d_->me, "", kDelete, {{"e", undo, "", d_->me}, {"k", "7"}},
                                                 platform_unix_time());
    bool ok;
    {
        std::lock_guard<std::mutex> l(d_->op);
        ok = d_->co_ready ? d_->post(gid, ev, err) : (err = "Not connected to the team", false);
    }
    if (!ok) return false;
    {
        std::lock_guard<std::mutex> l(d_->mu);
        RoomState& r = d_->rooms[gid];
        d_->apply(r, ev, d_->me);
        d_->save_room(r);
    }
    d_->changed();
    return true;
}

bool Teams::request_join(const std::string& link, std::string& err) {
    RoomLink rl;
    if (!parse_room_link(link, rl)) {
        err = "That isn't a Torii Teams room link";
        return false;
    }
    TeamsConfig c = config();
    if (!rl.coordinator.empty() && rl.coordinator != c.coordinator) {
        err = "That room is on another team. Set that team up first.";
        return false;
    }
    std::lock_guard<std::mutex> l(d_->op);
    if (!d_->co_ready) {
        err = "Not connected to the team";
        return false;
    }
    Bytes kp;
    std::string ref;
    bool lr = false;
    if (!d_->member->key_package(platform_unix_time(), kp, ref)) {
        err = d_->member->error();
        return false;
    }
    d_->save_member();
    if (!d_->co.publish_key_package(ref, kp, lr, err)) return false;
    if (!d_->co.store_join_request(rl.gid, ref, err)) return false;
    d_->wake();
    return true;
}

void Teams::forget(const std::string& gid) {
    {
        std::lock_guard<std::mutex> l(d_->op);
        d_->member->forget(gid);
        d_->save_member();
    }
    {
        std::lock_guard<std::mutex> l(d_->mu);
        d_->rooms.erase(gid);
        d_->st.erase(Impl::room_key(gid));
        d_->save_index();
    }
    d_->changed();
}

}  // namespace t5
