// Updates over Wi-Fi, and the About & self-test screen used on day one.
#include "system_ui.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <thread>

#include "t5/nip19.h"
#include "t5/platform.h"
#include "t5/version.h"
#include "t5ui.h"

namespace t5 {
namespace ui {

static lv_obj_t* wrap(lv_obj_t* p, const std::string& t, const lv_font_t* f, lv_color_t c) {
    lv_obj_t* l = label(p, t, f, c);
    lv_obj_set_width(l, LV_PCT(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    return l;
}

static std::string mb(size_t n) {
    char b[32];
    std::snprintf(b, sizeof b, "%.1f MB", double(n) / (1024.0 * 1024.0));
    return b;
}

// Lives as long as the screen; background work checks `alive` before touching it.
struct UpdState {
    std::atomic<bool> alive{true};
    std::atomic<bool> cancel{false};
    std::atomic<bool> busy{false};
    lv_obj_t* status = nullptr;
    lv_obj_t* box = nullptr;  // release details / progress
    lv_obj_t* check = nullptr;
    Release rel;
};

static void upd_install(std::shared_ptr<UpdState> st);

static void upd_show_release(std::shared_ptr<UpdState> st) {
    lv_obj_clean(st->box);
    lv_obj_remove_flag(st->box, LV_OBJ_FLAG_HIDDEN);
    const Release& r = st->rel;
    label(st->box, "Version " + r.version, &lv_font_montserrat_32, TEXT);
    if (!r.summary.empty()) wrap(st->box, r.summary, &lv_font_montserrat_24, TEXT);
    if (!r.notes.empty()) wrap(st->box, r.notes, &lv_font_montserrat_24, MUTED);
    Key32 pk;
    std::string who = r.pubkey.substr(0, 12);
    if (from_hex32(r.pubkey, pk)) who = npub_encode(pk).substr(0, 20) + "...";
    wrap(st->box, mb(r.size) + "  -  signed by " + who, &lv_font_montserrat_20, MUTED);
    button(st->box, LV_SYMBOL_DOWNLOAD "  Download and install", ACCENT, [st] { upd_install(st); });
}

static void upd_check(std::shared_ptr<UpdState> st) {
    if (st->busy.exchange(true)) return;
    lv_label_set_text(st->status, "Checking relays...");
    lv_obj_add_flag(st->box, LV_OBJ_FLAG_HIDDEN);
    UpdateConfig cfg = services()->update;
    std::thread([st, cfg] {
        Release r;
        std::string err;
        bool found = find_update(cfg, T5_VERSION, r, err);
        ui_post([st, found, r, err] {
            st->busy = false;
            if (!st->alive) return;
            if (found) {
                st->rel = r;
                lv_label_set_text(st->status, "A new version is ready.");
                upd_show_release(st);
            } else {
                lv_label_set_text(st->status, err.empty() ? "You're up to date." : err.c_str());
            }
        });
    }).detach();
}

static void upd_install(std::shared_ptr<UpdState> st) {
    if (st->busy.exchange(true)) return;
    UiServices* S = services();
    std::shared_ptr<UpdateSink> sink(S->update_sink ? S->update_sink().release() : nullptr);
    if (!sink) {
        st->busy = false;
        toast("Updates aren't supported here");
        return;
    }
    lv_obj_clean(st->box);
    if (st->check) lv_obj_add_flag(st->check, LV_OBJ_FLAG_HIDDEN);
    lv_label_set_text(st->status, ("Installing " + st->rel.version + ". Keep the Tab5 plugged in.").c_str());
    lv_obj_t* bar = lv_bar_create(st->box);
    lv_obj_set_size(bar, LV_PCT(100), 28);
    lv_bar_set_range(bar, 0, 1000);
    lv_obj_set_style_bg_color(bar, CARD2, 0);
    lv_obj_set_style_bg_color(bar, ACCENT, LV_PART_INDICATOR);
    lv_obj_t* pl = label(st->box, "Starting...", &lv_font_montserrat_24, MUTED);
    button(st->box, "Cancel", CARD2, [st] { st->cancel = true; });
    Release r = st->rel;
    std::thread([st, sink, r, bar, pl] {
        uint64_t last = 0;
        std::string err;
        bool ok = install_update(
            r, *sink,
            [&](size_t done, size_t total) {
                uint64_t now = platform_millis();
                if (now - last < 250 && done < total) return;
                last = now;
                ui_post([st, bar, pl, done, total] {
                    touch();  // a long download shouldn't lock the screen
                    if (!st->alive) return;
                    lv_bar_set_value(bar, int32_t(done * 1000 / total), LV_ANIM_OFF);
                    lv_label_set_text(pl, (mb(done) + " of " + mb(total)).c_str());
                });
            },
            err, &st->cancel);
        ui_post([st, ok, err, r] {
            st->busy = false;
            if (!st->alive) {
                if (ok) toast("Update " + r.version + " ready. Restart to use it.");
                return;
            }
            lv_obj_clean(st->box);
            if (ok) {
                lv_label_set_text(st->status, ("Version " + r.version + " is installed.").c_str());
                wrap(st->box,
                     "Restart to use it. If it doesn't start properly, the Tab5 goes back to this version by "
                     "itself. Enter your PIN after the restart to keep the new one.",
                     &lv_font_montserrat_24, MUTED);
                button(st->box, LV_SYMBOL_REFRESH "  Restart now", ACCENT, [] {
                    if (services()->restart) services()->restart();
                });
            } else {
                lv_label_set_text(st->status, ("Not installed: " + err).c_str());
                if (st->check) lv_obj_remove_flag(st->check, LV_OBJ_FLAG_HIDDEN);
                button(st->box, "Try again", CARD2, [st] {
                    st->cancel = false;
                    upd_install(st);
                });
            }
        });
    }).detach();
}

void show_updates() {
    UiServices* S = services();
    auto st = std::make_shared<UpdState>();
    lv_obj_t* s = screen();
    header(s, "Updates", [] { open_settings(); });
    lv_obj_t* c = content(s);
    lv_obj_t* cur = card(c);
    label(cur, "Installed", &lv_font_montserrat_24, MUTED);
    label(cur, std::string("Torii Companion ") + T5_VERSION, &lv_font_montserrat_32, TEXT);
    st->status = wrap(cur, "", &lv_font_montserrat_24, MUTED);
    st->box = card(c);
    lv_obj_add_flag(st->box, LV_OBJ_FLAG_HIDDEN);
    auto* holder = new std::shared_ptr<UpdState>(st);
    lv_obj_add_event_cb(
        s,
        [](lv_event_t* e) {
            auto* h = static_cast<std::shared_ptr<UpdState>*>(lv_event_get_user_data(e));
            (*h)->alive = false;
            (*h)->cancel = true;  // leaving (or auto-lock) stops a download
            delete h;
        },
        LV_EVENT_DELETE, holder);

    if (!S->update_sink) {
        lv_label_set_text(st->status, "Updates over Wi-Fi aren't available on this device.");
    } else if (S->update.publishers.empty()) {
        lv_label_set_text(st->status,
                          "This build doesn't name an update publisher, so it never installs updates. "
                          "Flash it again from a computer instead.");
    } else {
        lv_label_set_text(st->status, "Only releases signed by the publisher built into this firmware are accepted.");
        st->check = button(c, LV_SYMBOL_REFRESH "  Check for updates", CARD2, [st] { upd_check(st); });
        lv_obj_move_to_index(st->box, -1);
    }
    show(s);
}

// ---------------------------------------------------------------- self-test

static void show_touch_test();
static void show_colour_test(int step);

static std::vector<int16_t> tone(int rate) {
    // Three rising notes, so a dead or crackling speaker is obvious.
    std::vector<int16_t> pcm;
    const double notes[] = {523.25, 659.25, 783.99};
    for (double f : notes)
        for (int i = 0; i < rate / 3; i++) {
            double env = std::min(1.0, std::min(i, rate / 3 - i) / 400.0);
            pcm.push_back(int16_t(9000 * env * std::sin(2 * M_PI * f * i / rate)));
        }
    return pcm;
}

static std::string report_text() {
    UiServices* S = services();
    std::string t = std::string("Torii Companion ") + T5_VERSION + "\n";
    if (S->diagnostics)
        for (auto& kv : S->diagnostics()) t += kv.first + ": " + kv.second + "\n";
    return t;
}

void show_selftest() {
    UiServices* S = services();
    lv_obj_t* s = screen();
    header(s, "About & self-test", [] { open_settings(); });
    lv_obj_t* c = content(s);

    lv_obj_t* d = card(c);
    label(d, "This device", &lv_font_montserrat_28, TEXT);
    std::vector<std::pair<std::string, std::string>> rows = {{"Version", T5_VERSION}};
    if (S->diagnostics)
        for (auto& kv : S->diagnostics()) rows.push_back(kv);
    for (auto& kv : rows) {
        lv_obj_t* row = lv_obj_create(d);
        lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_pad_all(row, 0, 0);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_t* k = label(row, kv.first, &lv_font_montserrat_24, MUTED);
        lv_obj_align(k, LV_ALIGN_LEFT_MID, 0, 0);
        lv_obj_t* v = label(row, kv.second, &lv_font_montserrat_24, TEXT);
        lv_obj_set_width(v, 400);
        lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
        lv_label_set_long_mode(v, LV_LABEL_LONG_DOT);
        lv_obj_align(v, LV_ALIGN_RIGHT_MID, 0, 0);
    }

    lv_obj_t* t = card(c);
    label(t, "Hardware tests", &lv_font_montserrat_28, TEXT);
    wrap(t, "Tick each one off in docs/HARDWARE-TEST.md.", &lv_font_montserrat_24, MUTED);
    button(t, "Touch", CARD2, [] { show_touch_test(); });
    button(t, "Screen colours", CARD2, [] { show_colour_test(0); });
    if (S->play)
        button(t, LV_SYMBOL_VOLUME_MAX "  Speaker", CARD2, [] {
            services()->play(tone(16000), 16000);
            toast("Three rising notes?");
        });
    if (S->mic_start && S->mic_stop && S->play)
        button(t, LV_SYMBOL_AUDIO "  Microphone (3 s)", CARD2, [] {
            if (!services()->mic_start()) {
                toast("Microphone didn't start");
                return;
            }
            toast("Speak now...");
            lv_timer_t* tm = lv_timer_create(
                [](lv_timer_t* tt) {
                    auto pcm = services()->mic_stop();
                    if (pcm.empty()) toast("Nothing recorded");
                    else {
                        toast("Playing it back");
                        services()->play(pcm, 16000);
                    }
                    lv_timer_delete(tt);
                },
                3000, nullptr);
            lv_timer_set_repeat_count(tm, 1);
        });
    if (S->scan_start) {
        lv_obj_t* cam = card(c);
        label(cam, "Camera", &lv_font_montserrat_28, TEXT);
        lv_obj_t* res = wrap(cam, "Show it any QR code.", &lv_font_montserrat_24, MUTED);
        lv_obj_t* view = lv_obj_create(cam);
        lv_obj_set_size(view, LV_PCT(100), 420);
        lv_obj_set_style_bg_color(view, lv_color_black(), 0);
        lv_obj_set_style_border_width(view, 0, 0);
        lv_obj_set_style_pad_all(view, 0, 0);
        lv_obj_remove_flag(view, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(view, LV_OBJ_FLAG_HIDDEN);
        button(cam, LV_SYMBOL_EYE_OPEN "  Start camera", CARD2, [view, res] {
            lv_obj_remove_flag(view, LV_OBJ_FLAG_HIDDEN);
            services()->scan_start(view, [res](const std::string& code) {
                lv_label_set_text(res, (LV_SYMBOL_OK " Read: " + code.substr(0, 80)).c_str());
                lv_obj_set_style_text_color(res, GOOD, 0);
            });
        });
        lv_obj_add_event_cb(
            s, [](lv_event_t*) { if (services()->scan_stop) services()->scan_stop(); }, LV_EVENT_SCREEN_UNLOAD_START,
            nullptr);
    }

    lv_obj_t* rep = card(c);
    label(rep, "Test report", &lv_font_montserrat_28, TEXT);
    wrap(rep, "Scan with your phone to paste these details into a bug report. No keys are included.",
         &lv_font_montserrat_24, MUTED);
    qr(rep, report_text(), 360);
    // Keep the page at the top when a keyboard group moves focus (simulator).
    for (uint32_t i = 0; i < lv_obj_get_child_count(c); i++) {
        lv_obj_t* k = lv_obj_get_child(c, int32_t(i));
        for (uint32_t j = 0; j < lv_obj_get_child_count(k); j++)
            lv_obj_remove_flag(lv_obj_get_child(k, int32_t(j)), LV_OBJ_FLAG_SCROLL_ON_FOCUS);
    }
    show(s);
}

// Touch: every cell turns green when a finger passes over it.
static constexpr int TC = 6, TR = 10;
static lv_point_t touch_start;
static bool touch_moved = false;
static void show_touch_test() {
    lv_obj_t* s = screen();
    lv_obj_t* grid = lv_obj_create(s);
    lv_obj_set_size(grid, 720, 1280);
    lv_obj_set_style_bg_opa(grid, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(grid, 0, 0);
    lv_obj_set_style_pad_all(grid, 0, 0);
    lv_obj_remove_flag(grid, LV_OBJ_FLAG_SCROLLABLE);
    for (int i = 0; i < TC * TR; i++) {
        lv_obj_t* cell = lv_obj_create(grid);
        lv_obj_set_size(cell, 720 / TC - 6, 1280 / TR - 6);
        lv_obj_set_pos(cell, (i % TC) * (720 / TC) + 3, (i / TC) * (1280 / TR) + 3);
        lv_obj_set_style_bg_color(cell, CARD, 0);
        lv_obj_set_style_border_width(cell, 0, 0);
        lv_obj_set_style_radius(cell, 10, 0);
        lv_obj_remove_flag(cell, LV_OBJ_FLAG_CLICKABLE);
    }
    lv_obj_t* hint = label(s, "Draw over every square.\nThen hold one finger still to finish.", &lv_font_montserrat_28, TEXT);
    lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(hint);
    lv_obj_remove_flag(hint, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(
        grid,
        [](lv_event_t* e) {
            lv_obj_t* g = static_cast<lv_obj_t*>(lv_event_get_current_target(e));
            lv_point_t p;
            lv_indev_get_point(lv_indev_active(), &p);
            int cx = p.x * TC / 720, cy = p.y * TR / 1280;
            if (cx < 0 || cy < 0 || cx >= TC || cy >= TR) return;
            lv_obj_t* cell = lv_obj_get_child(g, cy * TC + cx);
            if (cell) lv_obj_set_style_bg_color(cell, GOOD, 0);
            touch_moved |= std::abs(p.x - touch_start.x) > 40 || std::abs(p.y - touch_start.y) > 40;
            touch();
        },
        LV_EVENT_PRESSING, nullptr);
    lv_obj_add_event_cb(
        grid,
        [](lv_event_t*) {
            lv_indev_get_point(lv_indev_active(), &touch_start);
            touch_moved = false;
        },
        LV_EVENT_PRESSED, nullptr);
    lv_obj_add_event_cb(
        grid,
        [](lv_event_t* e) {
            // A slow swipe also lasts long enough to count as a long press; only a
            // finger held still finishes the test.
            if (touch_moved) return;
            lv_obj_t* g = static_cast<lv_obj_t*>(lv_event_get_current_target(e));
            int done = 0;
            for (int i = 0; i < TC * TR; i++)
                if (lv_color_eq(lv_obj_get_style_bg_color(lv_obj_get_child(g, i), 0), GOOD)) done++;
            show_selftest();
            toast(done == TC * TR ? "Touch: every square works"
                                  : "Touch: " + std::to_string(TC * TR - done) + " squares missed");
        },
        LV_EVENT_LONG_PRESSED, nullptr);
    show(s);
}

// Screen colours: tap through red, green, blue, white and black to spot dead pixels or tint.
static void show_colour_test(int step) {
    static const uint32_t cols[] = {0xFF0000, 0x00FF00, 0x0000FF, 0xFFFFFF, 0x000000};
    if (step >= 5) {
        show_selftest();
        return;
    }
    lv_obj_t* s = lv_obj_create(nullptr);
    lv_obj_set_style_bg_color(s, lv_color_hex(cols[step]), 0);
    lv_obj_remove_flag(s, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s, LV_OBJ_FLAG_CLICKABLE);
    if (step == 0) {
        lv_obj_t* l = label(s, "Tap for the next colour", &lv_font_montserrat_28, lv_color_white());
        lv_obj_align(l, LV_ALIGN_BOTTOM_MID, 0, -60);
    }
    on_click(s, [step] { show_colour_test(step + 1); });
    lv_screen_load_anim(s, LV_SCR_LOAD_ANIM_NONE, 0, 0, true);  // frees the previous screen
}

}  // namespace ui
}  // namespace t5
