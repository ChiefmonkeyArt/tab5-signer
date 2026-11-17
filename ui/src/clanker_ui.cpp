// Talk to your clanker: type, or hold the mic and speak. Replies can be read
// aloud. Network and audio work runs on worker threads.
#include "clanker_ui.h"

#include <atomic>
#include <thread>

#include "t5/nip19.h"
#include "t5/platform.h"
#include "t5ui.h"

namespace t5 {

using namespace ui;

static Clanker* C = nullptr;
static uint32_t gen = 0;
static bool on_chat = false;
static std::atomic<bool> busy{false};
static bool recording = false;
static std::string status_text;   // "Listening…", "Thinking…"
static std::string pending_user;  // shown while the clanker thinks
static std::string draft_text;
static bool draft_kb = false;

static const lv_color_t MINE = lv_color_hex(0x0A84FF);
static const lv_color_t CLANK = lv_color_hex(0xE67E22);
static const lv_color_t REC = lv_color_hex(0xE5484D);

static void show_chat();
static void show_settings();

static lv_obj_t* wrap_label(lv_obj_t* p, const std::string& t, const lv_font_t* f, lv_color_t c) {
    lv_obj_t* l = label(p, t, f, c);
    lv_obj_set_width(l, LV_PCT(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    return l;
}

static void show_screen(lv_obj_t* s, bool chat) {
    uintptr_t g = ++gen;
    on_chat = false;
    lv_obj_add_event_cb(
        s,
        [](lv_event_t* e) {
            if (uintptr_t(lv_event_get_user_data(e)) == gen) on_chat = false;
        },
        LV_EVENT_SCREEN_UNLOAD_START, reinterpret_cast<void*>(g));
    show(s);
    on_chat = chat;
}

static void redraw() {
    if (on_chat) show_chat();
}

static void set_status(const std::string& s) {
    status_text = s;
    redraw();
}

// ---------------------------------------------------------------- a turn

static void finish(const std::string& err) {
    busy = false;
    pending_user.clear();
    status_text.clear();
    if (!err.empty()) toast(err);
    redraw();
}

// Runs on a worker: ask, then (optionally) speak the reply.
static void ask_and_speak(const std::string& text) {
    std::string reply, err;
    if (!C->ask(text, reply, err)) {
        ui_post([err] { finish(err); });
        return;
    }
    UiServices* S = services();
    if (!C->settings().speak || !S->play) {
        ui_post([] { finish(""); });
        return;
    }
    ui_post([] {
        pending_user.clear();
        set_status("Speaking…");
    });
    std::vector<int16_t> pcm;
    int rate = 0;
    if (!C->speak(reply, pcm, rate, err)) {
        ui_post([err] { finish("Couldn't read it aloud: " + err); });
        return;
    }
    ui_post([pcm, rate] {
        UiServices* S = services();
        if (S->play) S->play(pcm, rate);
        finish("");
    });
}

static void send_text(const std::string& in) {
    std::string text = in;
    while (!text.empty() && (text.back() == ' ' || text.back() == '\n')) text.pop_back();
    if (text.empty() || busy) return;
    busy = true;
    draft_text.clear();
    pending_user = text;
    status_text = "Thinking…";
    redraw();
    std::thread([text] { ask_and_speak(text); }).detach();
}

static void send_voice(std::vector<int16_t> pcm) {
    busy = true;
    status_text = "Listening back…";
    redraw();
    std::thread([pcm] {
        std::string text, err;
        if (!C->transcribe(pcm, 16000, text, err)) {
            ui_post([err] { finish(err); });
            return;
        }
        ui_post([text] {
            pending_user = text;
            set_status("Thinking…");
        });
        ask_and_speak(text);
    }).detach();
}

// The button stays on screen while held (redrawing would lose the release).
static void mic_down(lv_obj_t* btn) {
    UiServices* S = services();
    touch();
    if (busy || recording || !S->mic_start) return;
    if (S->play_stop) S->play_stop();
    if (!S->mic_start()) {
        toast("Microphone not available");
        return;
    }
    recording = true;
    lv_obj_set_style_bg_color(btn, REC, 0);
    lv_label_set_text(lv_obj_get_child(btn, 0), "Listening… let go to send");
}

static void mic_up() {
    UiServices* S = services();
    touch();
    if (!recording) return;
    recording = false;
    std::vector<int16_t> pcm = S->mic_stop ? S->mic_stop() : std::vector<int16_t>{};
    ui_post([pcm] { send_voice(pcm); });
}

// ---------------------------------------------------------------- chat

static void bubble(lv_obj_t* list, bool mine, const std::string& text, bool faded) {
    lv_obj_t* row = lv_obj_create(list);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(row, 0, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, mine ? LV_FLEX_ALIGN_END : LV_FLEX_ALIGN_START,
                          mine ? LV_FLEX_ALIGN_END : LV_FLEX_ALIGN_START);
    lv_obj_t* b = lv_obj_create(row);
    lv_obj_set_size(b, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_max_width(b, 560, 0);
    lv_obj_set_style_bg_color(b, mine ? MINE : CARD2, 0);
    lv_obj_set_style_bg_opa(b, faded ? LV_OPA_60 : LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_radius(b, 26, 0);
    lv_obj_set_style_pad_hor(b, 24, 0);
    lv_obj_set_style_pad_ver(b, 16, 0);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t* t = label(b, text, &t5_font_28, TEXT);
    lv_label_set_long_mode(t, LV_LABEL_LONG_WRAP);
    lv_point_t sz;
    lv_text_get_size(&sz, text.c_str(), &t5_font_28, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    lv_obj_set_width(t, sz.x > 512 ? 512 : LV_SIZE_CONTENT);
}

static lv_obj_t* round_button(lv_obj_t* p, int size, lv_color_t bg, const char* sym, const lv_font_t* f) {
    lv_obj_t* b = lv_button_create(p);
    lv_obj_set_size(b, size, size);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(b, bg, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_center(label(b, sym, f, TEXT));
    return b;
}

static lv_obj_t* header_icon(lv_obj_t* h, const char* sym, int x, lv_color_t c, std::function<void()> fn) {
    lv_obj_t* b = lv_button_create(h);
    lv_obj_set_size(b, 88, 72);
    lv_obj_align(b, LV_ALIGN_RIGHT_MID, x, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_center(label(b, sym, &lv_font_montserrat_28, c));
    on_click(b, std::move(fn));
    return b;
}

static void show_chat() {
    if (!C->configured()) {
        show_settings();
        return;
    }
    UiServices* S = services();
    bool has_mic = bool(S->mic_start);
    ClankerSettings cfg = C->settings();

    lv_obj_t* s = screen();
    lv_obj_t* h = header(s, "Clanker", [] { go_home(); });
    header_icon(h, LV_SYMBOL_SETTINGS, 0, MUTED, [] { show_settings(); });
    header_icon(h, cfg.speak ? LV_SYMBOL_VOLUME_MAX : LV_SYMBOL_MUTE, -92, cfg.speak ? CLANK : MUTED, [] {
        ClankerSettings c = C->settings();
        c.speak = !c.speak;
        std::string err;
        if (!C->save_settings(c, err)) toast(err);
        if (!c.speak && services()->play_stop) services()->play_stop();
        toast(c.speak ? "Replies read aloud" : "Replies on screen only");
        show_chat();
    });

    const int kBar = has_mic ? 250 : 120, kKb = 440;
    lv_obj_t* list = lv_obj_create(s);
    lv_obj_set_size(list, LV_PCT(100), 1280 - 110 - kBar);
    lv_obj_align(list, LV_ALIGN_TOP_MID, 0, 110);
    lv_obj_set_style_bg_opa(list, 0, 0);
    lv_obj_set_style_border_width(list, 0, 0);
    lv_obj_set_style_pad_hor(list, 28, 0);
    lv_obj_set_style_pad_row(list, 14, 0);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);

    auto hist = C->history();
    if (hist.empty() && pending_user.empty()) {
        lv_obj_t* l = wrap_label(list,
                                 has_mic ? "Type a message, or hold the mic and talk. Your words go only to the "
                                           "clanker you set up, signed by this device. Nothing is saved."
                                         : "Type a message. Your words go only to the clanker you set up, "
                                           "signed by this device. Nothing is saved.",
                                 &t5_font_24, MUTED);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    }
    for (auto& m : hist) bubble(list, m.mine, m.text, false);
    if (!pending_user.empty()) bubble(list, true, pending_user, true);
    if (!status_text.empty()) {
        lv_obj_t* st = label(list, status_text, &t5_font_24, recording ? REC : CLANK);
        (void)st;
    }
    lv_obj_update_layout(list);
    lv_obj_scroll_to_y(list, LV_COORD_MAX, LV_ANIM_OFF);

    lv_obj_t* bar = lv_obj_create(s);
    lv_obj_set_size(bar, LV_PCT(100), kBar);
    lv_obj_align(bar, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(bar, CARD, 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_radius(bar, 0, 0);
    lv_obj_set_style_pad_all(bar, 14, 0);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* row = lv_obj_create(bar);
    lv_obj_set_size(row, LV_PCT(100), 92);
    lv_obj_align(row, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_bg_opa(row, 0, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_style_pad_column(row, 14, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* ta = lv_textarea_create(row);
    lv_obj_set_height(ta, 92);
    lv_obj_set_flex_grow(ta, 1);
    lv_textarea_set_one_line(ta, true);
    lv_textarea_set_max_length(ta, 2000);
    lv_textarea_set_placeholder_text(ta, "Ask your clanker");
    lv_textarea_set_text(ta, draft_text.c_str());
    lv_obj_set_style_text_font(ta, &t5_font_28, 0);
    lv_obj_set_style_bg_color(ta, CARD2, 0);
    lv_obj_set_style_text_color(ta, TEXT, 0);
    lv_obj_set_style_border_width(ta, 0, 0);
    lv_obj_set_style_radius(ta, 46, 0);
    lv_obj_set_style_pad_hor(ta, 28, 0);
    lv_obj_set_style_pad_top(ta, 26, 0);
    lv_obj_add_event_cb(
        ta, [](lv_event_t* e) { draft_text = lv_textarea_get_text(lv_event_get_target_obj(e)); },
        LV_EVENT_VALUE_CHANGED, nullptr);
    lv_obj_add_event_cb(
        ta, [](lv_event_t* e) { send_text(lv_textarea_get_text(lv_event_get_target_obj(e))); }, LV_EVENT_READY,
        nullptr);
    lv_obj_t* send = round_button(row, 92, busy ? CARD2 : MINE, LV_SYMBOL_UP, &lv_font_montserrat_32);
    on_click(send, [ta] { send_text(lv_textarea_get_text(ta)); });

    lv_obj_t* mic = nullptr;
    if (has_mic) {
        mic = lv_button_create(bar);
        lv_obj_set_size(mic, LV_PCT(100), 110);
        lv_obj_align(mic, LV_ALIGN_BOTTOM_MID, 0, 0);
        lv_obj_set_style_radius(mic, 55, 0);
        lv_obj_set_style_bg_color(mic, recording ? REC : (busy ? CARD2 : CLANK), 0);
        lv_obj_set_style_shadow_width(mic, 0, 0);
        lv_obj_t* ml = label(mic,
                             recording ? "Listening… let go to send"
                             : busy    ? "Wait…"
                                       : "Hold to talk",
                             &t5_font_28, TEXT);
        lv_obj_center(ml);
        lv_obj_add_event_cb(
            mic,
            [](lv_event_t* e) {
                lv_event_code_t c = lv_event_get_code(e);
                if (c == LV_EVENT_PRESSED) mic_down(lv_event_get_target_obj(e));
                if (c == LV_EVENT_RELEASED || c == LV_EVENT_PRESS_LOST) mic_up();
            },
            LV_EVENT_ALL, nullptr);
    }

    lv_obj_t* kb = lv_keyboard_create(s);
    lv_keyboard_set_textarea(kb, ta);
    lv_obj_set_size(kb, LV_PCT(100), kKb);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_add_flag(kb, LV_OBJ_FLAG_HIDDEN);
    struct Parts {
        lv_obj_t *list, *bar, *kb, *mic;
        int bar_h;
    };
    auto* parts = new Parts{list, bar, kb, mic, kBar};
    lv_obj_add_event_cb(
        s, [](lv_event_t* e) { delete static_cast<Parts*>(lv_event_get_user_data(e)); }, LV_EVENT_DELETE, parts);
    static auto set_kb = [](Parts* p, bool on) {
        draft_kb = on;
        if (on == !lv_obj_has_flag(p->kb, LV_OBJ_FLAG_HIDDEN)) return;
        if (on)
            lv_obj_remove_flag(p->kb, LV_OBJ_FLAG_HIDDEN);
        else
            lv_obj_add_flag(p->kb, LV_OBJ_FLAG_HIDDEN);
        // With the keyboard up only the typing row shows.
        int bar_h = on ? 120 : p->bar_h;
        if (p->mic) {
            if (on)
                lv_obj_add_flag(p->mic, LV_OBJ_FLAG_HIDDEN);
            else
                lv_obj_remove_flag(p->mic, LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_set_height(p->bar, bar_h);
        lv_obj_align(p->bar, LV_ALIGN_BOTTOM_MID, 0, on ? -440 : 0);
        lv_obj_set_height(p->list, 1280 - 110 - bar_h - (on ? 440 : 0));
        lv_obj_update_layout(p->list);
        lv_obj_scroll_to_y(p->list, LV_COORD_MAX, LV_ANIM_OFF);
    };
    lv_obj_add_event_cb(
        ta, [](lv_event_t* e) { set_kb(static_cast<Parts*>(lv_event_get_user_data(e)), true); }, LV_EVENT_FOCUSED,
        parts);
    lv_obj_add_event_cb(
        kb,
        [](lv_event_t* e) {
            auto* p = static_cast<Parts*>(lv_event_get_user_data(e));
            if (lv_event_get_code(e) == LV_EVENT_READY) send_text(lv_textarea_get_text(lv_keyboard_get_textarea(p->kb)));
            if (lv_event_get_code(e) == LV_EVENT_CANCEL) set_kb(p, false);
        },
        LV_EVENT_ALL, parts);
    if (draft_kb) {
        lv_obj_add_state(ta, LV_STATE_FOCUSED);
        set_kb(parts, true);
    }
    show_screen(s, true);
}

// ---------------------------------------------------------------- settings

struct Fields {
    lv_obj_t *url, *auth, *key, *model, *voice, *speak, *kb, *content;
};
static Fields F;

static lv_obj_t* field(lv_obj_t* c, const char* title, const char* placeholder, const std::string& value,
                       bool password = false) {
    label(c, title, &t5_font_24, MUTED);
    lv_obj_t* ta = lv_textarea_create(c);
    lv_obj_set_width(ta, LV_PCT(100));
    lv_textarea_set_one_line(ta, true);
    lv_textarea_set_placeholder_text(ta, placeholder);
    lv_textarea_set_password_mode(ta, password);
    lv_textarea_set_text(ta, value.c_str());
    lv_obj_set_style_text_font(ta, &t5_font_28, 0);
    lv_obj_set_style_bg_color(ta, CARD2, 0);
    lv_obj_set_style_text_color(ta, TEXT, 0);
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
    // Enter (laptop keyboard) closes the on-screen one too.
    lv_obj_add_event_cb(ta, [](lv_event_t*) { lv_obj_send_event(F.kb, LV_EVENT_CANCEL, nullptr); }, LV_EVENT_READY,
                        nullptr);
    return ta;
}

static bool read_fields(ClankerSettings& c) {
    c = C->settings();
    c.url = lv_textarea_get_text(F.url);
    uint32_t a = lv_dropdown_get_selected(F.auth);
    c.auth = a == 0 ? "nostr" : a == 1 ? "key" : "none";
    c.api_key = lv_textarea_get_text(F.key);
    c.model = lv_textarea_get_text(F.model);
    c.voice = lv_textarea_get_text(F.voice);
    if (c.voice.empty()) c.voice = ClankerSettings{}.voice;
    c.speak = lv_obj_has_state(F.speak, LV_STATE_CHECKED);
    for (auto* s : {&c.url, &c.model, &c.voice})
        while (!s->empty() && s->back() == ' ') s->pop_back();
    return true;
}

static void show_settings() {
    ClankerSettings cfg = C->settings();
    lv_obj_t* s = screen();
    header(s, "Clanker setup", [] {
        if (C->configured())
            show_chat();
        else
            go_home();
    });
    lv_obj_t* c = content(s);
    F.content = c;
    wrap_label(c,
               "Talk to your own AI agent. Any OpenAI-compatible server works: Ollama or llama.cpp at home, "
               "or the clanker gateway in tools/clanker-gateway.",
               &t5_font_24, MUTED);
    F.url = field(c, "Address", "https://ai.example.com/v1", cfg.url);

    label(c, "Sign in with", &t5_font_24, MUTED);
    F.auth = lv_dropdown_create(c);
    lv_obj_set_width(F.auth, LV_PCT(100));
    lv_dropdown_set_options(F.auth, "This device's npub (NIP-98)\nAPI key\nNothing (home network)");
    lv_dropdown_set_selected(F.auth, cfg.auth == "key" ? 1 : cfg.auth == "none" ? 2 : 0);
    lv_obj_set_style_text_font(F.auth, &t5_font_28, 0);
    lv_obj_set_style_bg_color(F.auth, CARD2, 0);
    lv_obj_set_style_text_color(F.auth, TEXT, 0);
    lv_obj_set_style_border_width(F.auth, 0, 0);
    lv_obj_t* dl = lv_dropdown_get_list(F.auth);
    lv_obj_set_style_text_font(dl, &t5_font_28, 0);
    lv_obj_set_style_bg_color(dl, CARD2, 0);
    lv_obj_set_style_text_color(dl, TEXT, 0);

    F.key = field(c, "API key (only for API key sign-in)", "sk-...", cfg.api_key, true);
    F.model = field(c, "Chat model (blank = server's choice)", "llama3.2", cfg.model);
    F.voice = field(c, "Voice", "alloy", cfg.voice);

    lv_obj_t* row = lv_obj_create(c);
    lv_obj_set_size(row, LV_PCT(100), 80);
    lv_obj_set_style_bg_opa(row, 0, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_align(label(row, "Read replies aloud", &t5_font_28, TEXT), LV_ALIGN_LEFT_MID, 0, 0);
    F.speak = lv_switch_create(row);
    lv_obj_set_size(F.speak, 100, 54);
    lv_obj_align(F.speak, LV_ALIGN_RIGHT_MID, 0, 0);
    if (cfg.speak) lv_obj_add_state(F.speak, LV_STATE_CHECKED);
    lv_obj_set_style_bg_color(F.speak, GOOD, LV_PART_INDICATOR | LV_STATE_CHECKED);

    button(c, "Save", ACCENT, [] {
        ClankerSettings n;
        read_fields(n);
        if (n.url.empty()) {
            toast("Type the clanker's address");
            return;
        }
        std::string err;
        if (!C->save_settings(n, err)) {
            toast(err);
            return;
        }
        draft_kb = false;
        show_chat();
    });
    button(c, "Test connection", CARD2, [] {
        ClankerSettings n;
        read_fields(n);
        std::string err;
        if (n.url.empty() || !C->save_settings(n, err)) {
            toast(err.empty() ? "Type the clanker's address" : err);
            return;
        }
        toast("Testing…");
        std::thread([] {
            std::string sum, err;
            bool ok = C->test(sum, err);
            ui_post([ok, sum, err] { toast(ok ? sum : err); });
        }).detach();
    });
    if (!C->history().empty())
        button(c, "Clear conversation", BAD, [] {
            C->clear();
            toast("Conversation cleared");
            show_settings();
        });

    // For the gateway's ALLOW list.
    lv_obj_t* k = card(c);
    label(k, "This device's npub", &t5_font_28, TEXT);
    wrap_label(k, "Add it to your gateway's ALLOW list. Only signed requests from it get through.", &t5_font_24,
               MUTED);
    std::string npub = npub_encode(services()->signer->user_pubkey());
    lv_obj_t* q = qr(k, npub, 300);
    lv_obj_set_style_align(q, LV_ALIGN_CENTER, 0);
    lv_obj_t* nl = wrap_label(k, npub, &t5_font_24, MUTED);
    lv_obj_set_style_text_align(nl, LV_TEXT_ALIGN_CENTER, 0);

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
            lv_obj_t* t = lv_keyboard_get_textarea(F.kb);
            if (t) lv_obj_remove_state(t, LV_STATE_FOCUSED);
        },
        LV_EVENT_ALL, nullptr);
    show_screen(s, false);
}

// ---------------------------------------------------------------- entry

void clanker_show(Clanker& c) {
    C = &c;
    show_chat();
}

}  // namespace t5
