// WireGuard tunnel on the Tab5.
//
// One task owns the tunnel. It waits for Wi-Fi and a synced clock (the
// handshake carries a timestamp), resolves the server once per attempt (the
// library is handed an IP, so a failed lookup can't leave a half-made
// interface), connects, and watches the peer:
//   - split tunnel: lwIP sends the tunnel subnet through it, the rest over Wi-Fi;
//   - full tunnel: once up, the tunnel is the default route and its DNS is used;
//   - full tunnel + "block if down": the tunnel is the default route from the
//     start, so while it is down packets are dropped, not sent over Wi-Fi;
//     and until it is up, the Tab5's own connections (relays, mints, the AI
//     gateway, updates) wait at net_set_gate, DNS lookups included.
// If the peer stays down for 2 minutes the tunnel is rebuilt (the server's
// IP may have changed).
#include "vpn.h"

#include <esp_log.h>
#include <esp_wireguard.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <lwip/dns.h>
#include <lwip/netdb.h>
#include <lwip/netif.h>

#include <cstring>
#include <ctime>
#include <mutex>

#include "t5/bytes.h"
#include "t5/net.h"
#include "wifi.h"

namespace t5 {

static const char* TAG = "vpn";
static std::mutex mu;
static WgConfig want;
static bool want_on = false;
static unsigned gen = 0;  // bumped on every start/stop
static WgStatus status_now;
static TaskHandle_t task = nullptr;

static void set_status(WgStatus::State s, const std::string& d = "") {
    std::lock_guard<std::mutex> l(mu);
    status_now.state = s;
    status_now.detail = d;
}

static bool resolve(const std::string& host, std::string& ip) {
    addrinfo hints = {}, *res = nullptr;
    hints.ai_family = AF_INET;  // the tunnel carries IPv4; prefer an IPv4 server address
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || !res) return false;
    char b[16];
    inet_ntop(AF_INET, &((sockaddr_in*)res->ai_addr)->sin_addr, b, sizeof b);
    freeaddrinfo(res);
    ip = b;
    return true;
}

struct Live {
    wireguard_config_t wc = ESP_WIREGUARD_CONFIG_DEFAULT();
    wireguard_ctx_t ctx = {};
    std::string sk, pk, psk, ip, mask, endpoint;
    bool inited = false, connected = false, is_default = false, dns_set = false;
    ip_addr_t old_dns = {};
    int64_t since = 0;  // when the current attempt started (s)
};

static void wipe(std::string& s) {
    if (!s.empty()) secure_zero(&s[0], s.size());
    s.clear();
}

static void use_dns(Live& L, const WgConfig& c) {
    if (c.dns.empty() || L.dns_set) return;
    ip_addr_t d;
    if (!ipaddr_aton(c.dns.c_str(), &d)) return;
    L.old_dns = *dns_getserver(0);
    dns_setserver(0, &d);
    L.dns_set = true;
}

static void restore_dns(Live& L) {
    if (!L.dns_set) return;
    dns_setserver(0, &L.old_dns);
    L.dns_set = false;
}

static void teardown(Live& L) {
    if (L.connected) {
        esp_wireguard_disconnect(&L.ctx);  // also puts back the Wi-Fi default route
        L.connected = false;
    }
    L.is_default = false;
    restore_dns(L);
    wipe(L.sk);
    wipe(L.psk);
}

static bool bring_up(Live& L, const WgConfig& c) {
    std::string server;
    if (!resolve(c.host, server)) {
        set_status(WgStatus::Failed, "Can't find " + c.host);
        return false;
    }
    if (!wg_interface(c, L.ip, L.mask)) {
        set_status(WgStatus::Failed, "Bad tunnel address");
        return false;
    }
    L.sk = c.private_key;
    L.pk = c.peer_key;
    L.psk = c.preshared_key;
    L.endpoint = server;
    L.wc = ESP_WIREGUARD_CONFIG_DEFAULT();
    L.wc.private_key = &L.sk[0];
    L.wc.public_key = &L.pk[0];
    L.wc.preshared_key = L.psk.empty() ? nullptr : &L.psk[0];
    L.wc.allowed_ip = &L.ip[0];
    L.wc.allowed_ip_mask = &L.mask[0];
    L.wc.endpoint = &L.endpoint[0];
    L.wc.port = c.port;
    L.wc.persistent_keepalive = c.keepalive;
    L.wc.netif_key = "WIFI_STA_DEF";
    if (!L.inited) {
        if (esp_wireguard_init(&L.wc, &L.ctx) != ESP_OK) {
            set_status(WgStatus::Failed, "WireGuard did not start");
            return false;
        }
        L.inited = true;
    }
    L.ctx.config = &L.wc;
    if (esp_wireguard_connect(&L.ctx) != ESP_OK) {
        set_status(WgStatus::Failed, "WireGuard did not start");
        return false;
    }
    L.connected = true;
    L.since = time(nullptr);
    ESP_LOGI(TAG, "tunnel %s/%s to %s:%d (%s)", L.ip.c_str(), L.mask.c_str(), c.host.c_str(), c.port,
             wg_full_tunnel(c) ? "all traffic" : "split");
    if (wg_full_tunnel(c) && c.block_if_down) {
        esp_wireguard_set_default(&L.ctx);
        L.is_default = true;
        use_dns(L, c);
    }
    return true;
}

static void run(void*) {
    Live L;
    unsigned seen = ~0u;
    WgConfig c;
    bool on = false;
    int64_t retry_at = 0;
    for (;;) {
        {
            std::lock_guard<std::mutex> l(mu);
            if (gen != seen) {
                seen = gen;
                on = want_on;
                wipe(c.private_key);
                c = want;
                teardown(L);
                retry_at = 0;
            }
        }
        int64_t now = time(nullptr);
        if (!on) {
            set_status(WgStatus::Off);
        } else if (!L.connected) {
            bool block = wg_full_tunnel(c) && c.block_if_down;
            if (!wifi_online()) {
                set_status(block ? WgStatus::Blocked : WgStatus::Waiting, "Waiting for Wi-Fi");
            } else if (now < 1700000000) {
                set_status(WgStatus::Waiting, "Waiting for the clock");
            } else if (now >= retry_at) {
                set_status(WgStatus::Connecting, "Connecting…");
                if (!bring_up(L, c)) {
                    teardown(L);
                    retry_at = now + 15;
                }
            }
        } else {
            bool up = esp_wireguardif_peer_is_up(&L.ctx) == ESP_OK;
            bool full = wg_full_tunnel(c);
            if (up) {
                if (full && !L.is_default) {
                    esp_wireguard_set_default(&L.ctx);
                    L.is_default = true;
                }
                if (full) use_dns(L, c);
                L.since = now;
                set_status(WgStatus::Up);
            } else {
                if (full && L.is_default && !c.block_if_down) {
                    netif_set_default(L.ctx.netif_default);  // back to plain Wi-Fi until it returns
                    L.is_default = false;
                    restore_dns(L);
                }
                if (full && c.block_if_down) set_status(WgStatus::Blocked, "Tunnel down, traffic blocked");
                else set_status(WgStatus::Connecting, "Connecting…");
                if (now - L.since > 120) {
                    ESP_LOGW(TAG, "peer down for 2 minutes, rebuilding");
                    teardown(L);
                }
            }
        }
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
    }
}

static void ensure_task() {
    if (!task) xTaskCreate(run, "vpn", 6 * 1024, nullptr, 5, &task);
}

WgTunnel vpn_tunnel() {
    net_set_gate([](std::string& why) {
        std::lock_guard<std::mutex> l(mu);
        if (!want_on || !want.block_if_down || !wg_full_tunnel(want) || status_now.state == WgStatus::Up) return true;
        why = "waiting for the WireGuard tunnel";
        return false;
    });
    WgTunnel t;
    t.start = [](const WgConfig& c, std::string& err) {
        if (!wg_valid(c, err)) return false;
        {
            std::lock_guard<std::mutex> l(mu);
            wipe(want.private_key);
            want = c;
            want_on = true;
            gen++;
        }
        ensure_task();
        xTaskNotifyGive(task);
        return true;
    };
    t.stop = [] {
        {
            std::lock_guard<std::mutex> l(mu);
            if (!want_on) return;
            wipe(want.private_key);
            want = WgConfig{};
            want_on = false;
            gen++;
        }
        if (task) xTaskNotifyGive(task);
    };
    t.status = [] {
        std::lock_guard<std::mutex> l(mu);
        return status_now;
    };
    return t;
}

}  // namespace t5
