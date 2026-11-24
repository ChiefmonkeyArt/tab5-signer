// Private messages (NIP-17): kind 14 chat messages, sealed (kind 13) and
// gift-wrapped (kind 1059, NIP-59) so relays see neither the sender, the
// text nor the real time. Works with 0xchat, Amethyst, Coracle, Flotilla...
//
// Conversations are stored encrypted with a key from the nsec. Methods that
// talk to relays block; call them from a worker thread.
#pragma once
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "t5/event.h"
#include "t5/relay.h"
#include "t5/signer.h"
#include "t5/storage.h"

namespace t5 {

class Fips;

namespace nip59 {

// Who is wrapping or unwrapping: the user's key, behind the signer.
struct Identity {
    Key32 pub{};
    std::function<bool(Event&)> sign;
    std::function<bool(const Key32& peer, const std::string& in, std::string& out)> encrypt, decrypt;
};
Identity from_signer(Signer& s);

// Unsigned event with its id set; pubkey = me.
Event rumor(const Key32& me, int kind, const std::vector<Tag>& tags, const std::string& content);
// rumor -> seal (13, signed by me) -> gift wrap (1059, one-time key) for `to`.
// `extra` adds outer tags to the gift wrap (calls use "k" and "expiration").
bool wrap(const Identity& me, const Event& rumor, const Key32& to, Event& out, std::string& err,
          const std::vector<Tag>& extra = {});
// Reverses wrap(); checks the seal's signature and that it matches the rumor.
bool unwrap(const Identity& me, const Event& gift, Event& rumor, std::string& err);

}  // namespace nip59

// A conversation is one person (their hex pubkey) or a group: "g:" + 32 hex
// chars, from the sorted member list. NIP-17 groups are just messages
// p-tagged to everyone; the member set is the room.
inline bool is_group_id(const std::string& id) { return id.size() == 34 && id.compare(0, 2, "g:") == 0; }
constexpr size_t kMaxGroupMembers = 12;  // others, not counting me

struct DmMessage {
    std::string id;  // rumor id
    std::string from;  // sender hex (shown in groups)
    int64_t at = 0;
    bool mine = false;
    std::string text;
    int state = 0;  // mine: 0 sending, 1 sent (a relay accepted it), 2 failed
    bool fips = false;  // mine: their FIPS node acknowledged it (no relay needed)
};

struct DmThread {
    std::string peer;  // hex pubkey, or a group id
    bool group = false;
    std::vector<std::string> members;  // groups: everyone but me
    std::string name;  // from their profile, may be empty
    std::string last_text;
    int64_t last_at = 0;
    int unread = 0;
};

class Messenger {
   public:
    Messenger(Storage& st, Signer& signer);
    ~Messenger();

    // Opens stored conversations and starts listening on `relays` (also used
    // as our NIP-17 message relays). `lookup` finds profiles and other people's
    // message relays; empty = purplepag.es, damus, nos.lol. Needs the signer unlocked.
    bool open(const std::vector<std::string>& relays, std::string& err,
              const std::vector<std::string>& lookup = {});
    void close();
    bool is_open() const;

    std::vector<DmThread> threads() const;  // newest first
    std::vector<DmMessage> messages(const std::string& peer) const;
    void mark_read(const std::string& peer);
    int unread_total() const;
    std::string name_of(const std::string& peer) const;  // name or short npub
    // Looks up someone's profile name (kind 0) once, for name_of. Teams rooms use it.
    void want_name(const std::string& peer);

    // npub, nprofile, hex or nostr: URI. Starts a conversation (no message yet).
    bool add_contact(const std::string& who, std::string& peer, std::string& err);
    void forget(const std::string& peer);

    // Group chat with 2 to kMaxGroupMembers other people (npub, hex...).
    // `subject` names it (NIP-17 "subject" tag) and may be empty.
    bool create_group(const std::vector<std::string>& who, const std::string& subject, std::string& id,
                      std::string& err);
    std::vector<std::string> members(const std::string& id) const;  // everyone but me
    // Renames the group for everyone (sent with a short notice message).
    bool rename_group(const std::string& id, const std::string& subject, std::string& err);

    // Wraps for them and for me, publishes to their message relays (NIP-17
    // kind 10050) or ours. Blocking, up to ~10 s (longer for big groups).
    // In a group, true if at least one member got it; `err` then names
    // anyone it didn't reach.
    bool send(const std::string& peer, const std::string& text, std::string& err);

    // Our own kind 10050 list, so other apps know where to send.
    std::vector<std::string> relays() const;
    bool relays_published() const;
    bool publish_relays(std::string& err);

    // Optional FIPS mesh transport. When the node is up, each gift wrap goes
    // straight to the recipient's FIPS node (their npub is their address);
    // relays are the fallback. Gift wraps arriving over FIPS are handled
    // like ones from relays. Pass nullptr to turn it off.
    void set_fips(Fips* f);

    // Called from network threads whenever something changes.
    std::function<void()> on_change;

    // Calls (stage 13): NIP-100 kind 25050 rumors arrive here instead of the
    // chat (any thread; set it before open()). send_signal wraps one for
    // `to` only, with a "k" tag and a 60 s expiration, and delivers it like
    // a message (FIPS first, then their message relays). Blocking.
    std::function<void(const Event& rumor)> on_signal;
    bool send_signal(const std::string& to, const Event& rumor, int wrap_kind, std::string& err);
    // Someone you have written to (strangers who write first are not contacts).
    bool is_contact(const std::string& peer) const;

   private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

}  // namespace t5
