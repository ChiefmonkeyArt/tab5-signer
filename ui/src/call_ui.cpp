// Voice call screens: incoming, in a call, ended, and Settings -> Calls.
// The screens follow Calls' state, so a call can start from a chat or
// arrive at any time while the Tab5 is unlocked.
#include "call_ui.h"

#include <cmath>
#include <cstdio>

#include "dm_ui.h"
#include "t5/platform.h"
#include "t5ui.h"

namespace t5 {

using namespace ui;

static CallHooks H;
static CallState shown = CallState::Idle;  // what the call screen last drew
static std::string shown_peer;
static lv_obj_t* status_label = nullptr;   // on the current call screen
static uint64_t last_ring = 0;

static const lv_color_t CALLC = lv_color_hex(0x30D158);

static void draw();

static lv_obj_t* wrap_label(lv_obj_t* p, const std::string& t, const lv_font_t* f, lv_color_t c) {
    lv_obj_t* l = label(p, t, f, c);
    lv_obj_set_width(l, LV_PCT(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    return l;
}

static std::string name(const std::string& peer) { return H.name_of ? H.name_of(peer) : peer.substr(0, 12); }

static std::string status_text(const CallInfo& i) {
    switch (i.state) {
        case CallState::Calling: return "Calling…";
        case CallState::Ringing: return "Incoming voice call";
        case CallState::Connecting: return "Connecting…";
        case CallState::Active: {
            uint64_t s = (platform_millis() - i.active_ms) / 1000;
            char b[16];
            std::snprintf(b, sizeof b, "%02u:%02u", unsigned(s / 60), unsigned(s % 60));
            return b;
        }
        case CallState::Ended: return i.end_text.empty() ? "Call ended" : i.end_text;
        default: return "";
    }
}

// A UK-style double ring, made here so nothing is downloaded.
static void ring() {
    UiServices* S = services();
    if (!S || !S->play) return;
    const int rate = 16000;
    std::vector<int16_t> pcm(rate * 1, 0);
    for (int i = 0; i < rate; i++) {
        bool on = (i < rate * 4 / 10) || (i >= rate * 6 / 10);  // 0.4 on, 0.2 off, 0.4 on
        if (!on) continue;
        double t = double(i) / rate;
        pcm[i] = int16_t(4000 * (std::sin(2 * M_PI * 400 * t) + std::sin(2 * M_PI * 450 * t)));
    }
    S->play(pcm, rate);
}

static void stop_ring() {
    UiServices* S = services();
    if (S && S->play_stop) S->play_stop();
}

// One round button with a caption under it.
static void round_button(lv_obj_t* row, const char* sym, const char* caption, lv_color_t bg,
                         std::function<void()> fn) {
    lv_obj_t* col = lv_obj_create(row);
    lv_obj_set_size(col, 200, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(col, 0, 0);
    lv_obj_set_style_border_width(col, 0, 0);
    lv_obj_set_style_pad_all(col, 0, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(col, 14, 0);
    lv_obj_remove_flag(col, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t* b = lv_button_create(col);
    lv_obj_set_size(b, 150, 150);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(b, bg, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_center(label(b, sym, &lv_font_montserrat_48, lv_color_white()));
    on_click(b, fn);
    label(col, caption, &t5_font_24, TEXT);
}

static void draw() {
    if (!H.calls) return;
    CallInfo i = H.calls->info();
    shown = i.state;
    shown_peer = i.peer;
    lv_obj_t* s = screen();
    lv_obj_t* c = lv_obj_create(s);
    lv_obj_set_size(c, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_opa(c, 0, 0);
    lv_obj_set_style_border_width(c, 0, 0);
    lv_obj_set_style_pad_hor(c, 40, 0);
    lv_obj_set_style_pad_top(c, 170, 0);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(c, 26, 0);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);

    // Initial in a circle.
    std::string n = name(i.peer);
    lv_obj_t* av = lv_obj_create(c);
    lv_obj_set_size(av, 220, 220);
    lv_obj_set_style_radius(av, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(av, CARD2, 0);
    lv_obj_set_style_border_width(av, 0, 0);
    lv_obj_remove_flag(av, LV_OBJ_FLAG_SCROLLABLE);
    std::string first = n.empty() ? "?" : n.substr(0, 1);
    if (!n.empty() && (uint8_t(n[0]) & 0x80)) {  // keep a whole UTF-8 character
        size_t len = 1;
        while (len < n.size() && (uint8_t(n[len]) & 0xC0) == 0x80) len++;
        first = n.substr(0, len);
    }
    if (first[0] >= 'a' && first[0] <= 'z') first[0] = char(first[0] - 32);
    lv_obj_center(label(av, first, &t5_font_80, TEXT));

    wrap_label(c, n, &t5_font_48, TEXT);
    status_label = wrap_label(c, status_text(i), &t5_font_32,
                              i.state == CallState::Active ? GOOD : i.state == CallState::Ended ? MUTED : ACCENT);
    if (i.video_offer && i.state != CallState::Ended)
        wrap_label(c, "They asked for video. The Tab5 answers with voice only.", &t5_font_24, MUTED);
    if (i.state == CallState::Ringing)
        wrap_label(c, "Encrypted voice (WebRTC, keys from a Nostr-signed offer).", &t5_font_24, MUTED);

    lv_obj_t* gap = lv_obj_create(c);
    lv_obj_remove_style_all(gap);
    lv_obj_set_size(gap, 10, 1);
    lv_obj_set_flex_grow(gap, 1);

    lv_obj_t* row = lv_obj_create(c);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(row, 0, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_bottom(row, 120, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);

    switch (i.state) {
        case CallState::Ringing:
            round_button(row, LV_SYMBOL_CLOSE, "Decline", BAD, [] {
                stop_ring();
                H.calls->decline();
            });
            round_button(row, LV_SYMBOL_CALL, "Answer", CALLC, [] {
                stop_ring();
                std::string err;
                if (!H.calls->answer(err)) toast(err);
            });
            break;
        case CallState::Calling:
        case CallState::Connecting:
        case CallState::Active:
            round_button(row, LV_SYMBOL_MUTE, i.muted ? "Unmute" : "Mute",
                         i.muted ? ACCENT : CARD2, [] {
                             H.calls->set_muted(!H.calls->info().muted);
                             draw();
                         });
            round_button(row, LV_SYMBOL_CALL, "Hang up", BAD, [] { H.calls->hang_up(); });
            round_button(row, i.speaker ? LV_SYMBOL_VOLUME_MAX : LV_SYMBOL_VOLUME_MID,
                         i.speaker ? "Speaker" : "Quiet", i.speaker ? ACCENT : CARD2, [] {
                             H.calls->set_speaker(!H.calls->info().speaker);
                             draw();
                         });
            break;
        case CallState::Ended: {
            std::string p = i.peer;
            round_button(row, LV_SYMBOL_LEFT, "Back", CARD2, [p] {
                shown = CallState::Idle;
                dm_open_chat(p);
            });
            if (!p.empty())
                round_button(row, LV_SYMBOL_CALL, "Call again", CALLC, [p] { call_start(p); });
            break;
        }
        default: break;
    }
    // The old screen is deleted after the new one fades in, so only forget
    // the label if it still belongs to the screen being deleted.
    lv_obj_add_event_cb(
        s,
        [](lv_event_t* e) {
            if (status_label == lv_event_get_user_data(e)) status_label = nullptr;
        },
        LV_EVENT_DELETE, status_label);
    show(s);
}

// Runs on the UI thread a few times a second.
static void follow() {
    if (!H.calls) return;
    H.calls->tick();
    CallInfo i = H.calls->info();
    bool busy = i.state != CallState::Idle && i.state != CallState::Ended;
    if (busy) touch();  // no auto-lock mid-call
    if (i.state == CallState::Ringing) {
        uint64_t now = platform_millis();
        if (now - last_ring > 3000) {
            last_ring = now;
            ring();
        }
    } else if (shown == CallState::Ringing) {
        stop_ring();
        last_ring = 0;
    }
    if (i.state != shown || (i.state != CallState::Idle && i.peer != shown_peer)) {
        if (i.state == CallState::Idle) {
            // The "ended" screen timed out: back to the chat.
            std::string p = shown_peer;
            bool was_ours = shown != CallState::Idle;
            shown = CallState::Idle;
            if (was_ours) dm_open_chat(p);
        } else {
            draw();
        }
        return;
    }
    if (status_label && i.state == CallState::Active) lv_label_set_text(status_label, status_text(i).c_str());
}

void call_attach(const CallHooks& h) {
    H = h;
    if (!H.calls) return;
    dm_set_caller([](const std::string& peer) { call_start(peer); });
    H.calls->on_change = [] { ui_post([] { follow(); }); };
    static lv_timer_t* t = nullptr;
    if (!t) t = lv_timer_create([](lv_timer_t*) { follow(); }, 250, nullptr);
}

void call_start(const std::string& peer) {
    if (!H.calls) return;
    if (!H.available) {
        toast("This build can't make calls.");
        return;
    }
    if (!H.calls->settings().enabled) {
        toast("Calls are off. Turn them on in Settings > Calls.");
        return;
    }
    std::string err;
    if (!H.calls->call(peer, err)) {
        toast(err);
        return;
    }
    draw();
}

// ---------------------------------------------------------------- settings

struct Fields {
    lv_obj_t *on, *anyone, *relay, *url, *user, *pass, *stun, *kb, *content;
};
static Fields F;

static lv_obj_t* field(lv_obj_t* c, const char* title, const char* placeholder, const std::string& value,
                       bool password = false) {
    label(c, title, &t5_font_24, MUTED);
    lv_obj_t* ta = lv_textarea_create(c);
    lv_obj_set_width(ta, LV_PCT(100));
    lv_textarea_set_one_line(ta, true);
    lv_textarea_set_max_length(ta, 200);
    lv_textarea_set_placeholder_text(ta, placeholder);
    lv_textarea_set_password_mode(ta, password);
    lv_textarea_set_text(ta, value.c_str());
    lv_obj_set_style_text_font(ta, &t5_font_28, 0);
    lv_obj_set_style_bg_color(ta, CARD2, 0);
    lv_obj_set_style_text_color(ta, TEXT, 0);
    lv_obj_set_style_text_color(ta, MUTED, LV_PART_TEXTAREA_PLACEHOLDER);
    lv_obj_set_style_text_opa(ta, LV_OPA_60, LV_PART_TEXTAREA_PLACEHOLDER);
    lv_obj_set_style_border_width(ta, 0, 0);
    lv_obj_set_style_radius(ta, 20, 0);
    lv_obj_add_event_cb(
        ta,
        [](lv_event_t* e) {
            lv_obj_t* t = lv_event_get_target_obj(e);
            lv_keyboard_set_textarea(F.kb, t);
            lv_obj_remove_flag(F.kb, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_height(F.content, 1280 - 110 - 440);
            lv_obj_update_layout(F.content);
            lv_obj_scroll_to_view_recursive(t, LV_ANIM_OFF);
        },
        LV_EVENT_FOCUSED, nullptr);
    lv_obj_add_event_cb(ta, [](lv_event_t*) { lv_obj_send_event(F.kb, LV_EVENT_CANCEL, nullptr); }, LV_EVENT_READY,
                        nullptr);
    return ta;
}

static lv_obj_t* toggle(lv_obj_t* parent, const char* title, const char* note, bool on) {
    lv_obj_t* k = card(parent);
    lv_obj_t* row = lv_obj_create(k);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(row, 0, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t* l = label(row, title, &t5_font_28, TEXT);
    lv_obj_set_width(l, 460);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_align(l, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_t* sw = lv_switch_create(row);
    lv_obj_set_size(sw, 100, 54);
    lv_obj_align(sw, LV_ALIGN_RIGHT_MID, 0, 0);
    if (on) lv_obj_add_state(sw, LV_STATE_CHECKED);
    lv_obj_set_style_bg_color(sw, CALLC, LV_PART_INDICATOR | LV_STATE_CHECKED);
    if (note) {
        lv_obj_t* n = label(k, note, &t5_font_24, MUTED);
        lv_obj_set_width(n, LV_PCT(100));
        lv_label_set_long_mode(n, LV_LABEL_LONG_WRAP);
    }
    return sw;
}

static std::string trim(std::string s) {
    while (!s.empty() && s.back() == ' ') s.pop_back();
    while (!s.empty() && s.front() == ' ') s.erase(0, 1);
    return s;
}

static void save_settings() {
    CallSettings c;
    c.enabled = lv_obj_has_state(F.on, LV_STATE_CHECKED);
    c.anyone = lv_obj_has_state(F.anyone, LV_STATE_CHECKED);
    c.relay_only = lv_obj_has_state(F.relay, LV_STATE_CHECKED);
    std::string url = trim(lv_textarea_get_text(F.url)), stun = trim(lv_textarea_get_text(F.stun));
    std::string err;
    if (!url.empty()) {
        if (url.compare(0, 5, "turn:") != 0) url = "turn:" + url;
        if (!ice_url_valid(url, err)) {
            toast(err);
            return;
        }
        c.ice.push_back({url, trim(lv_textarea_get_text(F.user)), lv_textarea_get_text(F.pass)});
    }
    if (!stun.empty()) {
        if (stun.compare(0, 5, "stun:") != 0) stun = "stun:" + stun;
        if (!ice_url_valid(stun, err)) {
            toast(err);
            return;
        }
        c.ice.push_back({stun, "", ""});
    }
    if (c.relay_only && url.empty()) {
        toast("Hide my IP needs your TURN server.");
        return;
    }
    if (!H.save || !H.save(c, err)) {
        toast(err.empty() ? "Could not save" : err);
        return;
    }
    toast("Saved");
    open_settings();
}

void call_settings_show() {
    if (!H.calls) return;
    if (H.unlocked && !H.unlocked()) {
        toast("Unlock first");
        return;
    }
    CallSettings cfg = H.calls->settings();
    IceServer turn, stun;
    for (auto& s : cfg.ice) {
        if (s.url.compare(0, 5, "turn:") == 0 && turn.url.empty()) turn = s;
        if (s.url.compare(0, 5, "stun:") == 0 && stun.url.empty()) stun = s;
    }
    lv_obj_t* s = screen();
    header(s, "Calls", [] { open_settings(); });
    lv_obj_t* c = content(s);
    F.content = c;
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_t* intro = label(c,
                            H.available ? "Encrypted voice calls with 0xchat and other Tab5s you message. Calls "
                                          "ring while the Tab5 is unlocked."
                                        : "This build can't make calls.",
                            &t5_font_24, MUTED);
    lv_obj_set_width(intro, LV_PCT(100));
    lv_label_set_long_mode(intro, LV_LABEL_LONG_WRAP);
    F.on = toggle(c, "Take calls", nullptr, cfg.enabled);
    F.anyone = toggle(c, "Anyone can call",
                      "Off: only people you've messaged ring the Tab5. Others are ignored without a reply.",
                      cfg.anyone);
    F.relay = toggle(c, "Hide my IP (relay only)",
                     "All audio goes through your TURN server, so callers never see your home IP.", cfg.relay_only);

    lv_obj_t* k = card(c);
    label(k, "Your TURN server", &t5_font_28, TEXT);
    lv_obj_t* n = label(k,
                        "Gets calls through strict routers. Use your own (e.g. coturn on your VPS); nothing "
                        "is sent to anyone else's server. Without one, calls work on the same network or "
                        "simple home routers.",
                        &t5_font_24, MUTED);
    lv_obj_set_width(n, LV_PCT(100));
    lv_label_set_long_mode(n, LV_LABEL_LONG_WRAP);
    F.url = field(k, "Server", "turn:vps.example.org:3478", turn.url);
    F.user = field(k, "User", "", turn.user);
    F.pass = field(k, "Password", "", turn.pass, true);
    F.stun = field(k, "STUN (optional)", "stun:vps.example.org:3478", stun.url);

    button(c, "Save", CALLC, [] { save_settings(); });

    F.kb = lv_keyboard_create(s);
    lv_obj_set_size(F.kb, LV_PCT(100), 440);
    lv_obj_align(F.kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_add_flag(F.kb, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(
        F.kb,
        [](lv_event_t* e) {
            lv_event_code_t code = lv_event_get_code(e);
            if (code != LV_EVENT_READY && code != LV_EVENT_CANCEL) return;
            lv_obj_add_flag(F.kb, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_height(F.content, 1280 - 110);
            lv_obj_t* ta = lv_keyboard_get_textarea(F.kb);
            if (ta) lv_obj_remove_state(ta, LV_STATE_FOCUSED);
        },
        LV_EVENT_ALL, nullptr);
    show(s);
    // Start at the top (the keypad group would otherwise focus, and scroll to, Save).
    if (lv_group_get_default()) lv_group_focus_obj(F.on);
    lv_obj_update_layout(c);
    lv_obj_scroll_to_y(c, 0, LV_ANIM_OFF);
}

}  // namespace t5
