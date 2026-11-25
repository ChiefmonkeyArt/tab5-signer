// Setup, lock screen, home screen, signer app, approvals and settings.
#include <algorithm>
#include <cstring>
#include <cmath>
#include <ctime>
#include <deque>
#include <memory>
#include <mutex>

#include "t5/kinds.h"
#include "t5/nip19.h"
#include "t5/platform.h"
#include "t5/version.h"
#include "system_ui.h"
#include "t5ui.h"

namespace t5 {

// ---------------------------------------------------------------- state

static UiServices* S = nullptr;
static std::mutex post_mu;
static std::deque<std::function<void()>> posted;
static bool signer_dirty = false;
static uint64_t last_touch_ms = 0;
namespace ui {
UiServices* services() { return S; }
void touch() { last_touch_ms = platform_millis(); }
}  // namespace ui

void ui_post(std::function<void()> fn) {
    std::lock_guard<std::mutex> l(post_mu);
    posted.push_back(std::move(fn));
}

namespace ui {

const lv_color_t BG = lv_color_hex(0x0B0B0F);
const lv_color_t CARD = lv_color_hex(0x1C1C22);
const lv_color_t CARD2 = lv_color_hex(0x2A2A33);
const lv_color_t TEXT = lv_color_hex(0xF5F5F7);
const lv_color_t MUTED = lv_color_hex(0x9A9AA5);
const lv_color_t ACCENT = lv_color_hex(0xE8432F);  // torii vermilion
const lv_color_t GOOD = lv_color_hex(0x30D158);
const lv_color_t BAD = lv_color_hex(0xFF453A);

// Owns std::function callbacks attached to LVGL objects; freed with the object.
struct Cb {
    std::function<void()> fn;
};
static void cb_click(lv_event_t* e) {
    auto* c = static_cast<Cb*>(lv_event_get_user_data(e));
    if (c && c->fn) {
        auto fn = c->fn;  // copy: fn may delete this object
        fn();
    }
}
static void cb_free(lv_event_t* e) { delete static_cast<Cb*>(lv_event_get_user_data(e)); }
void on_click(lv_obj_t* o, std::function<void()> fn) {
    auto* c = new Cb{std::move(fn)};
    lv_obj_add_event_cb(o, cb_click, LV_EVENT_CLICKED, c);
    lv_obj_add_event_cb(o, cb_free, LV_EVENT_DELETE, c);
}

lv_obj_t* screen() {
    lv_obj_t* s = lv_obj_create(nullptr);
    lv_obj_set_style_bg_color(s, BG, 0);
    lv_obj_set_style_text_color(s, TEXT, 0);
    lv_obj_set_style_pad_all(s, 0, 0);
    lv_obj_remove_flag(s, LV_OBJ_FLAG_SCROLLABLE);
    return s;
}

void show(lv_obj_t* scr) { lv_screen_load_anim(scr, LV_SCR_LOAD_ANIM_FADE_IN, 120, 0, true); }

std::string tidy_text(const std::string& t) {
    std::string out;
    out.reserve(t.size());
    for (size_t i = 0; i < t.size();) {
        uint8_t b = uint8_t(t[i]);
        size_t n = b < 0x80 ? 1 : (b >> 5) == 6 ? 2 : (b >> 4) == 14 ? 3 : (b >> 3) == 30 ? 4 : 1;
        if (i + n > t.size()) n = 1;
        uint32_t cp = n == 1 ? b : b & (0xFF >> (n + 1));
        for (size_t k = 1; k < n; k++) cp = (cp << 6) | (uint8_t(t[i + k]) & 0x3F);
        bool drop = cp == 0x200D || cp == 0xFE0E || cp == 0xFE0F || cp == 0x20E3 ||
                    (cp >= 0x1F3FB && cp <= 0x1F3FF) || (cp >= 0xE0020 && cp <= 0xE007F);
        if (!drop) out.append(t, i, n);
        i += n;
    }
    return out;
}

lv_obj_t* label(lv_obj_t* p, const std::string& t, const lv_font_t* f, lv_color_t c) {
    lv_obj_t* l = lv_label_create(p);
    lv_label_set_text(l, tidy_text(t).c_str());
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, c, 0);
    return l;
}

lv_obj_t* header(lv_obj_t* scr, const char* title, std::function<void()> on_back) {
    lv_obj_t* h = lv_obj_create(scr);
    lv_obj_set_size(h, LV_PCT(100), 110);
    lv_obj_align(h, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_bg_opa(h, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(h, 0, 0);
    lv_obj_remove_flag(h, LV_OBJ_FLAG_SCROLLABLE);
    if (on_back) {
        lv_obj_t* b = lv_button_create(h);
        lv_obj_set_size(b, 96, 72);
        lv_obj_align(b, LV_ALIGN_LEFT_MID, 0, 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
        lv_obj_set_style_shadow_width(b, 0, 0);
        lv_obj_t* l = label(b, LV_SYMBOL_LEFT, &lv_font_montserrat_32, ACCENT);
        lv_obj_center(l);
        on_click(b, on_back);
    }
    lv_obj_t* t = label(h, title, &lv_font_montserrat_32, TEXT);
    lv_obj_center(t);
    return h;
}

lv_obj_t* content(lv_obj_t* scr) {
    lv_obj_t* c = lv_obj_create(scr);
    lv_obj_set_size(c, LV_PCT(100), 1280 - 110);
    lv_obj_align(c, LV_ALIGN_TOP_MID, 0, 110);
    lv_obj_set_style_bg_opa(c, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(c, 0, 0);
    lv_obj_set_style_pad_hor(c, 32, 0);
    lv_obj_set_style_pad_bottom(c, 48, 0);
    lv_obj_set_style_pad_row(c, 24, 0);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(c, LV_DIR_VER);
    return c;
}

lv_obj_t* card(lv_obj_t* p) {
    lv_obj_t* c = lv_obj_create(p);
    lv_obj_set_width(c, LV_PCT(100));
    lv_obj_set_height(c, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(c, CARD, 0);
    lv_obj_set_style_border_width(c, 0, 0);
    lv_obj_set_style_radius(c, 28, 0);
    lv_obj_set_style_pad_all(c, 28, 0);
    lv_obj_set_style_pad_row(c, 16, 0);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
    return c;
}

lv_obj_t* button(lv_obj_t* p, const char* text, lv_color_t bg, std::function<void()> fn) {
    lv_obj_t* b = lv_button_create(p);
    lv_obj_set_size(b, LV_PCT(100), 100);
    lv_obj_set_style_bg_color(b, bg, 0);
    lv_obj_set_style_radius(b, 24, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_t* l = label(b, text, &lv_font_montserrat_28, TEXT);
    lv_obj_center(l);
    on_click(b, std::move(fn));
    return b;
}

lv_obj_t* qr(lv_obj_t* p, const std::string& data, int size) {
    lv_obj_t* q = lv_qrcode_create(p);
    lv_qrcode_set_size(q, size);
    lv_qrcode_set_dark_color(q, lv_color_black());
    lv_qrcode_set_light_color(q, lv_color_white());
    lv_qrcode_update(q, data.data(), uint32_t(data.size()));
    lv_obj_set_style_border_color(q, lv_color_white(), 0);
    lv_obj_set_style_border_width(q, 16, 0);
    return q;
}

void toast(const std::string& text) {
    lv_obj_t* t = lv_obj_create(lv_layer_top());
    lv_obj_set_size(t, 640, LV_SIZE_CONTENT);
    lv_obj_align(t, LV_ALIGN_BOTTOM_MID, 0, -170);
    lv_obj_set_style_bg_color(t, CARD2, 0);
    lv_obj_set_style_radius(t, 24, 0);
    lv_obj_set_style_border_width(t, 0, 0);
    lv_obj_set_style_pad_all(t, 24, 0);
    lv_obj_t* l = label(t, text, &lv_font_montserrat_24, TEXT);
    lv_obj_set_width(l, LV_PCT(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_delete_delayed(t, 2500);
}

struct KeyCb {
    std::function<void(const char*)> fn;
};
// A tiny click from the speaker on each key: the Tab5 has no vibration motor.
static void key_click() {
    if (!S || !S->play) return;
    static std::vector<int16_t> click;
    if (click.empty()) {
        // A dull "thock": a 40 ms tone falling 800 -> 420 Hz with a few
        // harmonics, plus a 2 ms puff of band-limited noise for the hit.
        // The Tab5's small speaker plays almost nothing below ~700 Hz, so a
        // deeper clunk (tried first) was silent on the device.
        const int rate = 16000, n = rate * 40 / 1000;
        click.resize(n);
        float phase = 0, lp1 = 0, lp2 = 0;
        uint32_t seed = 12345;
        for (int i = 0; i < n; i++) {
            float t = float(i) / rate;
            float f = 420.0f + 380.0f * std::exp(-t / 0.008f);
            phase += 6.2831853f * f / rate;
            float body = (std::sin(phase) + 0.5f * std::sin(2 * phase) + 0.25f * std::sin(3 * phase)) / 1.75f;
            float env = std::min(1.0f, t / 0.001f) * std::exp(-t / 0.009f);
            seed = seed * 1664525u + 1013904223u;
            float w = float(int32_t(seed)) / 2147483648.0f;
            lp1 += 0.62f * (w - lp1);    // ~2.5 kHz low-pass
            lp2 += 0.27f * (lp1 - lp2);  // minus ~800 Hz low-pass = band-pass
            float hit = (lp1 - lp2) * std::exp(-t / 0.002f);
            float v = 11000.0f * env * body + 9000.0f * hit;
            click[i] = int16_t(std::max(-30000.0f, std::min(30000.0f, v)));
        }
    }
    S->play(click, 16000);
}

// Confirm key: green, brighter while pressed, so it stands out from the digits.
static void key_draw(lv_event_t* e) {
    lv_draw_task_t* t = lv_event_get_draw_task(e);
    auto* base = static_cast<lv_draw_dsc_base_t*>(lv_draw_task_get_draw_dsc(t));
    if (!base || base->part != LV_PART_ITEMS || lv_draw_task_get_type(t) != LV_DRAW_TASK_TYPE_FILL) return;
    lv_obj_t* m = static_cast<lv_obj_t*>(lv_event_get_target(e));
    const char* txt = lv_buttonmatrix_get_button_text(m, base->id1);
    if (!txt || std::strcmp(txt, LV_SYMBOL_OK) != 0) return;
    bool pressed = lv_obj_has_state(m, LV_STATE_PRESSED) && lv_buttonmatrix_get_selected_button(m) == base->id1;
    lv_draw_fill_dsc_t* f = lv_draw_task_get_fill_dsc(t);
    if (f) f->color = pressed ? GOOD : lv_color_hex(0x1E7A37);
}

static void key_evt(lv_event_t* e) {
    lv_obj_t* m = static_cast<lv_obj_t*>(lv_event_get_target(e));
    key_click();
    auto* k = static_cast<KeyCb*>(lv_event_get_user_data(e));
    uint32_t id = lv_buttonmatrix_get_selected_button(m);
    const char* t = lv_buttonmatrix_get_button_text(m, id);
    if (t && k->fn) k->fn(t);
}
static void key_free(lv_event_t* e) { delete static_cast<KeyCb*>(lv_event_get_user_data(e)); }

lv_obj_t* keypad(lv_obj_t* p, const char* map[], std::function<void(const char*)> on_key) {
    lv_obj_t* m = lv_buttonmatrix_create(p);
    lv_buttonmatrix_set_map(m, map);
    lv_obj_set_size(m, 640, 600);
    lv_obj_set_style_bg_opa(m, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(m, 0, 0);
    lv_obj_set_style_pad_all(m, 0, 0);
    lv_obj_set_style_pad_gap(m, 24, 0);
    lv_obj_set_style_bg_color(m, CARD2, LV_PART_ITEMS);
    lv_obj_set_style_text_color(m, TEXT, LV_PART_ITEMS);
    lv_obj_set_style_text_font(m, &lv_font_montserrat_40, LV_PART_ITEMS);
    lv_obj_set_style_radius(m, LV_RADIUS_CIRCLE, LV_PART_ITEMS);
    lv_obj_set_style_shadow_width(m, 0, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(m, ACCENT, LV_PART_ITEMS | LV_STATE_PRESSED);
    auto* k = new KeyCb{std::move(on_key)};
    lv_obj_add_event_cb(m, key_evt, LV_EVENT_VALUE_CHANGED, k);
    lv_obj_add_flag(m, LV_OBJ_FLAG_SEND_DRAW_TASK_EVENTS);
    lv_obj_add_event_cb(m, key_draw, LV_EVENT_DRAW_TASK_ADDED, nullptr);
    lv_obj_add_event_cb(m, key_free, LV_EVENT_DELETE, k);
    return m;
}

}  // namespace ui

using namespace ui;

// ---------------------------------------------------------------- forward decls

static void show_welcome();
static void show_pin(int mode, std::string first = "", std::string import_nsec = "");
static void show_home();
static void show_signer();
static void show_settings();
static void refresh_approval();
void ui::go_home() { show_home(); }

enum PinMode { PIN_UNLOCK, PIN_CREATE, PIN_CONFIRM, PIN_CHANGE_OLD, PIN_CHANGE_NEW, PIN_CHANGE_CONFIRM };

// ---------------------------------------------------------------- welcome / import

static void show_import() {
    lv_obj_t* s = screen();
    header(s, "Import key", [] { show_welcome(); });
    lv_obj_t* c = content(s);
    lv_obj_t* il = label(c, "Paste or type your nsec. It is encrypted with your PIN and never leaves this device.",
                         &lv_font_montserrat_24, MUTED);
    lv_obj_set_width(il, LV_PCT(100));
    lv_label_set_long_mode(il, LV_LABEL_LONG_WRAP);
    lv_obj_t* ta = lv_textarea_create(c);
    lv_obj_set_width(ta, LV_PCT(100));
    lv_textarea_set_one_line(ta, false);
    lv_textarea_set_placeholder_text(ta, "nsec1...");
    lv_textarea_set_password_mode(ta, true);
    lv_obj_set_height(ta, 140);
    lv_obj_set_style_bg_color(ta, CARD, 0);
    lv_obj_set_style_text_color(ta, TEXT, 0);
    lv_obj_set_style_border_width(ta, 0, 0);
    lv_obj_set_style_radius(ta, 20, 0);
    button(c, "Next", ACCENT, [ta] {
        std::string v = lv_textarea_get_text(ta);
        v.erase(std::remove_if(v.begin(), v.end(), [](char ch) { return ch == ' ' || ch == '\n'; }), v.end());
        Key32 k;
        if (!nsec_decode(v, k)) {
            toast("That nsec is not valid");
            return;
        }
        secure_zero(k.data(), 32);
        lv_textarea_set_text(ta, "");
        show_pin(PIN_CREATE, "", v);
        secure_zero(&v[0], v.size());
    });
    lv_obj_t* kb = lv_keyboard_create(s);
    lv_keyboard_set_textarea(kb, ta);
    lv_obj_set_size(kb, LV_PCT(100), 480);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    show(s);
}

static void show_welcome() {
    lv_obj_t* s = screen();
    lv_obj_t* c = content(s);
    lv_obj_set_y(c, 0);
    lv_obj_set_height(c, 1280);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t* logo = label(c, LV_SYMBOL_EYE_CLOSE, &lv_font_montserrat_48, ACCENT);
    (void)logo;
    label(c, "Torii Companion", &lv_font_montserrat_48, TEXT);
    lv_obj_t* sub = label(c, "Your Nostr key stays on this device.\nApps ask, you tap to approve.",
                          &lv_font_montserrat_24, MUTED);
    lv_obj_set_style_text_align(sub, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_t* gap = lv_obj_create(c);
    lv_obj_set_size(gap, 1, 120);
    lv_obj_set_style_bg_opa(gap, 0, 0);
    lv_obj_set_style_border_width(gap, 0, 0);
    button(c, "Create a new key", ACCENT, [] { show_pin(PIN_CREATE); });
    button(c, "Import my nsec", CARD2, [] { show_import(); });
    show(s);
}

// ---------------------------------------------------------------- PIN pad

static const char* PIN_MAP[] = {"1", "2", "3", "\n", "4", "5", "6", "\n", "7", "8", "9", "\n",
                                LV_SYMBOL_BACKSPACE, "0", LV_SYMBOL_OK, ""};

static void unlocked_ok() {
    if (S->on_unlocked) S->on_unlocked();
    if (S->apps) S->apps->on_unlock();
    show_home();
}

static void show_pin(int mode, std::string first, std::string import_nsec) {
    lv_obj_t* s = screen();
    const char* titles[] = {"Enter PIN", "Choose a PIN", "Repeat PIN", "Current PIN", "New PIN", "Repeat new PIN"};
    bool back = mode != PIN_UNLOCK;
    header(s, titles[mode], back ? std::function<void()>([mode] {
                                if (mode >= PIN_CHANGE_OLD) show_settings();
                                else show_welcome();
                            })
                                 : std::function<void()>());
    lv_obj_t* msg = label(s, "", &lv_font_montserrat_24, MUTED);
    lv_obj_set_width(msg, 640);
    lv_obj_set_style_text_align(msg, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(msg, LV_ALIGN_TOP_MID, 0, 150);
    if (mode == PIN_CREATE || mode == PIN_CHANGE_NEW)
        lv_label_set_text(msg, "6 to 12 digits. You need it every time you unlock.");
    if (mode == PIN_UNLOCK) {
        int f = S->vault->failed_attempts();
        if (f > 0)
            lv_label_set_text_fmt(msg, "%d tries left before the key is wiped", Vault::kMaxAttempts - f);
        else
            lv_label_set_text(msg, "Unlock to sign");
    }
    lv_obj_t* dots = lv_obj_create(s);
    lv_obj_set_size(dots, 640, 60);
    lv_obj_align(dots, LV_ALIGN_TOP_MID, 0, 300);
    lv_obj_set_style_bg_opa(dots, 0, 0);
    lv_obj_set_style_border_width(dots, 0, 0);
    lv_obj_set_style_pad_all(dots, 0, 0);
    lv_obj_set_style_pad_column(dots, 22, 0);
    lv_obj_set_flex_flow(dots, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(dots, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(dots, LV_OBJ_FLAG_SCROLLABLE);
    auto set_dots = [dots](size_t n) {
        lv_obj_clean(dots);
        for (size_t i = 0; i < n; i++) {
            lv_obj_t* d = lv_obj_create(dots);
            lv_obj_set_size(d, 28, 28);
            lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_color(d, TEXT, 0);
            lv_obj_set_style_border_width(d, 0, 0);
        }
    };

    auto* pin = new std::string();
    lv_obj_add_event_cb(
        dots, [](lv_event_t* e) {
            auto* p = static_cast<std::string*>(lv_event_get_user_data(e));
            if (!p->empty()) secure_zero(&(*p)[0], p->size());
            delete p;
        },
        LV_EVENT_DELETE, pin);

    auto zero_del = [](std::string* x) {
        if (!x->empty()) secure_zero(&(*x)[0], x->size());
        delete x;
    };
    std::shared_ptr<std::string> import(new std::string(import_nsec), zero_del);
    if (!import_nsec.empty()) secure_zero(&import_nsec[0], import_nsec.size());
    std::shared_ptr<std::string> first_pin(new std::string(first), zero_del);
    if (!first.empty()) secure_zero(&first[0], first.size());

    lv_obj_t* pad = keypad(s, PIN_MAP, [=](const char* k) {
        last_touch_ms = platform_millis();
        if (!std::strcmp(k, LV_SYMBOL_BACKSPACE)) {
            if (!pin->empty()) pin->pop_back();
        } else if (!std::strcmp(k, LV_SYMBOL_OK)) {
            if (pin->empty()) return;
            auto pp = std::shared_ptr<std::string>(new std::string(*pin), zero_del);
            pin->assign(pin->size(), '\0');
            pin->clear();
            set_dots(0);
            // The PIN check takes a few seconds (PBKDF2). Say so and let the
            // screen redraw before starting, instead of looking frozen.
            lv_label_set_text(msg, "Checking PIN...");
            lv_obj_set_style_text_color(msg, TEXT, 0);
            lv_timer_t* tm = lv_timer_create(
                [](lv_timer_t* tm) {
                    auto* fn = static_cast<std::function<void()>*>(lv_timer_get_user_data(tm));
                    lv_timer_delete(tm);
                    (*fn)();
                    delete fn;
                },
                60, new std::function<void()>([=] {
                    if (!lv_obj_is_valid(msg)) return;
            std::string err;
            std::string p = *pp;
            if (mode == PIN_UNLOCK) {
                VaultSecrets sec;
                int left;
                if (S->vault->unlock(p, sec, left, err)) {
                    S->signer->unlock(sec);
                    unlocked_ok();
                } else if (!S->vault->exists()) {
                    if (S->on_wiped) S->on_wiped();
                    show_welcome();
                    toast(err);
                } else {
                    lv_label_set_text_fmt(msg, "%s. %d tries left", err.c_str(), left);
                }
            } else if (mode == PIN_CREATE || mode == PIN_CHANGE_NEW) {
                if (!Vault::pin_acceptable(p, err)) {
                    lv_label_set_text(msg, err.c_str());
                } else {
                    if (mode == PIN_CREATE)
                        show_pin(PIN_CONFIRM, p, *import);
                    else
                        show_pin(PIN_CHANGE_CONFIRM, *first_pin + "\n" + p);
                }
            } else if (mode == PIN_CONFIRM) {
                if (p != *first_pin) {
                    toast("PINs did not match. Try again.");
                    show_pin(PIN_CREATE, "", *import);
                } else if (S->vault->create(p, *import, err)) {
                    VaultSecrets sec;
                    int left;
                    S->vault->unlock(p, sec, left, err);
                    S->signer->unlock(sec);
                    toast(import->empty() ? "New key created" : "Key imported");
                    unlocked_ok();
                } else {
                    toast(err);
                }
            } else if (mode == PIN_CHANGE_OLD) {
                VaultSecrets sec;
                int left;
                if (S->vault->unlock(p, sec, left, err))
                    show_pin(PIN_CHANGE_NEW, p);
                else
                    lv_label_set_text_fmt(msg, "%s. %d tries left", err.c_str(), left);
            } else if (mode == PIN_CHANGE_CONFIRM) {
                // first_pin holds "old\nnew"
                size_t nl = first_pin->find('\n');
                std::string oldp = first_pin->substr(0, nl), newp = first_pin->substr(nl + 1);
                if (p != newp) {
                    toast("PINs did not match");
                    show_pin(PIN_CHANGE_NEW, oldp);
                } else if (S->vault->change_pin(oldp, newp, err)) {
                    toast("PIN changed");
                    show_settings();
                } else {
                    toast(err);
                }
            }
            if (!p.empty()) secure_zero(&p[0], p.size());
                }));
            (void)tm;
            return;
        } else if (pin->size() < size_t(Vault::kMaxPinLen)) {
            *pin += k;
        }
        set_dots(pin->size());
    });
    lv_obj_align(pad, LV_ALIGN_BOTTOM_MID, 0, -80);
    show(s);
}

// ---------------------------------------------------------------- home

static lv_obj_t* status_relay = nullptr;
static lv_obj_t* status_time = nullptr;

static void update_status() {
    if (!status_relay || !lv_obj_is_valid(status_relay)) return;
    bool on = S->pool->any_connected();
    lv_label_set_text(status_relay, on ? LV_SYMBOL_WIFI " online" : LV_SYMBOL_WARNING " no relay");
    lv_obj_set_style_text_color(status_relay, on ? GOOD : MUTED, 0);
    time_t t = time(nullptr);
    struct tm tm;
    localtime_r(&t, &tm);
    char b[16];
    strftime(b, sizeof b, "%H:%M", &tm);
    if (status_time && lv_obj_is_valid(status_time)) lv_label_set_text(status_time, b);
}

static lv_obj_t* app_icon(lv_obj_t* grid, const std::string& name, const char* sym, lv_color_t col,
                          std::function<void()> fn, int badge) {
    lv_obj_t* cell = lv_obj_create(grid);
    lv_obj_set_size(cell, 190, 220);
    lv_obj_set_style_bg_opa(cell, 0, 0);
    lv_obj_set_style_border_width(cell, 0, 0);
    lv_obj_set_style_pad_all(cell, 0, 0);
    lv_obj_remove_flag(cell, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t* b = lv_button_create(cell);
    lv_obj_set_size(b, 150, 150);
    lv_obj_align(b, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_radius(b, 40, 0);
    lv_obj_set_style_bg_color(b, col, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_t* i = label(b, sym, &lv_font_montserrat_48, TEXT);
    lv_obj_center(i);
    ui::on_click(b, std::move(fn));
    lv_obj_t* l = label(cell, name, &lv_font_montserrat_24, TEXT);
    lv_obj_align(l, LV_ALIGN_BOTTOM_MID, 0, -8);
    if (badge > 0) {
        lv_obj_t* bd = lv_obj_create(cell);
        lv_obj_set_size(bd, 52, 52);
        lv_obj_set_style_radius(bd, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(bd, BAD, 0);
        lv_obj_set_style_border_width(bd, 0, 0);
        lv_obj_align(bd, LV_ALIGN_TOP_RIGHT, -4, -10);
        lv_obj_t* n = label(bd, std::to_string(std::min(badge, 99)), &lv_font_montserrat_24, TEXT);
        lv_obj_center(n);
    }
    return cell;
}

static void show_home() {
    lv_obj_t* s = screen();
    lv_obj_t* bar = lv_obj_create(s);
    lv_obj_set_size(bar, LV_PCT(100), 70);
    lv_obj_set_style_bg_opa(bar, 0, 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_pad_hor(bar, 36, 0);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    status_time = label(bar, "", &lv_font_montserrat_28, TEXT);
    lv_obj_align(status_time, LV_ALIGN_LEFT_MID, 0, 0);
    status_relay = label(bar, "", &lv_font_montserrat_24, MUTED);
    lv_obj_align(status_relay, LV_ALIGN_RIGHT_MID, 0, 0);
    // Forget the labels when the home screen goes, or a later object at the
    // same address would get the clock text.
    lv_obj_add_event_cb(bar, [](lv_event_t*) { status_relay = status_time = nullptr; }, LV_EVENT_DELETE, nullptr);
    update_status();

    std::string sn = short_npub(S->signer->user_pubkey());
    size_t el = sn.find("\xE2\x80\xA6");
    if (el != std::string::npos) sn.replace(el, 3, "...");
    lv_obj_t* who = label(s, sn, &lv_font_montserrat_24, MUTED);
    lv_obj_align(who, LV_ALIGN_TOP_MID, 0, 90);

    lv_obj_t* grid = lv_obj_create(s);
    lv_obj_set_size(grid, 660, 900);
    lv_obj_align(grid, LV_ALIGN_TOP_MID, 0, 150);
    lv_obj_set_style_bg_opa(grid, 0, 0);
    lv_obj_set_style_border_width(grid, 0, 0);
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_row(grid, 24, 0);
    lv_obj_set_flex_align(grid, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    int pend = int(S->signer->pending().size());
    app_icon(grid, "Signer", LV_SYMBOL_OK, ACCENT, [] { show_signer(); }, pend);
    if (S->apps)
        for (auto& a : S->apps->home_apps()) app_icon(grid, a.name, a.symbol, a.color, a.open, a.badge ? a.badge() : 0);
    app_icon(grid, "Settings", LV_SYMBOL_SETTINGS, CARD2, [] { show_settings(); }, 0);

    lv_obj_t* lock = lv_button_create(s);
    lv_obj_set_size(lock, 300, 90);
    lv_obj_align(lock, LV_ALIGN_BOTTOM_MID, 0, -50);
    lv_obj_set_style_radius(lock, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(lock, CARD, 0);
    lv_obj_set_style_shadow_width(lock, 0, 0);
    lv_obj_t* ll = label(lock, LV_SYMBOL_EYE_CLOSE "  Lock", &lv_font_montserrat_28, TEXT);
    lv_obj_center(ll);
    ui::on_click(lock, [] {
        if (S->apps) S->apps->on_lock();
        S->signer->lock();
        show_pin(PIN_UNLOCK);
    });
    show(s);
}

// ---------------------------------------------------------------- signer app

static void show_bunker() {
    lv_obj_t* s = screen();
    header(s, "Log in with code", [] { show_signer(); });
    lv_obj_t* c = content(s);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t* l = label(c, "In the app, choose \"Login with bunker\" or \"Nostr Connect\", then scan this code.",
                        &lv_font_montserrat_24, MUTED);
    lv_obj_set_width(l, LV_PCT(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    std::string uri = S->signer->bunker_uri();
    qr(c, uri, 560);
    lv_obj_t* u = label(c, uri, &lv_font_montserrat_20, MUTED);
    lv_obj_set_width(u, LV_PCT(100));
    lv_label_set_long_mode(u, LV_LABEL_LONG_WRAP);
    lv_label_set_text(u, uri.c_str());
    label(c, "This code works once.", &lv_font_montserrat_24, MUTED);
    button(c, "Make a new code", CARD2, [] {
        S->signer->rotate_bunker_secret();
        show_bunker();
    });
    show(s);
}

static void handle_scanned(const std::string& code) {
    if (S->scan_stop) S->scan_stop();
    std::string err;
    if (code.rfind("nostrconnect://", 0) == 0) {
        if (S->signer->connect_nostrconnect(code, err)) {
            toast("Connected. Check the app.");
            show_signer();
        } else {
            toast(err);
            show_signer();
        }
    } else if (code.rfind("bunker://", 0) == 0) {
        toast("That is a signer code. Scan the app's \"nostrconnect\" code instead.");
        show_signer();
    } else {
        toast("Not a Nostr login code");
        show_signer();
    }
}

static void show_scan() {
    lv_obj_t* s = screen();
    header(s, "Scan app's code", [] {
        if (S->scan_stop) S->scan_stop();
        show_signer();
    });
    lv_obj_t* c = content(s);
    lv_obj_t* l = label(c, "On the website, choose \"Nostr Connect\" or \"Login with a signer\" and point the camera at its QR code.",
                        &lv_font_montserrat_24, MUTED);
    lv_obj_set_width(l, LV_PCT(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_t* view = lv_obj_create(c);
    lv_obj_set_size(view, LV_PCT(100), 700);
    lv_obj_set_style_bg_color(view, lv_color_black(), 0);
    lv_obj_set_style_border_width(view, 0, 0);
    lv_obj_set_style_radius(view, 28, 0);
    lv_obj_set_style_pad_all(view, 0, 0);
    lv_obj_remove_flag(view, LV_OBJ_FLAG_SCROLLABLE);
    if (S->scan_start) S->scan_start(view, handle_scanned);
    show(s);
}

void ui::open_login_scan() { show_scan(); }
void ui::open_settings() { show_settings(); }

static void show_client(const std::string& pk) {
    ClientApp app;
    bool found = false;
    for (auto& a : S->signer->clients())
        if (a.pubkey == pk) {
            app = a;
            found = true;
        }
    if (!found) {
        show_signer();
        return;
    }
    lv_obj_t* s = screen();
    header(s, app.name.c_str(), [] { show_signer(); });
    lv_obj_t* c = content(s);
    lv_obj_t* info = card(c);
    if (!app.url.empty()) label(info, app.url, &lv_font_montserrat_24, MUTED);
    label(info, std::to_string(app.signed_count) + " events signed", &lv_font_montserrat_24, TEXT);
    lv_obj_t* k = card(c);
    label(k, "Signed without asking", &lv_font_montserrat_28, TEXT);
    if (app.always_kinds.empty() && app.always_methods.empty())
        label(k, "Nothing. Every request asks first.", &lv_font_montserrat_24, MUTED);
    for (int kind : app.always_kinds) {
        lv_obj_t* row = lv_obj_create(k);
        lv_obj_set_size(row, LV_PCT(100), 80);
        lv_obj_set_style_bg_opa(row, 0, 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_pad_all(row, 0, 0);
        label(row, kind_label(kind), &lv_font_montserrat_24, TEXT);
        lv_obj_t* sw = lv_switch_create(row);
        lv_obj_align(sw, LV_ALIGN_RIGHT_MID, 0, 0);
        lv_obj_add_state(sw, LV_STATE_CHECKED);
        lv_obj_set_style_bg_color(sw, GOOD, LV_PART_INDICATOR | LV_STATE_CHECKED);
        std::string pkc = pk;
        ui::on_click(sw, [sw, pkc, kind] { S->signer->set_always(pkc, kind, lv_obj_has_state(sw, LV_STATE_CHECKED)); });
    }
    for (auto& m : app.always_methods) label(k, m, &lv_font_montserrat_24, TEXT);
    button(c, "Disconnect this app", BAD, [pk] {
        S->signer->forget_client(pk);
        toast("App disconnected");
        show_signer();
    });
    show(s);
}

static void show_signer() {
    lv_obj_t* s = screen();
    header(s, "Signer", [] { show_home(); });
    lv_obj_t* c = content(s);
    lv_obj_t* k = card(c);
    label(k, "Connect an app", &lv_font_montserrat_28, TEXT);
    button(k, LV_SYMBOL_IMAGE "  Scan the app's code", ACCENT, [] { show_scan(); });
    button(k, LV_SYMBOL_EYE_OPEN "  Show my code", CARD2, [] { show_bunker(); });

    auto pend = S->signer->pending();
    if (!pend.empty()) {
        lv_obj_t* p = card(c);
        label(p, std::to_string(pend.size()) + " waiting for you", &lv_font_montserrat_28, ACCENT);
        button(p, "Review", ACCENT, [] { refresh_approval(); });
    }

    lv_obj_t* list = card(c);
    label(list, "Connected apps", &lv_font_montserrat_28, TEXT);
    auto clients = S->signer->clients();
    if (clients.empty()) label(list, "None yet.", &lv_font_montserrat_24, MUTED);
    for (auto& a : clients) {
        lv_obj_t* row = lv_button_create(list);
        lv_obj_set_size(row, LV_PCT(100), 96);
        lv_obj_set_style_bg_color(row, CARD2, 0);
        lv_obj_set_style_radius(row, 20, 0);
        lv_obj_set_style_shadow_width(row, 0, 0);
        lv_obj_t* n = label(row, a.name, &lv_font_montserrat_28, TEXT);
        lv_obj_align(n, LV_ALIGN_LEFT_MID, 8, 0);
        lv_obj_t* r = label(row, LV_SYMBOL_RIGHT, &lv_font_montserrat_24, MUTED);
        lv_obj_align(r, LV_ALIGN_RIGHT_MID, -8, 0);
        std::string pk = a.pubkey;
        ui::on_click(row, [pk] { show_client(pk); });
    }
    show(s);
}

// ---------------------------------------------------------------- approval sheet

static lv_obj_t* sheet = nullptr;
static uint32_t sheet_id = 0;

static void close_sheet() {
    if (sheet && lv_obj_is_valid(sheet)) lv_obj_delete(sheet);
    sheet = nullptr;
    sheet_id = 0;
}

static void refresh_approval() {
    auto pend = S->signer->pending();
    if (pend.empty()) {
        close_sheet();
        return;
    }
    const PendingRequest& r = pend.front();
    if (sheet && sheet_id == r.local_id) return;
    close_sheet();
    sheet_id = r.local_id;
    sheet = lv_obj_create(lv_layer_top());
    lv_obj_set_size(sheet, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(sheet, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(sheet, LV_OPA_70, 0);
    lv_obj_set_style_border_width(sheet, 0, 0);
    lv_obj_set_style_radius(sheet, 0, 0);
    lv_obj_remove_flag(sheet, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* p = lv_obj_create(sheet);
    lv_obj_set_size(p, LV_PCT(100), 900);
    lv_obj_align(p, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(p, CARD, 0);
    lv_obj_set_style_border_width(p, 0, 0);
    lv_obj_set_style_radius(p, 40, 0);
    lv_obj_set_style_pad_all(p, 36, 0);
    lv_obj_set_style_pad_row(p, 20, 0);
    lv_obj_set_flex_flow(p, LV_FLEX_FLOW_COLUMN);

    label(p, r.client_name, &lv_font_montserrat_40, TEXT);
    label(p, "wants to", &lv_font_montserrat_24, MUTED);
    lv_obj_t* what = label(p, r.summary(), &lv_font_montserrat_32, ACCENT);
    lv_obj_set_width(what, LV_PCT(100));
    lv_label_set_long_mode(what, LV_LABEL_LONG_WRAP);

    std::string preview;
    if (r.method == "sign_event") {
        preview = r.unsigned_event.content;
        if (preview.empty() && !r.unsigned_event.tags.empty()) preview = "(" + std::to_string(r.unsigned_event.tags.size()) + " tags, no text)";
    } else if (r.method.find("encrypt") != std::string::npos) {
        preview = r.text;
    } else {
        preview = "Lets the app read one message sent to you.";
    }
    if (preview.size() > 600) preview = preview.substr(0, 600) + "...";
    lv_obj_t* box = lv_obj_create(p);
    lv_obj_set_size(box, LV_PCT(100), 330);
    lv_obj_set_style_bg_color(box, CARD2, 0);
    lv_obj_set_style_border_width(box, 0, 0);
    lv_obj_set_style_radius(box, 20, 0);
    lv_obj_t* pv = label(box, preview, &lv_font_montserrat_24, TEXT);
    lv_obj_set_width(pv, LV_PCT(100));
    lv_label_set_long_mode(pv, LV_LABEL_LONG_WRAP);
    if (!r.can_always) label(p, LV_SYMBOL_WARNING " Sensitive: always asks.", &lv_font_montserrat_24, MUTED);

    lv_obj_t* row = lv_obj_create(p);
    lv_obj_set_size(row, LV_PCT(100), 110);
    lv_obj_set_style_bg_opa(row, 0, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_style_pad_column(row, 24, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    uint32_t id = r.local_id;
    lv_obj_t* deny = button(row, "Deny", CARD2, [id] {
        close_sheet();
        S->signer->decide(id, Decision::Deny);
    });
    lv_obj_set_flex_grow(deny, 1);
    lv_obj_t* allow = button(row, "Allow", GOOD, [id] {
        close_sheet();
        S->signer->decide(id, Decision::Allow);
    });
    lv_obj_set_flex_grow(allow, 1);
    if (r.can_always) {
        std::string what_always = r.method == "sign_event" ? "Always allow " + kind_label(r.unsigned_event.kind) : "Always allow this";
        button(p, what_always.c_str(), CARD2, [id] {
            close_sheet();
            S->signer->decide(id, Decision::AllowAlways);
        });
    }
}

// ---------------------------------------------------------------- Wi-Fi

static void show_wifi();

static void show_wifi_password(const std::string& ssid) {
    lv_obj_t* s = screen();
    header(s, "Wi-Fi password", [] { show_wifi(); });
    lv_obj_t* c = content(s);
    label(c, ssid, &lv_font_montserrat_32, TEXT);
    lv_obj_t* ta = lv_textarea_create(c);
    lv_obj_set_width(ta, LV_PCT(100));
    lv_textarea_set_one_line(ta, true);
    lv_textarea_set_password_mode(ta, true);
    lv_textarea_set_placeholder_text(ta, "Password");
    lv_obj_set_style_bg_color(ta, CARD, 0);
    lv_obj_set_style_text_color(ta, TEXT, 0);
    lv_obj_set_style_border_width(ta, 0, 0);
    lv_obj_set_style_radius(ta, 20, 0);
    button(c, "Join", ACCENT, [ta, ssid] {
        std::string pw = lv_textarea_get_text(ta);
        S->wifi_connect(ssid, pw);
        if (!pw.empty()) secure_zero(&pw[0], pw.size());
        lv_textarea_set_text(ta, "");
        toast("Joining " + ssid);
        show_wifi();
    });
    lv_obj_t* kb = lv_keyboard_create(s);
    lv_keyboard_set_textarea(kb, ta);
    lv_obj_set_size(kb, LV_PCT(100), 480);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    show(s);
}

static void show_wifi() {
    lv_obj_t* s = screen();
    header(s, "Wi-Fi", [] { show_settings(); });
    lv_obj_t* c = content(s);
    lv_obj_t* st = card(c);
    label(st, S->wifi_status ? S->wifi_status() : "Using the laptop's network", &lv_font_montserrat_28, TEXT);
    if (!S->wifi_scan) {
        show(s);
        return;
    }
    lv_obj_t* list = card(c);
    label(list, "Networks", &lv_font_montserrat_28, TEXT);
    lv_obj_t* hint = label(list, "Searching...", &lv_font_montserrat_24, MUTED);
    show(s);
    lv_refr_now(nullptr);
    auto nets = S->wifi_scan();
    lv_label_set_text(hint, nets.empty() ? "No networks found." : "");
    if (!nets.empty()) lv_obj_add_flag(hint, LV_OBJ_FLAG_HIDDEN);
    for (auto& n : nets) {
        lv_obj_t* row = lv_button_create(list);
        lv_obj_set_size(row, LV_PCT(100), 90);
        lv_obj_set_style_bg_color(row, CARD2, 0);
        lv_obj_set_style_radius(row, 20, 0);
        lv_obj_set_style_shadow_width(row, 0, 0);
        lv_obj_t* l = label(row, n.ssid, &lv_font_montserrat_28, TEXT);
        lv_obj_align(l, LV_ALIGN_LEFT_MID, 8, 0);
        lv_obj_t* r = label(row, n.secure ? LV_SYMBOL_EYE_CLOSE " " LV_SYMBOL_WIFI : LV_SYMBOL_WIFI,
                            &lv_font_montserrat_24, n.rssi > -65 ? GOOD : MUTED);
        lv_obj_align(r, LV_ALIGN_RIGHT_MID, -8, 0);
        std::string ssid = n.ssid;
        bool secure = n.secure;
        ui::on_click(row, [ssid, secure] {
            if (secure) show_wifi_password(ssid);
            else {
                S->wifi_connect(ssid, "");
                toast("Joining " + ssid);
            }
        });
    }
    button(c, "Search again", CARD2, [] { show_wifi(); });
}

// ---------------------------------------------------------------- settings

static void show_about() {
    lv_obj_t* s = screen();
    header(s, "My public key", [] { show_settings(); });
    lv_obj_t* c = content(s);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    std::string npub = npub_encode(S->signer->user_pubkey());
    qr(c, "nostr:" + npub, 520);
    lv_obj_t* l = label(c, npub, &lv_font_montserrat_24, TEXT);
    lv_obj_set_width(l, LV_PCT(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    label(c, "Safe to share. Your nsec is never shown.", &lv_font_montserrat_24, MUTED);
    show(s);
}

static void show_settings() {
    lv_obj_t* s = screen();
    header(s, "Settings", [] { show_home(); });
    lv_obj_t* c = content(s);
    lv_obj_t* r = card(c);
    label(r, "Relays", &lv_font_montserrat_28, TEXT);
    for (auto& st : S->pool->status()) {
        std::string t = std::string(st.connected ? LV_SYMBOL_OK " " : LV_SYMBOL_CLOSE " ") + st.url;
        lv_obj_t* l = label(r, t, &lv_font_montserrat_24, st.connected ? GOOD : MUTED);
        lv_obj_set_width(l, LV_PCT(100));
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    }
    button(c, LV_SYMBOL_WIFI "  Wi-Fi", CARD2, [] { show_wifi(); });
    button(c, "My public key", CARD2, [] { show_about(); });
    button(c, "Change PIN", CARD2, [] { show_pin(PIN_CHANGE_OLD); });
    if (S->apps)
        for (auto& it : S->apps->settings_items()) {
            auto fn = it.second;
            button(c, it.first.c_str(), CARD2, [fn] { fn(); });
        }
    button(c, LV_SYMBOL_DOWNLOAD "  Updates", CARD2, [] { ui::show_updates(); });
    button(c, LV_SYMBOL_LIST "  About & self-test", CARD2, [] { ui::show_selftest(); });
    lv_obj_t* w = card(c);
    label(w, "Wipe this device", &lv_font_montserrat_28, BAD);
    lv_obj_t* wl = label(w, "Deletes your key from the Tab5. You need your nsec backup to use this identity again.",
                         &lv_font_montserrat_24, MUTED);
    lv_obj_set_width(wl, LV_PCT(100));
    lv_label_set_long_mode(wl, LV_LABEL_LONG_WRAP);
    lv_obj_t* wb = button(w, "Hold to wipe", BAD, nullptr);
    lv_obj_add_event_cb(
        wb, [](lv_event_t*) {
            if (S->apps) S->apps->on_lock();
            S->signer->lock();
            S->vault->wipe();
            if (S->on_wiped) S->on_wiped();
            show_welcome();
            toast("Key wiped");
        },
        LV_EVENT_LONG_PRESSED, nullptr);
    lv_obj_t* v = label(c, std::string("Torii Companion ") + T5_VERSION + " on " + S->device_label,
                        &lv_font_montserrat_20, MUTED);
    (void)v;
    show(s);
}

// ---------------------------------------------------------------- loop

static void touch_watch(lv_event_t*) { last_touch_ms = platform_millis(); }

void ui_start(UiServices* s) {
    S = s;
    S->signer->on_change = [] {
        ui_post([] { signer_dirty = true; });
    };
    lv_obj_add_event_cb(lv_layer_top(), touch_watch, LV_EVENT_PRESSED, nullptr);
    last_touch_ms = platform_millis();
    if (S->vault->exists())
        show_pin(PIN_UNLOCK);
    else
        show_welcome();
}

void ui_tick() {
    std::deque<std::function<void()>> q;
    {
        std::lock_guard<std::mutex> l(post_mu);
        q.swap(posted);
    }
    for (auto& f : q) f();
    if (signer_dirty) {
        signer_dirty = false;
        if (S->signer->unlocked()) {
            refresh_approval();
            if (!S->signer->pending().empty()) last_touch_ms = platform_millis();
        }
    }
    static uint64_t last = 0;
    uint64_t now = platform_millis();
    if (now - last > 1000) {
        last = now;
        S->signer->tick();
        update_status();
        lv_indev_t* in = lv_indev_get_next(nullptr);
        if (in && lv_indev_get_state(in) == LV_INDEV_STATE_PRESSED) last_touch_ms = now;
        if (S->signer->unlocked() && S->auto_lock_ms && now - last_touch_ms > S->auto_lock_ms) {
            close_sheet();
            if (S->apps) S->apps->on_lock();
            S->signer->lock();
            show_pin(PIN_UNLOCK);
        }
    }
}

}  // namespace t5
