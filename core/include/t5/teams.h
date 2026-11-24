// Torii Teams rooms on the Tab5 (stage 14): the device joins a team's Cordn
// rooms as its own member. MLS runs on the Tab5 (t5::mls); the team's
// coordinator only orders sealed messages.
//
// Setup is a Teams domain: https://teams.<domain>/torii-node.json names the
// coordinator and its relay. Someone in Teams then adds the Tab5 to a room
// (its key package is on the coordinator), or the Tab5 scans a room link
// (cordn1...) and asks to join, and an admin accepts.
//
// Message kinds follow Torii Teams: 9 text, 1111 reply, 7 reaction, 1010
// edit, 5 delete. Settings, MLS state and rooms are stored sealed with keys
// from the nsec. One worker thread syncs while the Tab5 is unlocked; methods
// that talk to the coordinator block.
#pragma once
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "t5/signer.h"
#include "t5/storage.h"

namespace t5 {

struct TeamsConfig {
    std::string domain;       // as typed: "chiefmonkey.art", or a full URL to torii-node.json
    std::string name;         // the team's name from torii-node.json
    std::string coordinator;  // hex
    std::vector<std::string> relays;
    bool configured() const { return coordinator.size() == 64 && !relays.empty(); }
};

struct TeamMessage {
    std::string id;    // envelope id
    std::string from;  // hex; empty for system lines (joins, leaves)
    int64_t at = 0;
    int kind = 9;
    std::string text;
    bool mine = false;
    int state = 1;  // mine: 0 sending, 1 sent, 2 failed
    std::string reply_to;  // id of the message this answers
    std::map<std::string, std::vector<std::string>> reactions;  // emoji -> who
    bool edited = false, deleted = false;
};

struct TeamRoom {
    std::string gid, name, description;
    std::vector<std::string> members;  // hex, including us
    std::vector<std::string> admins;
    std::string last_text;
    int64_t last_at = 0;
    int unread = 0;
    bool removed = false;  // an admin removed the Tab5
};

// A Cordn room link from a QR or a Teams share link: "cordn1...", with or
// without a URL around it. Coordinator and relays are optional in the link.
struct RoomLink {
    std::string gid, coordinator;
    std::vector<std::string> relays;
};
bool parse_room_link(const std::string& text, RoomLink& out);

class Teams {
   public:
    Teams(Storage& st, Signer& signer);
    ~Teams();

    // Fetches torii-node.json for a domain (or a full URL). Blocking.
    static bool lookup(const std::string& domain, TeamsConfig& out, std::string& err);

    TeamsConfig config() const;
    // Saves (sealed) and reconnects. An empty config turns Teams off.
    bool set_config(const TeamsConfig& c, std::string& err);

    // After unlock / on lock.
    bool open(std::string& err);
    void close();
    bool is_open() const;
    // "Not set up", "Connecting…", "Connected to <team>", or the last error.
    std::string status() const;

    std::vector<TeamRoom> rooms() const;  // newest activity first
    std::vector<TeamMessage> messages(const std::string& gid) const;  // oldest first, reactions folded in
    void mark_read(const std::string& gid);
    int unread_total() const;

    // Blocking. `reply_to` is a message id in the room, or empty.
    bool send(const std::string& gid, const std::string& text, const std::string& reply_to, std::string& err);
    bool react(const std::string& gid, const std::string& msg_id, const std::string& emoji, std::string& err);
    // Asks to join the room in a link; an admin accepts it in Teams.
    bool request_join(const std::string& link, std::string& err);
    // Forgets the room on the Tab5 (an admin still removes it in Teams).
    void forget(const std::string& gid);
    // A room is on screen: sync every few seconds instead of every 20.
    void set_active(bool on);

    // The Tab5's own key in rooms (hex), not the owner's npub; empty until
    // opened. Torii Teams shows it as "<owner>'s Tab5" (ADR 0025).
    std::string device_pubkey() const;
    // Another member that is someone's device: its owner (hex) and label.
    bool device_owner(const std::string& hex, std::string& owner, std::string& label) const;

    // Contact names (from Messages); hex when unset.
    std::function<std::string(const std::string& hex)> name_of;
    // Called from the worker whenever rooms or messages change.
    std::function<void()> on_change;

    struct Impl;

   private:
    std::unique_ptr<Impl> d_;
};

}  // namespace t5
