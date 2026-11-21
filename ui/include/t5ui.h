// Touch interface shared by the laptop simulator and the Tab5 firmware.
// Designed for the Tab5's 720 x 1280 portrait screen.
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "lvgl.h"
#include "t5/relay.h"
#include "t5/signer.h"
#include "t5/storage.h"
#include "t5/update.h"
#include "t5/vault.h"

// Montserrat (OFL) with £, € and ≈, falling back to LVGL's built-in fonts for symbols.
LV_FONT_DECLARE(t5_font_24)
LV_FONT_DECLARE(t5_font_28)
LV_FONT_DECLARE(t5_font_32)
LV_FONT_DECLARE(t5_font_48)
LV_FONT_DECLARE(t5_font_80)

namespace t5 {

// Extra apps on the home screen (till, messages, Quest, mesh, clanker).
struct HomeApp {
    std::string name;
    const char* symbol;  // an LV_SYMBOL_* glyph
    lv_color_t color;
    std::function<void()> open;
    std::function<int()> badge;  // unread count, or null
};

class AppHost {
   public:
    virtual ~AppHost() = default;
    virtual std::vector<HomeApp> home_apps() = 0;
    virtual void on_unlock() {}
    virtual void on_lock() {}
    // Extra rows for the Settings screen: label and what a tap opens.
    virtual std::vector<std::pair<std::string, std::function<void()>>> settings_items() { return {}; }
};

struct WifiNetwork {
    std::string ssid;
    int rssi = 0;
    bool secure = true;
};

struct UiServices {
    Storage* storage = nullptr;
    Vault* vault = nullptr;
    Signer* signer = nullptr;
    RelayPool* pool = nullptr;
    AppHost* apps = nullptr;  // till, messages, quest, mesh (may be null)

    // QR scanning. `parent` is where a camera preview may be drawn.
    // `on_code` must be called on the UI thread (use ui_post).
    std::function<void(lv_obj_t* parent, std::function<void(const std::string&)> on_code)> scan_start;
    std::function<void()> scan_stop;

    // Wi-Fi (null in the simulator, which uses the laptop's network).
    std::function<std::vector<WifiNetwork>()> wifi_scan;  // may block a few seconds
    std::function<void(const std::string& ssid, const std::string& pass)> wifi_connect;
    std::function<std::string()> wifi_status;  // one line, e.g. "Connected to Stall"

    // Microphone and speaker for talking to the clanker (null = none).
    // mic_start begins recording 16 kHz mono; mic_stop ends it and returns the samples.
    // play may return before the sound ends; play_stop cuts it short.
    std::function<bool()> mic_start;
    std::function<std::vector<int16_t>()> mic_stop;
    std::function<void(const std::vector<int16_t>& pcm, int rate)> play;
    std::function<void()> play_stop;

    // Updates over Wi-Fi. update_sink null = not supported here.
    // update.publishers empty = this build doesn't trust anyone to publish updates.
    std::function<std::unique_ptr<UpdateSink>()> update_sink;
    UpdateConfig update;
    std::function<void()> restart;
    // Facts for About & self-test, as label/value rows.
    std::function<std::vector<std::pair<std::string, std::string>>()> diagnostics;
    // After every successful PIN unlock (the firmware confirms a fresh update here).
    std::function<void()> on_unlocked;

    // Called after the vault is wiped (the firmware reboots).
    std::function<void()> on_wiped;
    std::string device_label = "Tab5";
    uint32_t auto_lock_ms = 5 * 60 * 1000;
};

void ui_start(UiServices* s);
// Call from the LVGL thread every few ms (after lv_timer_handler).
void ui_tick();
// Run `fn` on the LVGL thread. Safe from any thread.
void ui_post(std::function<void()> fn);

// ---- helpers shared by the app screens ----
namespace ui {
extern const lv_color_t BG, CARD, CARD2, TEXT, MUTED, ACCENT, GOOD, BAD;
lv_obj_t* screen();  // new blank screen with the app background
lv_obj_t* header(lv_obj_t* scr, const char* title, std::function<void()> on_back);
lv_obj_t* content(lv_obj_t* scr);  // scrolling column under the header
lv_obj_t* card(lv_obj_t* parent);
// Drops the invisible parts of emoji sequences (variation selectors, joiners,
// skin tones, keycaps, flag tags) that would draw as boxes. A family emoji
// shows as its people side by side. label() and toast() do this already.
std::string tidy_text(const std::string& text);
lv_obj_t* label(lv_obj_t* parent, const std::string& text, const lv_font_t* font, lv_color_t color);
lv_obj_t* button(lv_obj_t* parent, const char* text, lv_color_t bg, std::function<void()> on_click);
lv_obj_t* qr(lv_obj_t* parent, const std::string& data, int size);
void toast(const std::string& text);
void on_click(lv_obj_t* obj, std::function<void()> fn);
UiServices* services();
// Counts as a touch for auto-lock (e.g. while waiting for a payment).
void touch();
void go_home();
void open_login_scan();
void open_settings();
void show(lv_obj_t* scr);
// Number pad that edits `value`. `on_change` fires after each key.
lv_obj_t* keypad(lv_obj_t* parent, const char* map[], std::function<void(const char* key)> on_key);
}  // namespace ui

}  // namespace t5
