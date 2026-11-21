// C++ side of the FIPS node. The node itself is Rust (fips/, t5fips); this
// file is a thin wrapper, or a stub when the build has no Rust library.
#include "t5/fips.h"

#include <mutex>

#include "t5/nip19.h"
#include "t5/platform.h"

#ifdef T5_HAVE_FIPS
extern "C" {
typedef void (*t5fips_recv_fn)(void* ctx, const uint8_t* from, const uint8_t* data, size_t len);
int t5fips_start(const uint8_t* secret, const uint8_t* daemon_pub, const char* daemon, t5fips_recv_fn on_recv,
                 void* ctx);
int t5fips_send(const uint8_t* to, const uint8_t* data, size_t len, uint32_t timeout_ms);
int t5fips_state(void);
int t5fips_node_addr(uint8_t* out);
void t5fips_stop(void);
}
#endif

namespace t5 {

#ifdef T5_HAVE_FIPS

namespace {
std::recursive_mutex g_mu;
Fips* g_owner = nullptr;  // the instance whose callback is live

void recv_cb(void* ctx, const uint8_t* from, const uint8_t* data, size_t len) {
    auto* f = static_cast<Fips*>(ctx);
    std::string who = to_hex(from, 32);
    if (who == std::string(64, '0')) who.clear();
    std::string bytes(reinterpret_cast<const char*>(data), len);
    std::lock_guard<std::recursive_mutex> l(g_mu);
    if (f == g_owner) f->call_on_message(who, bytes);
}
}  // namespace

bool Fips::available() { return true; }

bool Fips::start(const Key32& secret, const FipsConfig& cfg, std::string& err) {
    Key32 dpub;
    if (cfg.daemon.empty()) {
        err = "No FIPS daemon address";
        return false;
    }
    if (!parse_pubkey(cfg.daemon_pub, dpub)) {
        err = "The daemon key is not an npub";
        return false;
    }
    {
        std::lock_guard<std::recursive_mutex> l(g_mu);
        g_owner = this;
    }
    if (t5fips_start(secret.data(), dpub.data(), cfg.daemon.c_str(), recv_cb, this) != 0) {
        err = "Could not start FIPS (check the daemon address)";
        std::lock_guard<std::recursive_mutex> l(g_mu);
        g_owner = nullptr;
        return false;
    }
    T5LOG("fips", "node started, daemon %s", cfg.daemon.c_str());
    return true;
}

void Fips::stop() {
    bool mine;
    {
        std::lock_guard<std::recursive_mutex> l(g_mu);
        mine = g_owner == this;
    }
    if (!mine) return;
    t5fips_stop();  // joins the node thread, so no callback runs after this
    std::lock_guard<std::recursive_mutex> l(g_mu);
    g_owner = nullptr;
}

Fips::State Fips::state() const {
    {
        std::lock_guard<std::recursive_mutex> l(g_mu);
        if (g_owner != this) return Off;
    }
    return State(t5fips_state());
}

std::string Fips::node_addr() const {
    uint8_t a[16];
    if (state() == Off || !t5fips_node_addr(a)) return "";
    return to_hex(a, 16);
}

bool Fips::send(const std::string& to_hex_s, const std::string& bytes, int timeout_ms) {
    Key32 to;
    if (state() != Up || !from_hex32(to_hex_s, to)) return false;
    return t5fips_send(to.data(), reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(),
                       uint32_t(timeout_ms)) == 1;
}

void Fips::set_on_message(Handler h) {
    std::lock_guard<std::recursive_mutex> l(g_mu);
    on_message_ = std::move(h);
}
void Fips::call_on_message(const std::string& from, const std::string& bytes) {
    std::lock_guard<std::recursive_mutex> l(g_mu);
    if (on_message_) on_message_(from, bytes);
}

#else  // no Rust library in this build

void Fips::set_on_message(Handler h) { on_message_ = std::move(h); }
void Fips::call_on_message(const std::string&, const std::string&) {}

bool Fips::available() { return false; }
bool Fips::start(const Key32&, const FipsConfig&, std::string& err) {
    err = "FIPS is not in this build yet";
    return false;
}
void Fips::stop() {}
Fips::State Fips::state() const { return Off; }
std::string Fips::node_addr() const { return ""; }
bool Fips::send(const std::string&, const std::string&, int) { return false; }

#endif

Fips::~Fips() { stop(); }

}  // namespace t5
