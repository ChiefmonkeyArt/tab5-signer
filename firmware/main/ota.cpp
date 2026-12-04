// Updates over Wi-Fi into the spare app slot, with rollback, plus device facts.
#include "ota.h"

#include <bsp/m5stack_tab5.h>
#include <esp_app_desc.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_netif.h>
#include <esp_ota_ops.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <esp_wifi.h>

#include <cstdio>
#include <sstream>

#include "flash_guard.h"
#include "t5/bytes.h"
#include "t5/nip19.h"
#include "wifi.h"

namespace t5 {

static const char* TAG = "ota";

namespace {
class OtaSink : public UpdateSink {
   public:
    bool begin(size_t size, std::string& err) override {
        // The download runs on a thread with a PSRAM stack; flash calls can't.
        esp_err_t e = ESP_FAIL;
        on_internal_stack([&] {
            part_ = esp_ota_get_next_update_partition(nullptr);
            if (part_ && size <= part_->size) e = esp_ota_begin(part_, size, &h_);
        });
        if (!part_ || size > part_->size) {
            err = "no room for the update";
            return false;
        }
        if (e != ESP_OK) {
            err = std::string("couldn't prepare the spare slot: ") + esp_err_to_name(e);
            return false;
        }
        open_ = true;
        ESP_LOGI(TAG, "writing %u bytes to %s", unsigned(size), part_->label);
        return true;
    }
    bool write(const uint8_t* p, size_t n, std::string& err) override {
        esp_err_t e = ESP_FAIL;
        on_internal_stack([&] { e = esp_ota_write(h_, p, n); });
        if (e != ESP_OK) {
            err = std::string("write failed: ") + esp_err_to_name(e);
            return false;
        }
        return true;
    }
    void abort() override {
        if (open_) on_internal_stack([&] { esp_ota_abort(h_); });
        open_ = false;
    }
    bool finish(std::string& err) override {
        // esp_ota_end checks the image (and its Secure Boot signature on hardened builds).
        esp_err_t e = ESP_FAIL;
        on_internal_stack([&] { e = esp_ota_end(h_); });
        open_ = false;
        if (e != ESP_OK) {
            err = e == ESP_ERR_OTA_VALIDATE_FAILED ? "the file isn't valid firmware for this Tab5"
                                                   : std::string("couldn't finish: ") + esp_err_to_name(e);
            return false;
        }
        on_internal_stack([&] { e = esp_ota_set_boot_partition(part_); });
        if (e != ESP_OK) {
            err = std::string("couldn't switch slots: ") + esp_err_to_name(e);
            return false;
        }
        ESP_LOGI(TAG, "next boot: %s", part_->label);
        return true;
    }
    ~OtaSink() override { abort(); }

   private:
    const esp_partition_t* part_ = nullptr;
    esp_ota_handle_t h_ = 0;
    bool open_ = false;
};
}  // namespace

std::unique_ptr<UpdateSink> ota_sink() { return std::unique_ptr<UpdateSink>(new OtaSink()); }

void ota_confirm() {
    on_internal_stack([] {
        esp_ota_img_states_t st;
        if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &st) == ESP_OK &&
            st == ESP_OTA_IMG_PENDING_VERIFY) {
            esp_ota_mark_app_valid_cancel_rollback();
            ESP_LOGI(TAG, "new firmware confirmed");
        }
    });
}

void ota_restart() {
    ESP_LOGI(TAG, "restarting");
    esp_restart();
}

UpdateConfig ota_config() {
    UpdateConfig c;
    std::string pub = CONFIG_T5_UPDATE_PUBLISHER;
    Key32 k;
    if (!pub.empty() && parse_pubkey(pub, k)) c.publishers = {to_hex(k)};
    else if (!pub.empty()) ESP_LOGW(TAG, "T5_UPDATE_PUBLISHER isn't a valid key; updates off");
    c.relays.clear();
    std::stringstream ss(CONFIG_T5_UPDATE_RELAYS);
    std::string r;
    while (std::getline(ss, r, ','))
        if (!r.empty()) c.relays.push_back(r);
    return c;
}

static const char* reset_reason() {
    switch (esp_reset_reason()) {
        case ESP_RST_POWERON: return "power on";
        case ESP_RST_SW: return "restart";
        case ESP_RST_PANIC: return "crash";
        case ESP_RST_INT_WDT:
        case ESP_RST_TASK_WDT:
        case ESP_RST_WDT: return "watchdog";
        case ESP_RST_BROWNOUT: return "low power";
        case ESP_RST_DEEPSLEEP: return "sleep";
        default: return "other";
    }
}

std::vector<std::pair<std::string, std::string>> device_diagnostics() {
    std::vector<std::pair<std::string, std::string>> d;
    char b[64];
    d.push_back({"Build", esp_app_get_description()->date});
    d.push_back({"Screen", bsp_display_get_panel_ic()});
    const esp_partition_t* run = esp_ota_get_running_partition();
    esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
    on_internal_stack([&] { esp_ota_get_state_partition(run, &st); });
    std::snprintf(b, sizeof b, "%s%s", run ? run->label : "?", st == ESP_OTA_IMG_PENDING_VERIFY ? " (on trial)" : "");
    d.push_back({"Slot", b});
    std::snprintf(b, sizeof b, "%u KB free of %u KB", unsigned(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
                  unsigned(heap_caps_get_total_size(MALLOC_CAP_SPIRAM) / 1024));
    d.push_back({"PSRAM", b});
    std::snprintf(b, sizeof b, "%u KB free", unsigned(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
    d.push_back({"RAM", b});
    d.push_back({"Last start", reset_reason()});
    uint64_t s = esp_timer_get_time() / 1000000;
    std::snprintf(b, sizeof b, "%uh %02um", unsigned(s / 3600), unsigned(s / 60 % 60));
    d.push_back({"Up for", b});
    d.push_back({"Wi-Fi", wifi_status()});
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        std::snprintf(b, sizeof b, "%d dBm", ap.rssi);
        d.push_back({"Signal", b});
    }
    esp_netif_ip_info_t ip;
    esp_netif_t* nif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (nif && esp_netif_get_ip_info(nif, &ip) == ESP_OK && ip.ip.addr) {
        std::snprintf(b, sizeof b, IPSTR, IP2STR(&ip.ip));
        d.push_back({"IP", b});
    }
    return d;
}

}  // namespace t5
