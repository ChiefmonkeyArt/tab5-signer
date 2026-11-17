#include "t5/mesh.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "t5/crypto.h"
#include "t5/net.h"
#include "t5/platform.h"

namespace t5 {
namespace meshpb {

// --- tiny protobuf writer/reader ------------------------------------------------
static void varint(Bytes& b, uint64_t v) {
    while (v >= 0x80) {
        b.push_back(uint8_t(v) | 0x80);
        v >>= 7;
    }
    b.push_back(uint8_t(v));
}
static void key(Bytes& b, int field, int wire) { varint(b, uint64_t(field) << 3 | wire); }
static void f_varint(Bytes& b, int field, uint64_t v) {
    key(b, field, 0);
    varint(b, v);
}
static void f_fixed32(Bytes& b, int field, uint32_t v) {
    key(b, field, 5);
    for (int i = 0; i < 4; i++) b.push_back(uint8_t(v >> (8 * i)));
}
static void f_bytes(Bytes& b, int field, const uint8_t* p, size_t n) {
    key(b, field, 2);
    varint(b, n);
    b.insert(b.end(), p, p + n);
}
static void f_msg(Bytes& b, int field, const Bytes& m) { f_bytes(b, field, m.data(), m.size()); }

struct Reader {
    const uint8_t* p;
    const uint8_t* end;
    bool ok = true;
    bool more() const { return ok && p < end; }
    uint64_t varint() {
        uint64_t v = 0;
        for (int s = 0; s < 64; s += 7) {
            if (p >= end) return ok = false, 0;
            uint8_t c = *p++;
            v |= uint64_t(c & 0x7F) << s;
            if (!(c & 0x80)) return v;
        }
        return ok = false, 0;
    }
    // Reads one field. For length-delimited fields, sub/sub_n point at the payload.
    bool next(int& field, int& wire, uint64_t& v, const uint8_t*& sub, size_t& sub_n) {
        uint64_t k = varint();
        if (!ok) return false;
        field = int(k >> 3);
        wire = int(k & 7);
        switch (wire) {
            case 0: v = varint(); break;
            case 1:
                if (end - p < 8) return ok = false;
                p += 8;
                break;
            case 2: {
                uint64_t n = varint();
                if (!ok || uint64_t(end - p) < n) return ok = false;
                sub = p;
                sub_n = size_t(n);
                p += n;
                break;
            }
            case 5:
                if (end - p < 4) return ok = false;
                v = uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
                p += 4;
                break;
            default: return ok = false;
        }
        return ok;
    }
};

Bytes want_config(uint32_t id) {
    Bytes b;
    f_varint(b, 3, id);  // ToRadio.want_config_id
    return b;
}
Bytes heartbeat() {
    Bytes b;
    f_msg(b, 7, {});  // ToRadio.heartbeat {}
    return b;
}
Bytes send_text(const std::string& text, uint32_t to, uint32_t channel, uint32_t packet_id) {
    Bytes data, pkt, out;
    f_varint(data, 1, 1);  // Data.portnum = TEXT_MESSAGE_APP
    f_bytes(data, 2, reinterpret_cast<const uint8_t*>(text.data()), text.size());
    f_fixed32(pkt, 2, to);  // MeshPacket.to
    if (channel) f_varint(pkt, 3, channel);
    f_msg(pkt, 4, data);  // decoded
    f_fixed32(pkt, 6, packet_id);
    f_varint(pkt, 10, 1);  // want_ack
    f_msg(out, 1, pkt);    // ToRadio.packet
    return out;
}
Bytes frame(const Bytes& pb) {
    Bytes b = {0x94, 0xC3, uint8_t(pb.size() >> 8), uint8_t(pb.size())};
    b.insert(b.end(), pb.begin(), pb.end());
    return b;
}

static std::string str(const uint8_t* p, size_t n) { return std::string(reinterpret_cast<const char*>(p), n); }

static bool parse_user(const uint8_t* p, size_t n, Node& node) {
    Reader r{p, p + n};
    int f, w;
    uint64_t v;
    const uint8_t* s = nullptr;
    size_t sn = 0;
    while (r.more() && r.next(f, w, v, s, sn)) {
        if (w != 2) continue;
        if (f == 1) node.id = str(s, sn);
        if (f == 2) node.long_name = str(s, sn);
        if (f == 3) node.short_name = str(s, sn);
    }
    return r.ok;
}

static bool parse_packet(const uint8_t* p, size_t n, FromRadio& out) {
    Reader r{p, p + n};
    int f, w;
    uint64_t v;
    const uint8_t* s = nullptr;
    size_t sn = 0;
    uint32_t port = 0;
    std::string payload;
    bool has_data = false;
    Text t;
    while (r.more() && r.next(f, w, v, s, sn)) {
        if (f == 1 && w == 5) t.from = uint32_t(v);
        else if (f == 2 && w == 5) t.to = uint32_t(v);
        else if (f == 3 && w == 0) t.channel = uint32_t(v);
        else if (f == 6 && w == 5) t.id = uint32_t(v);
        else if (f == 7 && w == 5) t.rx_time = uint32_t(v);
        else if (f == 4 && w == 2) {
            has_data = true;
            Reader d{s, s + sn};
            int df, dw;
            uint64_t dv;
            const uint8_t* ds = nullptr;
            size_t dn = 0;
            while (d.more() && d.next(df, dw, dv, ds, dn)) {
                if (df == 1 && dw == 0) port = uint32_t(dv);
                if (df == 2 && dw == 2) payload = str(ds, dn);
            }
            if (!d.ok) return false;
        }
    }
    if (!r.ok) return false;
    if (has_data && port == 1) {
        t.text = payload;
        out.kind = FromRadio::TEXT;
        out.text = t;
    }
    return true;
}

bool parse_from_radio(const uint8_t* p, size_t n, FromRadio& out) {
    out = FromRadio{};
    Reader r{p, p + n};
    int f, w;
    uint64_t v;
    const uint8_t* s = nullptr;
    size_t sn = 0;
    while (r.more() && r.next(f, w, v, s, sn)) {
        if (f == 2 && w == 2) {
            if (!parse_packet(s, sn, out)) return false;
        } else if (f == 3 && w == 2) {  // my_info
            Reader m{s, s + sn};
            int mf, mw;
            uint64_t mv;
            const uint8_t* ms = nullptr;
            size_t mn = 0;
            while (m.more() && m.next(mf, mw, mv, ms, mn))
                if (mf == 1 && mw == 0) out.my_num = uint32_t(mv);
            out.kind = FromRadio::MY_INFO;
        } else if (f == 4 && w == 2) {  // node_info
            Reader m{s, s + sn};
            int mf, mw;
            uint64_t mv;
            const uint8_t* ms = nullptr;
            size_t mn = 0;
            while (m.more() && m.next(mf, mw, mv, ms, mn)) {
                if (mf == 1 && mw == 0) out.node.num = uint32_t(mv);
                if (mf == 2 && mw == 2) parse_user(ms, mn, out.node);
                if (mf == 5 && mw == 5) out.node.last_heard = uint32_t(mv);
            }
            if (!m.ok) return false;
            out.kind = FromRadio::NODE;
        } else if (f == 7 && w == 0) {
            out.config_id = uint32_t(v);
            out.kind = FromRadio::CONFIG_DONE;
        }
    }
    return r.ok;
}

}  // namespace meshpb

static const char* kHostKey = "mesh.host";

static uint32_t rand32() {
    Bytes r = random_bytes(4);
    return uint32_t(r[0]) | uint32_t(r[1]) << 8 | uint32_t(r[2]) << 16 | uint32_t(r[3]) << 24;
}

Mesh::Mesh(Storage& st) : st_(st) {
    Bytes b;
    if (st_.get(kHostKey, b)) host_.assign(b.begin(), b.end());
}
Mesh::~Mesh() { stop(); }

std::string Mesh::host() const {
    std::lock_guard<std::mutex> l(mu_);
    return host_;
}
void Mesh::set_host(const std::string& h) {
    stop();
    {
        std::lock_guard<std::mutex> l(mu_);
        host_ = h;
        nodes_.clear();
        msgs_.clear();
        unread_ = 0;
        my_num_ = 0;
        status_ = h.empty() ? "No radio set" : "Connecting";
    }
    if (h.empty()) st_.erase(kHostKey);
    else st_.put(kHostKey, Bytes(h.begin(), h.end()));
    if (!h.empty()) start();
    changed();
}
void Mesh::start() {
    if (run_.exchange(true)) return;
    if (host().empty()) {
        run_ = false;
        return;
    }
    th_ = std::thread([this] { run(); });
}
void Mesh::stop() {
    run_ = false;
    if (th_.joinable()) th_.join();
    std::lock_guard<std::mutex> l(mu_);
    connected_ = false;
}
void Mesh::changed() {
    if (on_change_) on_change_();
}

bool Mesh::connected() const {
    std::lock_guard<std::mutex> l(mu_);
    return connected_;
}
std::string Mesh::status() const {
    std::lock_guard<std::mutex> l(mu_);
    return status_;
}
uint32_t Mesh::my_num() const {
    std::lock_guard<std::mutex> l(mu_);
    return my_num_;
}
std::string Mesh::node_name(uint32_t num) const {
    std::lock_guard<std::mutex> l(mu_);
    for (auto& n : nodes_)
        if (n.num == num && !n.long_name.empty()) return n.long_name;
    char b[12];
    std::snprintf(b, sizeof b, "!%08lx", static_cast<unsigned long>(num));
    return b;
}
std::vector<meshpb::Node> Mesh::nodes() const {
    std::lock_guard<std::mutex> l(mu_);
    return nodes_;
}
std::vector<MeshMessage> Mesh::messages() const {
    std::lock_guard<std::mutex> l(mu_);
    return msgs_;
}
int Mesh::unread() const {
    std::lock_guard<std::mutex> l(mu_);
    return unread_;
}
void Mesh::mark_read() {
    std::lock_guard<std::mutex> l(mu_);
    unread_ = 0;
}

bool Mesh::send(const std::string& text, std::string& err, uint32_t to) {
    if (text.empty()) return false;
    if (text.size() > 200) {  // Meshtastic's limit is about 228 bytes
        err = "Too long for the mesh (200 letters max)";
        return false;
    }
    uint32_t id = rand32();
    std::lock_guard<std::mutex> l(mu_);
    if (!connected_) {
        err = "Radio not connected";
        return false;
    }
    outbox_.push_back(meshpb::frame(meshpb::send_text(text, to, 0, id)));
    MeshMessage m;
    m.from = my_num_;
    m.to = to;
    m.id = id;
    m.at = platform_unix_time();
    m.text = text;
    m.mine = true;
    m.direct = to != meshpb::BROADCAST;
    msgs_.push_back(m);
    if (msgs_.size() > 200) msgs_.erase(msgs_.begin());
    return true;
}

void Mesh::run() {
    int backoff = 1000;
    while (run_) {
        std::string host = this->host(), err;
        int port = 4403;
        size_t colon = host.rfind(':');
        if (colon != std::string::npos && host.find(':') == colon) {  // "host:port" (not IPv6)
            port = std::atoi(host.c_str() + colon + 1);
            host = host.substr(0, colon);
        }
        NetConn c;
        {
            std::lock_guard<std::mutex> l(mu_);
            status_ = "Connecting to " + host;
        }
        changed();
        if (!c.connect(host, port, false, 5000, err)) {
            {
                std::lock_guard<std::mutex> l(mu_);
                status_ = "Can't reach the radio: " + err;
            }
            changed();
            for (int t = 0; t < backoff && run_; t += 100) platform_sleep_ms(100);
            backoff = std::min(backoff * 2, 30000);
            continue;
        }
        uint32_t cfg_id = rand32();
        Bytes hello = meshpb::frame(meshpb::want_config(cfg_id));
        if (!c.write_all(hello.data(), hello.size())) continue;
        {
            std::lock_guard<std::mutex> l(mu_);
            status_ = "Loading radio";
        }
        changed();
        Bytes buf;
        uint64_t last_tx = platform_millis();
        bool alive = true;
        while (run_ && alive) {
            std::vector<Bytes> out;
            {
                std::lock_guard<std::mutex> l(mu_);
                out.swap(outbox_);
            }
            for (auto& f : out) alive = alive && c.write_all(f.data(), f.size());
            if (!out.empty()) last_tx = platform_millis();
            if (platform_millis() - last_tx > 60000) {  // keep the API session open
                Bytes hb = meshpb::frame(meshpb::heartbeat());
                alive = alive && c.write_all(hb.data(), hb.size());
                last_tx = platform_millis();
            }
            uint8_t tmp[512];
            int n = c.read(tmp, sizeof tmp, 200);
            if (n < 0) break;
            buf.insert(buf.end(), tmp, tmp + n);
            // Pull out whole frames; skip anything that isn't a frame start (debug logs).
            for (;;) {
                size_t i = 0;
                while (i + 1 < buf.size() && !(buf[i] == 0x94 && buf[i + 1] == 0xC3)) i++;
                if (i) buf.erase(buf.begin(), buf.begin() + std::min(i, buf.size() - 1));
                if (buf.size() < 4) break;
                size_t len = size_t(buf[2]) << 8 | buf[3];
                if (len > 512) {
                    buf.erase(buf.begin());
                    continue;
                }
                if (buf.size() < 4 + len) break;
                meshpb::FromRadio fr;
                bool ok = meshpb::parse_from_radio(buf.data() + 4, len, fr);
                buf.erase(buf.begin(), buf.begin() + 4 + len);
                if (!ok) continue;
                bool notify = true;
                {
                    std::lock_guard<std::mutex> l(mu_);
                    switch (fr.kind) {
                        case meshpb::FromRadio::MY_INFO: my_num_ = fr.my_num; break;
                        case meshpb::FromRadio::NODE: {
                            bool found = false;
                            for (auto& x : nodes_)
                                if (x.num == fr.node.num) x = fr.node, found = true;
                            if (!found && nodes_.size() < 300) nodes_.push_back(fr.node);
                            break;
                        }
                        case meshpb::FromRadio::CONFIG_DONE:
                            if (fr.config_id == cfg_id) {
                                connected_ = true;
                                backoff = 1000;
                                status_ = "Connected";
                            }
                            break;
                        case meshpb::FromRadio::TEXT: {
                            if (fr.text.from == my_num_) break;  // our own echo
                            bool dup = false;
                            for (auto& m : msgs_) dup = dup || (m.id == fr.text.id && m.from == fr.text.from);
                            if (dup) break;
                            MeshMessage m;
                            m.from = fr.text.from;
                            m.to = fr.text.to;
                            m.id = fr.text.id;
                            m.at = fr.text.rx_time ? fr.text.rx_time : platform_unix_time();
                            m.text = fr.text.text;
                            m.direct = fr.text.to == my_num_;
                            msgs_.push_back(m);
                            if (msgs_.size() > 200) msgs_.erase(msgs_.begin());
                            unread_++;
                            break;
                        }
                        default: notify = false;
                    }
                }
                if (notify) changed();
            }
        }
        {
            std::lock_guard<std::mutex> l(mu_);
            connected_ = false;
            if (run_) status_ = "Radio disconnected";
        }
        changed();
        for (int t = 0; t < backoff && run_; t += 100) platform_sleep_ms(100);
        backoff = std::min(backoff * 2, 30000);
    }
}

}  // namespace t5
