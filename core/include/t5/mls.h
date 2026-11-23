// MLS room member for Cordn rooms (Torii Teams, stage 14). The MLS state
// machine is Rust (mls/, t5mls, linked inside t5fips); this is the C++ side
// plus the Cordn message envelope.
//
// Room messages are Cordn envelopes: an unsigned Nostr event (kind 9 chat by
// default) with an id but no sig, sent as an MLS application message whose
// authenticated data is the sender's pubkey hex. MLS authenticates the
// sender; the envelope keeps the Nostr shape (kind, tags, id) for replies
// and reactions. Every message on the coordinator is sealed with the room's
// exporter key, so the coordinator only sees opaque bytes.
//
// State (signing key, pending key packages, rooms) is one blob: save it to
// sealed storage after every call that changes it.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "t5/bytes.h"
#include "t5/event.h"

struct t5mls_member;  // Rust

namespace t5 {
namespace mls {

// True when the build has the Rust MLS library.
bool available();

// Cordn envelope: id = NIP-01 id, no sig. `ev.pubkey` must be set.
Event make_envelope(const std::string& pubkey, const std::string& content, int kind = 9,
                    const std::vector<Tag>& tags = {}, int64_t created_at = 0);
std::string encode_envelope(const Event& ev);
// Checks it parses, has no sig, its id matches and its pubkey is `sender`.
bool open_envelope(const Bytes& b, const std::string& sender, Event& out, std::string& err);

// Room metadata (group context extension 0xC04D).
struct RoomInfo {
    uint64_t epoch = 0;
    std::vector<std::string> members;  // pubkey hex, by leaf index (empty = blank leaf)
    int me = -1;
    std::string name, description;
    std::vector<std::string> admins;
};

struct Incoming {
    enum Type { App, Commit, Proposal, Other } type = Other;
    std::string sender;     // App: the authenticated sender; Commit: the committer
    Event event;            // App: the envelope, checked
    uint64_t epoch = 0;
    bool removed = false;   // Commit: we were removed (room forgotten)
};

class Member {
   public:
    Member() = default;
    ~Member();
    Member(const Member&) = delete;
    Member& operator=(const Member&) = delete;

    // New identity in MLS: `pubkey` is the device's Nostr pubkey hex.
    bool create(const std::string& pubkey);
    bool load(const Bytes& blob);
    bool save(Bytes& blob);
    bool ready() const { return m_ != nullptr; }
    const std::string& pubkey() const { return pub_; }
    const std::string& error() const { return err_; }

    // A fresh key package (raw KeyPackage, as Cordn publishes it) and its ref (hex).
    bool key_package(int64_t now, Bytes& kp, std::string& ref);
    bool join(const Bytes& welcome, int64_t now, std::string& gid);
    std::vector<std::string> rooms();
    bool info(const std::string& gid, RoomInfo& out);
    // A sealed message from the coordinator.
    bool process(const std::string& gid, const Bytes& sealed, int64_t now, Incoming& out);
    // Sends `ev` (from make_envelope with our pubkey); `sealed` goes to the coordinator.
    bool send(const std::string& gid, const Event& ev, Bytes& sealed);
    bool send_text(const std::string& gid, const std::string& text, Bytes& sealed);
    // Self-update commit (fresh keys), applied locally; post it.
    bool update(const std::string& gid, Bytes& sealed);
    void forget(const std::string& gid);

   private:
    bool fail(const char* what);
    ::t5mls_member* m_ = nullptr;
    std::string pub_, err_;
};

}  // namespace mls
}  // namespace t5
