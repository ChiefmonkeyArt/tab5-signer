// Torii Companion firmware entry point (M5Stack Tab5).
#include <bsp/m5stack_tab5.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <nvs_flash.h>

#include "audio.h"
#include "camera.h"
#include "flash_guard.h"
#include "nvs_storage.h"
#include "ota.h"
#include "t5/version.h"
#include "t5/platform.h"
#include "t5apps.h"
#include "t5ui.h"
#include "vpn.h"
#include "wifi.h"

using namespace t5;

static const char* TAG = "t5";

// PBKDF2 rounds for the PIN. The device secret and the 10-try wipe do most of
// the work; this slows guessing if the flash and the secret are both copied.
static constexpr uint32_t kPinRounds = 60000;

static void show_fatal(const char* msg) {
    bsp_display_lock(0);
    lv_obj_t* l = lv_label_create(lv_screen_active());
    lv_label_set_text(l, msg);
    lv_obj_center(l);
    bsp_display_unlock();
}

extern "C" void app_main(void) {
    // Thread stacks go in PSRAM (internal RAM runs out once all the relays connect);
    // flash access is routed through the internal-stack worker. See flash_guard.h.
    flash_guard_start();
    use_psram_thread_stacks();

    // Default NVS holds Wi-Fi PHY calibration only. Secrets live in "signer".
    esp_err_t e = nvs_flash_init();
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }

    bsp_i2c_init();
    bsp_io_expander_pi4ioe_init(bsp_i2c_get_handle());
    bsp_set_charge_qc_en(true);
    bsp_set_charge_en(true);
    bsp_reset_tp();

    bsp_display_cfg_t cfg = {};
    cfg.lvgl_port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    cfg.lvgl_port_cfg.task_stack = 16 * 1024;  // PBKDF2 and QR codes run in UI callbacks
    cfg.buffer_size = BSP_LCD_H_RES * BSP_LCD_V_RES;
    cfg.double_buffer = true;
    cfg.flags.buff_dma = true;
    cfg.flags.buff_spiram = true;
    cfg.flags.sw_rotate = false;  // portrait, as the panel is mounted
    bsp_display_start_with_config(&cfg);
    bsp_display_backlight_on();
    // Threads started from UI callbacks run on the LVGL task; give it the same setting.
    bsp_display_lock(0);
    lv_async_call([](void*) { use_psram_thread_stacks(); }, nullptr);
    bsp_display_unlock();
    ESP_LOGI(TAG, "Torii Companion %s, panel: %s", T5_VERSION, bsp_display_get_panel_ic());

    static NvsStorage st;
    if (!st.begin()) {
        show_fatal("Storage error. See serial log.");
        return;
    }
    static TabDeviceSecret dev(st);
    ESP_LOGI(TAG, "device secret: %s, storage %s", dev.hardware() ? "eFuse HMAC" : "flash (bind in stage 6)",
             st.encrypted() ? "encrypted" : "not encrypted");

    bsp_set_wifi_power_enable(true);
    wifi_start(st);

    static Vault vault(st, dev, kPinRounds);
    static RelayPool pool;
    SignerConfig sc;
    sc.relays = {"wss://relay.nsec.app", "wss://nos.lol"};
    static Signer signer(st, pool, sc);
    AppsConfig ac;
    ac.tunnel = vpn_tunnel();
    ac.call_audio = audio_call_open;
    static CompanionApps apps(st, pool, signer, ac);

    static UiServices svc;
    svc.storage = &st;
    svc.vault = &vault;
    svc.signer = &signer;
    svc.pool = &pool;
    svc.apps = &apps;
    svc.device_label = "Tab5";
    svc.wifi_scan = wifi_scan;
    svc.wifi_connect = wifi_connect;
    svc.wifi_status = wifi_status;
    svc.on_wiped = [] { signer.lock(); };
    svc.scan_start = camera_scan_start;
    svc.scan_stop = camera_scan_stop;
    svc.mic_start = audio_mic_start;
    svc.mic_stop = audio_mic_stop;
    svc.play = audio_play;
    svc.play_stop = audio_play_stop;
    svc.update_sink = ota_sink;
    svc.update = ota_config();
    svc.restart = ota_restart;
    svc.diagnostics = device_diagnostics;
    svc.on_unlocked = ota_confirm;

    bsp_display_lock(0);
    ui_start(&svc);
    bsp_display_unlock();

    for (;;) {
        if (bsp_display_lock(100)) {
            ui_tick();
            bsp_display_unlock();
        }
        vTaskDelay(pdMS_TO_TICKS(30));
    }
}
