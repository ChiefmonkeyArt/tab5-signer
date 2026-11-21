// FIPS mesh transport: a microfips leaf node (Rust, fips/) linked to a FIPS
// daemon over UDP. Other nodes are addressed by their Nostr public key,
// because a FIPS node address is derived from the same secp256k1 key.
//
// Builds without the Rust library (the firmware, for now) get a stub where
// available() is false and start() fails.
#pragma once
#include <functional>
#include <string>

#include "t5/bytes.h"

namespace t5 {

struct FipsConfig {
    std::string daemon;      // "host:port" of the FIPS daemon's UDP transport
    std::string daemon_pub;  // the daemon's npub or 64-char hex key
};

class Fips {
   public:
    enum State { Off = 0, Linking = 1, Up = 2 };

    // True when this build includes the FIPS node.
    static bool available();

    // One node per process; starting again restarts it.
    bool start(const Key32& secret, const FipsConfig& cfg, std::string& err);
    void stop();
    State state() const;
    // Our FIPS node address (16 bytes, hex), empty when stopped.
    std::string node_addr() const;

    // Sends `bytes` to the node with Nostr key `to_hex`. Blocks until the
    // peer acknowledges all of it or `timeout_ms` passes.
    bool send(const std::string& to_hex, const std::string& bytes, int timeout_ms = 8000);

    // A complete message from another node: sender key (hex, empty if
    // unknown) and the bytes. Called on the node's thread. Thread-safe to
    // set; an empty function turns delivery off.
    using Handler = std::function<void(const std::string& from_hex, const std::string& bytes)>;
    void set_on_message(Handler h);
    void call_on_message(const std::string& from_hex, const std::string& bytes);  // internal

   private:
    Handler on_message_;

   public:

    ~Fips();
};

}  // namespace t5
