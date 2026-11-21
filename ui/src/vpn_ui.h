#pragma once
#include <functional>
#include <string>

#include "t5/wireguard.h"

namespace t5 {

// What the WireGuard screens need from the apps layer.
struct VpnHooks {
    WgTunnel* tunnel = nullptr;  // members null in the simulator
    std::function<bool(WgConfig&)> load;  // false = nothing saved (or locked)
    // Saves the settings and starts, restarts or stops the tunnel to match.
    std::function<bool(const WgConfig&, std::string& err)> save;
    std::function<void()> forget;
};

// Settings -> WireGuard VPN.
void vpn_show(const VpnHooks& h);

}  // namespace t5
