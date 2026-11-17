// t5sim: the Tab5 touch interface in a window on the laptop.
//
//   t5sim [--data DIR] [--relay wss://...]... [--scale 0.625]
//
// The window shows the 720 x 1280 Tab5 screen scaled down. Click to tap.
// There is no camera: the "Scan" screen takes a pasted code instead
// (the laptop clipboard is read with one tap).
#include <SDL2/SDL.h>

#include <cstdlib>
#include <string>
#include <vector>

#include "file_storage.h"
#include "lvgl.h"
#include "t5apps.h"
#include "t5/platform.h"
#include "t5ui.h"

using namespace t5;

static int drop_resize(void*, SDL_Event* e) {
    // Keep LVGL at the Tab5 resolution when the window is resized.
    if (e->type == SDL_WINDOWEVENT && e->window.event == SDL_WINDOWEVENT_RESIZED) return 0;
    return 1;
}

static lv_obj_t* scan_ta = nullptr;

static void sim_scan_start(lv_obj_t* parent, std::function<void(const std::string&)> on_code) {
    lv_obj_set_style_bg_color(parent, ui::CARD, 0);
    lv_obj_set_flex_flow(parent, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(parent, 24, 0);
    lv_obj_set_style_pad_row(parent, 20, 0);
    lv_obj_t* l = ui::label(parent, "Simulator: no camera. Paste the QR code's text from the laptop.",
                            &lv_font_montserrat_24, ui::MUTED);
    lv_obj_set_width(l, LV_PCT(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    scan_ta = lv_textarea_create(parent);
    lv_obj_set_size(scan_ta, LV_PCT(100), 260);
    lv_textarea_set_placeholder_text(scan_ta, "Paste a code here");
    lv_obj_set_style_text_font(scan_ta, &lv_font_montserrat_20, 0);
    lv_obj_set_style_bg_color(scan_ta, ui::CARD2, 0);
    lv_obj_set_style_text_color(scan_ta, ui::TEXT, 0);
    lv_obj_set_style_border_width(scan_ta, 0, 0);
    lv_obj_set_style_radius(scan_ta, 20, 0);
    lv_obj_t* ta = scan_ta;
    ui::button(parent, LV_SYMBOL_PASTE "  Paste from laptop", ui::CARD2, [ta] {
        if (char* c = SDL_GetClipboardText()) {
            lv_textarea_set_text(ta, c);
            SDL_free(c);
        }
    });
    ui::button(parent, "Use this code", ui::ACCENT, [ta, on_code] {
        std::string v = lv_textarea_get_text(ta);
        while (!v.empty() && (v.back() == '\n' || v.back() == ' ')) v.pop_back();
        on_code(v);
    });
}

int main(int argc, char** argv) {
    std::string data = std::string(getenv("HOME") ? getenv("HOME") : ".") + "/.tab5-signer-sim";
    std::vector<std::string> relays;
    float scale = 0.625f;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--data" && i + 1 < argc) data = argv[++i];
        else if (a == "--relay" && i + 1 < argc) relays.push_back(argv[++i]);
        else if (a == "--scale" && i + 1 < argc) scale = std::strtof(argv[++i], nullptr);
        else {
            std::fprintf(stderr, "usage: t5sim [--data DIR] [--relay URL]... [--scale 0.625]\n");
            return 2;
        }
    }
    bool custom_relays = !relays.empty();
    if (relays.empty()) relays = {"wss://relay.nsec.app", "wss://nos.lol"};
    if (scale < 0.3f || scale > 2.f) scale = 0.625f;

    FileStorage st(data);
    FileDeviceSecret dev(data + "/device.key");
    Vault vault(st, dev, 200000);
    RelayPool pool;
    SignerConfig cfg;
    cfg.relays = relays;
    Signer signer(st, pool, cfg);
    AppsConfig acfg;
    if (custom_relays) {  // e.g. a local test relay
        acfg.dm_relays = acfg.lookup_relays = relays;
        acfg.quest.score_relays = acfg.quest.profile_relays = relays;
    }
    CompanionApps apps(st, pool, signer, acfg);

    lv_init();
    lv_display_t* disp = lv_sdl_window_create(720, 1280);
    lv_sdl_window_set_title(disp, "Tab5 Signer (simulator)");
    SDL_Renderer* r = static_cast<SDL_Renderer*>(lv_sdl_window_get_renderer(disp));
    SDL_RenderSetLogicalSize(r, 720, 1280);
    SDL_Window* w = SDL_RenderGetWindow(r);
    SDL_SetEventFilter(drop_resize, nullptr);
    SDL_SetWindowSize(w, int(720 * scale), int(1280 * scale));
    lv_sdl_mouse_create();
    // Laptop keyboard types into whichever text box was tapped last.
    lv_group_t* keys = lv_group_create();
    lv_group_set_default(keys);
    lv_indev_set_group(lv_sdl_keyboard_create(), keys);
    lv_sdl_mousewheel_create();

    UiServices svc;
    svc.storage = &st;
    svc.vault = &vault;
    svc.signer = &signer;
    svc.pool = &pool;
    svc.apps = &apps;
    svc.device_label = "laptop simulator";
    svc.scan_start = sim_scan_start;
    svc.scan_stop = [] { scan_ta = nullptr; };
    svc.on_wiped = [&] { signer.lock(); };
    ui_start(&svc);

    for (;;) {
        uint32_t ms = lv_timer_handler();
        ui_tick();
        if (ms > 20) ms = 20;
        SDL_Delay(ms ? ms : 1);
    }
}
