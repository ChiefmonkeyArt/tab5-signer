// Updates over Wi-Fi.
//
// A release is a Nostr file-metadata event (NIP-94, kind 1063) signed by a
// publisher key built into the firmware. It names the version, where the file
// is, its size and its SHA-256. The device only installs a file whose size and
// hash match a release signed by a trusted publisher, and only if it is newer
// than what is running. The new firmware goes into the spare slot; the running
// one stays until the new one has booted and been unlocked once.
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "t5/event.h"

namespace t5 {

constexpr int kReleaseKind = 1063;
// ["t", ...] tag every release carries, so relays can be asked for them.
extern const char* const kReleaseTopic;

struct Release {
    std::string version;  // "1.2.3"
    std::string url;      // https:// (or http:// on your own network)
    std::string sha256;   // lowercase hex
    size_t size = 0;
    std::string summary;  // one line
    std::string notes;    // event content
    int64_t created_at = 0;
    std::string id;
    std::string pubkey;
};

struct UpdateConfig {
    std::vector<std::string> publishers;  // hex pubkeys allowed to sign releases
    std::vector<std::string> relays = {"wss://nos.lol", "wss://relay.damus.io", "wss://relay.primal.net"};
    std::string target = "tab5";              // must match the ["target", ...] tag
    size_t max_size = 6u * 1024u * 1024u;     // size of an app slot
};

// "1.2.3" only. False if malformed.
bool parse_version(const std::string& s, int out[3]);
// -1, 0 or 1. Malformed versions compare lowest.
int compare_versions(const std::string& a, const std::string& b);

// Checks signature, publisher, kind, topic, target, version, URL, hash and size.
bool release_from_event(const Event& ev, const UpdateConfig& cfg, Release& out, std::string& err);

// Asks the relays for releases and returns the newest valid one newer than
// `current`. False with an empty `err` means "you're up to date".
bool find_update(const UpdateConfig& cfg, const std::string& current, Release& out, std::string& err);
// Same, from events already fetched (used by tests).
bool pick_update(const std::vector<Event>& evs, const UpdateConfig& cfg, const std::string& current, Release& out,
                 std::string& err);

// Where the downloaded firmware goes (the Tab5's spare slot, or a file in the simulator).
class UpdateSink {
   public:
    virtual ~UpdateSink() = default;
    virtual bool begin(size_t size, std::string& err) = 0;
    virtual bool write(const uint8_t* p, size_t n, std::string& err) = 0;
    // Throws away what was written.
    virtual void abort() = 0;
    // Called only after size and hash match. Makes the new firmware boot next time.
    virtual bool finish(std::string& err) = 0;
};

// Streams the file into `sink`, checking size and SHA-256 on the way.
// Follows up to 3 redirects (https only). `progress(done, total)` may be null.
bool install_update(const Release& r, UpdateSink& sink, const std::function<void(size_t, size_t)>& progress,
                    std::string& err, const std::atomic<bool>* cancel = nullptr);

}  // namespace t5
