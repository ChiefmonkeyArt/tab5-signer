// WireGuard tunnel on the Tab5 (components/esp_wireguard, over Wi-Fi).
#pragma once
#include "t5/wireguard.h"

namespace t5 {
// The hooks the apps layer uses. Starts the tunnel's task on first use.
WgTunnel vpn_tunnel();
}  // namespace t5
