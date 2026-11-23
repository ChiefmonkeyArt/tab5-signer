// ContextVM client (MCP tool calls over Nostr), as used by Cordn coordinators.
//
// A request is a kind 25910 event signed by the caller whose content is a
// JSON-RPC "tools/call". With encryption on, it is gift-wrapped (kind 21059,
// one-time key, NIP-44 v2, no seal) to the server. The server answers with a
// kind 25910 event tagged "e" = request id, wrapped the same way back.
// Stateless: no MCP initialize round trip. Big replies arrive as CEP-22
// "oversized-transfer" progress frames and are put back together here.
//
// Calls block; run them off the UI thread.
#pragma once
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "t5/dm.h"
#include "t5/event.h"
#include "t5/json.h"
#include "t5/relay.h"

namespace t5 {
namespace cvm {

constexpr int kMessages = 25910;
constexpr int kGiftWrap = 1059;
constexpr int kEphemeralGiftWrap = 21059;
// Requests bigger than this (as a published event) would need an oversized
// upload, which v1 does not do.
constexpr size_t kMaxEventBytes = 48000;

// Gift wrap without a seal: `inner` is already signed; the wrap is signed by
// a one-time key and p-tagged to `to`.
bool wrap(const Event& inner, const Key32& to, int kind, Event& out, std::string& err);
// Decrypts with `me`, checks the inner event's signature.
bool unwrap(const nip59::Identity& me, const Event& gift, Event& inner, std::string& err);

// Identity that holds its own key (a per-session ephemeral key, or tests).
nip59::Identity key_identity(const Secret32& sk);

class Client {
   public:
    Client();
    ~Client();

    // Up to two callers can share one connection (Cordn uses a stable key
    // and an ephemeral one). Add them before configure(); returns its index.
    int add_identity(const nip59::Identity& who);
    void clear_identities();
    bool configure(const std::string& server_hex, const std::vector<std::string>& relays, bool encrypt,
                   std::string& err);
    bool configured() const;
    void stop();
    bool connected() const;

    // tools/call `tool` with `args` (taken over; may be null = {}). On success
    // `result` holds structuredContent, or the first text content parsed as
    // JSON. On failure `err` holds the server's message.
    bool call(int who, const std::string& tool, cJSON* args, Json& result, std::string& err,
              int timeout_ms = 20000);

    // Largest reassembled reply accepted (default 4 MB).
    void set_max_reply_bytes(size_t n) { max_reply_ = n; }
    // Replies that came as an oversized transfer (for tests and diagnostics).
    int big_replies() const {
        std::lock_guard<std::mutex> l(mu_);
        return big_replies_;
    }

   private:
    struct Xfer {
        std::string digest;
        size_t total_bytes = 0;
        int64_t total_chunks = 0;
        int64_t start = 0;
        std::map<int64_t, std::string> chunks;
        size_t have = 0;
    };
    void on_event(const Event& e);
    void on_inner(const Event& inner);
    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::unique_ptr<RelayPool> pool_;
    std::vector<nip59::Identity> ids_;
    Key32 server_{};
    std::string server_hex_;
    bool encrypt_ = true;
    bool configured_ = false;
    int64_t next_id_ = 1;
    size_t max_reply_ = 4 * 1024 * 1024;
    int big_replies_ = 0;
    std::map<std::string, std::string> replies_;  // request event id -> JSON-RPC reply
    std::map<std::string, Xfer> xfers_;           // request event id -> transfer in flight
    std::map<std::string, int> pending_;
};

}  // namespace cvm
}  // namespace t5
