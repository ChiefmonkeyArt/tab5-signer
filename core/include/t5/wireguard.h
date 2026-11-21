// WireGuard tunnel settings: reading a wg-quick config (the text phones use,
// often shown as a QR code), keys, and how the Tab5 keeps the settings.
//
// The tunnel itself is the firmware's job (firmware/main/vpn.cpp). Here is
// only what both the firmware and the simulator share, so it can be tested
// on a laptop.
#pragma once
#include <functional>
#include <string>
#include <vector>

#include "t5/bytes.h"

namespace t5 {

struct WgConfig {
    std::string private_key;    // base64, 32 bytes ([Interface] PrivateKey)
    std::string address;        // this Tab5's tunnel address, IPv4 "10.8.0.2/24"
    std::string dns;            // optional IPv4 DNS server inside the tunnel
    std::string peer_key;       // the server's public key, base64
    std::string preshared_key;  // optional, base64
    std::string host;           // server name or IP
    int port = 51820;
    std::vector<std::string> allowed_ips;  // "0.0.0.0/0" = everything
    int keepalive = 25;  // seconds; the Tab5 is nearly always behind NAT
    // Turned on by the user; off keeps the settings without the tunnel.
    bool enabled = true;
    // With a full tunnel: block all traffic while the tunnel is down,
    // instead of going straight out over Wi-Fi.
    bool block_if_down = false;

    bool has_server() const { return !peer_key.empty() && !host.empty(); }
};

// Reads wg-quick text: [Interface] PrivateKey, Address, DNS and one [Peer]
// with PublicKey, PresharedKey, Endpoint, AllowedIPs, PersistentKeepalive.
// IPv6 addresses are skipped (the Tab5 tunnel carries IPv4). PrivateKey may
// be missing when the key was made on this Tab5. Unknown keys are ignored.
bool wg_parse(const std::string& text, WgConfig& out, std::string& err);

// Everything the tunnel needs is there and well-formed.
bool wg_valid(const WgConfig& c, std::string& err);

// A base64 WireGuard key (32 bytes).
bool wg_key_ok(const std::string& b64);

// AllowedIPs has 0.0.0.0/0: all traffic goes through the tunnel.
bool wg_full_tunnel(const WgConfig& c);

// The tunnel interface's address and netmask, e.g. "10.8.0.2", "255.255.255.0".
// The Tab5 routes through the tunnel by that one subnet (or by default route
// in a full tunnel), so the netmask is the widest AllowedIPs range holding the
// address, else the Address prefix.
bool wg_interface(const WgConfig& c, std::string& ip, std::string& mask);

// AllowedIPs ranges this Tab5 cannot route through the tunnel (outside the
// interface subnet and not a full tunnel). Shown as a warning.
std::vector<std::string> wg_unrouted(const WgConfig& c);

// A new private key (clamped), and the public key for a private key.
std::string wg_new_private_key();
std::string wg_public_key(const std::string& private_b64);

// Settings are kept sealed with a key derived from the unlocked nsec, so
// the tunnel key is as safe as the nsec and the tunnel starts after unlock.
bool wg_seal(const Key32& key, const WgConfig& c, std::string& blob);
bool wg_open(const Key32& key, const std::string& blob, WgConfig& c);

// What the tunnel is doing, for the screen.
struct WgStatus {
    enum State { Off, Waiting, Connecting, Up, Blocked, Failed } state = Off;
    std::string detail;  // one line, e.g. "Waiting for Wi-Fi"
};

// The firmware's tunnel (null members in the simulator, which uses the
// laptop's network).
struct WgTunnel {
    std::function<bool(const WgConfig&, std::string& err)> start;  // replaces a running tunnel
    std::function<void()> stop;
    std::function<WgStatus()> status;
};

}  // namespace t5
