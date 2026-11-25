// Wi-Fi through the Tab5's ESP32-C6 (ESP-Hosted + esp_wifi_remote).
#include "wifi.h"

#include <esp_event.h>
#include <esp_log.h>
#include <esp_netif.h>
#include <esp_netif_sntp.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>

namespace t5 {

static const char* TAG = "wifi";
static Storage* st_ = nullptr;
static std::mutex mu;
static std::string ssid_now;
static std::atomic<bool> connected{false};
static bool sntp_started = false;
// Only join when a network has been chosen; joining "nothing" fails at once and
// keeps the radio busy, so scans come back empty.
static std::atomic<bool> want{false};
static std::atomic<bool> scanning{false};
static std::atomic<int> last_reason{0};

static void fill(uint8_t* dst, size_t cap, const std::string& v) {
    std::memcpy(dst, v.data(), std::min(cap, v.size()));
}

static void on_event(void*, esp_event_base_t base, int32_t id, void* data) {
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (want) esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        ESP_LOGI(TAG, "joined, waiting for an IP address");
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        auto* d = static_cast<wifi_event_sta_disconnected_t*>(data);
        last_reason = d ? d->reason : 0;
        if (!scanning) ESP_LOGW(TAG, "join failed, reason %d", int(last_reason));
        connected = false;
        if (want && !scanning) esp_wifi_connect();  // keep trying; the driver backs off
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        connected = true;
        auto* g = static_cast<ip_event_got_ip_t*>(data);
        esp_netif_dns_info_t dns{};
        if (g && g->esp_netif) esp_netif_get_dns_info(g->esp_netif, ESP_NETIF_DNS_MAIN, &dns);
        ESP_LOGI(TAG, "online: ip " IPSTR ", gateway " IPSTR ", dns " IPSTR, IP2STR(&g->ip_info.ip),
                 IP2STR(&g->ip_info.gw), IP2STR(&dns.ip.u_addr.ip4));
        if (!sntp_started) {
            esp_sntp_config_t c = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
            esp_netif_sntp_init(&c);
            sntp_started = true;
        }
    }
}

void wifi_start(Storage& st) {
    st_ = &st;
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, nullptr);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, nullptr);
    esp_wifi_set_mode(WIFI_MODE_STA);
    std::string ssid, pass;
    if (st.get_str("wifi.ssid", ssid) && st.get_str("wifi.pass", pass)) {
        wifi_config_t wc = {};
        fill(wc.sta.ssid, sizeof wc.sta.ssid, ssid);
        fill(wc.sta.password, sizeof wc.sta.password, pass);
        esp_wifi_set_config(WIFI_IF_STA, &wc);
        want = true;
        std::lock_guard<std::mutex> l(mu);
        ssid_now = ssid;
    }
    esp_wifi_start();
}

std::vector<WifiNetwork> wifi_scan() {
    std::vector<WifiNetwork> out;
    wifi_scan_config_t sc = {};
    // A join in progress blocks scanning; pause it and pick it up again afterwards.
    scanning = true;
    if (!connected) esp_wifi_disconnect();
    esp_err_t e = esp_wifi_scan_start(&sc, true);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "scan failed: %s, retrying", esp_err_to_name(e));
        vTaskDelay(pdMS_TO_TICKS(500));
        e = esp_wifi_scan_start(&sc, true);
    }
    uint16_t n = 20;
    wifi_ap_record_t recs[20];
    if (e == ESP_OK) esp_wifi_scan_get_ap_records(&n, recs);
    else n = 0;
    scanning = false;
    if (want && !connected) esp_wifi_connect();
    ESP_LOGI(TAG, "scan: %s, %u networks", esp_err_to_name(e), unsigned(n));
    if (e != ESP_OK) return out;
    for (uint16_t i = 0; i < n; i++) {
        std::string s(reinterpret_cast<char*>(recs[i].ssid));
        if (s.empty()) continue;
        if (std::any_of(out.begin(), out.end(), [&](const WifiNetwork& w) { return w.ssid == s; })) continue;
        out.push_back({s, recs[i].rssi, recs[i].authmode != WIFI_AUTH_OPEN});
    }
    return out;
}

void wifi_connect(const std::string& ssid, const std::string& pass) {
    wifi_config_t wc = {};
    fill(wc.sta.ssid, sizeof wc.sta.ssid, ssid);
    fill(wc.sta.password, sizeof wc.sta.password, pass);
    want = true;
    esp_wifi_disconnect();
    esp_wifi_set_config(WIFI_IF_STA, &wc);
    esp_wifi_connect();
    std::memset(&wc, 0, sizeof wc);
    if (st_) {
        st_->put_str("wifi.ssid", ssid);
        st_->put_str("wifi.pass", pass);
    }
    std::lock_guard<std::mutex> l(mu);
    ssid_now = ssid;
}

bool wifi_online() { return connected; }

std::string wifi_status() {
    std::lock_guard<std::mutex> l(mu);
    if (connected) return "Connected to " + ssid_now;
    if (!ssid_now.empty()) {
        switch (last_reason.load()) {
            case WIFI_REASON_AUTH_FAIL:
            case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
            case WIFI_REASON_HANDSHAKE_TIMEOUT:
            case WIFI_REASON_MIC_FAILURE:
                return "Can't join " + ssid_now + ": check the password";
            case WIFI_REASON_NO_AP_FOUND:
                return "Can't find " + ssid_now + " (the Tab5 needs 2.4 GHz)";
            default:
                return "Joining " + ssid_now + "...";
        }
    }
    return "Not connected";
}

}  // namespace t5
