// Private messages screens: conversations, one chat, new chat by scanning an
// npub QR, and our own QR. Network work runs on worker threads.
#include "dm_ui.h"

#include <ctime>
#include <memory>
#include <thread>

#include "t5/nip19.h"
#include "t5/platform.h"
#include "t5ui.h"

namespace t5 {

using namespace ui;

static Messenger* M = nullptr;
static uint32_t gen = 0;
static std::string open_peer;  // chat on screen, or ""
static bool on_list = false;
static int last_unread = 0;

static const lv_color_t MINE = lv_color_hex(0x0A84FF);

static void show_list();
static void show_chat(const std::string peer);

static void show_screen(lv_obj_t* s) {
    uintptr_t g = ++gen;
    open_peer.clear();
    on_list = false;
    // Leaving for a screen outside Messages: stop redrawing chats.
    lv_obj_add_event_cb(
        s,
        [](lv_event_t* e) {
            if (uintptr_t(lv_event_get_user_data(e)) != gen) return;
            open_peer.clear();
            on_list = false;
        },
        LV_EVENT_SCREEN_UNLOAD_START, reinterpret_cast<void*>(g));
    show(s);
}

static void bg(std::function<void()> work, std::function<void()> done) {
    uint32_t g = gen;
    std::thread([work, done, g] {
        work();
        ui_post([done, g] {
            if (g == gen && done) done();
        });
    }).detach();
}

static lv_obj_t* wrap_label(lv_obj_t* p, const std::string& t, const lv_font_t* f, lv_color_t c) {
    lv_obj_t* l = label(p, t, f, c);
    lv_obj_set_width(l, LV_PCT(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    return l;
}

static std::string when(int64_t t) {
    if (!t) return "";
    time_t tt = time_t(t), now = time(nullptr);
    struct tm a, b;
    localtime_r(&tt, &a);
    localtime_r(&now, &b);
    char s[32];
    strftime(s, sizeof s, (a.tm_yday == b.tm_yday && a.tm_year == b.tm_year) ? "%H:%M" : "%d %b", &a);
    return s;
}

static std::string one_line(std::string s, size_t max) {
    for (auto& c : s)
        if (c == '\n' || c == '\r') c = ' ';
    if (s.size() <= max) return s;
    size_t cut = max;
    while (cut > 0 && (uint8_t(s[cut]) & 0xC0) == 0x80) cut--;  // don't split a UTF-8 character
    return s.substr(0, cut) + "…";
}

// Messages arrive on network threads; redraw whatever is showing.
static void changed() {
    ui_post([] {
        if (!M || !M->is_open()) return;
        int u = M->unread_total();
        if (!open_peer.empty()) {
            std::string p = open_peer;  // a copy: show_chat clears open_peer
            show_chat(p);
        } else if (on_list) {
            show_list();
        } else if (u > last_unread) {
            for (auto& t : M->threads())
                if (t.unread) {
                    toast("Message from " + t.name);
                    break;
                }
        }
        last_unread = M->unread_total();
    });
}

// ---------------------------------------------------------------- my code

static void show_my_code() {
    lv_obj_t* s = screen();
    header(s, "My code", [] { show_list(); });
    lv_obj_t* c = content(s);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    std::string npub = npub_encode(services()->signer->user_pubkey());
    qr(c, "nostr:" + npub, 560);
    lv_obj_t* l = wrap_label(c, npub, &t5_font_24, MUTED);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    wrap_label(c, "Scan this in 0xchat, Amethyst or another Tab5 to message this device.", &t5_font_28, TEXT);
    show_screen(s);
}

// ---------------------------------------------------------------- new chat

static void show_new_chat() {
    UiServices* S = services();
    lv_obj_t* s = screen();
    header(s, "New chat", [S] {
        if (S->scan_stop) S->scan_stop();
        show_list();
    });
    lv_obj_t* c = content(s);
    wrap_label(c, "Scan the person's Nostr QR code (their npub).", &t5_font_28, TEXT);
    lv_obj_t* view = lv_obj_create(c);
    lv_obj_set_size(view, LV_PCT(100), 700);
    lv_obj_set_style_bg_color(view, lv_color_black(), 0);
    lv_obj_set_style_border_width(view, 0, 0);
    lv_obj_set_style_radius(view, 28, 0);
    lv_obj_set_style_pad_all(view, 0, 0);
    lv_obj_remove_flag(view, LV_OBJ_FLAG_SCROLLABLE);
    show_screen(s);
    if (S->scan_start)
        S->scan_start(view, [S](const std::string& code) {
            if (S->scan_stop) S->scan_stop();
            std::string peer, err;
            if (!M->add_contact(code, peer, err)) {
                toast(err);
                show_list();
                return;
            }
            show_chat(peer);
        });
}

// ---------------------------------------------------------------- list

static void publish_card(lv_obj_t* c) {
    lv_obj_t* k = card(c);
    label(k, "Let other apps reach you", &t5_font_32, TEXT);
    wrap_label(k,
               "Posts a public list of the relays this device reads messages from, so 0xchat, Amethyst and "
               "others know where to send.",
               &t5_font_24, MUTED);
    lv_obj_t* b = button(k, "Publish", ACCENT, nullptr);
    on_click(b, [b] {
        lv_obj_add_state(b, LV_STATE_DISABLED);
        auto err = std::make_shared<std::string>();
        auto ok = std::make_shared<bool>(false);
        bg([err, ok] { *ok = M->publish_relays(*err); },
           [err, ok] {
               toast(*ok ? "Published" : *err);
               show_list();
           });
    });
}

static void show_list() {
    lv_obj_t* s = screen();
    lv_obj_t* h = header(s, "Messages", [] { go_home(); });
    lv_obj_t* add = lv_button_create(h);
    lv_obj_set_size(add, 96, 72);
    lv_obj_align(add, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_style_bg_opa(add, LV_OPA_TRANSP, 0);
    lv_obj_set_style_shadow_width(add, 0, 0);
    lv_obj_center(label(add, LV_SYMBOL_PLUS, &lv_font_montserrat_32, ACCENT));
    on_click(add, [] { show_new_chat(); });

    lv_obj_t* c = content(s);
    lv_obj_set_style_pad_row(c, 16, 0);
    if (!M->relays_published()) publish_card(c);

    auto threads = M->threads();
    if (threads.empty()) {
        lv_obj_t* k = card(c);
        wrap_label(k, "No messages yet. Tap + and scan someone's Nostr QR code, or show yours.", &t5_font_28, MUTED);
    }
    for (auto& t : threads) {
        lv_obj_t* row = card(c);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_pad_row(row, 6, 0);
        lv_obj_t* top = lv_obj_create(row);
        lv_obj_set_size(top, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(top, 0, 0);
        lv_obj_set_style_border_width(top, 0, 0);
        lv_obj_set_style_pad_all(top, 0, 0);
        lv_obj_remove_flag(top, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(top, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t* n = label(top, one_line(t.name, 30), &t5_font_32, TEXT);
        lv_obj_align(n, LV_ALIGN_LEFT_MID, 0, 0);
        lv_obj_t* w = label(top, when(t.last_at), &t5_font_24, t.unread ? MINE : MUTED);
        lv_obj_align(w, LV_ALIGN_RIGHT_MID, 0, 0);
        std::string last = t.last_text.empty() ? "No messages yet" : one_line(t.last_text, 60);
        if (t.unread) last = std::to_string(t.unread) + " new · " + last;
        lv_obj_t* l = label(row, last, &t5_font_24, t.unread ? TEXT : MUTED);
        lv_obj_set_width(l, LV_PCT(100));
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
        std::string peer = t.peer;
        on_click(row, [peer] { show_chat(peer); });
    }
    button(c, LV_SYMBOL_IMAGE "  Show my code", CARD2, [] { show_my_code(); });
    show_screen(s);
    on_list = true;
}

// ---------------------------------------------------------------- chat

struct ChatDraft {
    std::string peer, text;
    bool keyboard = false;
};
static ChatDraft draft;

static void bubble(lv_obj_t* list, const DmMessage& m) {
    lv_obj_t* row = lv_obj_create(list);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(row, 0, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, m.mine ? LV_FLEX_ALIGN_END : LV_FLEX_ALIGN_START,
                          m.mine ? LV_FLEX_ALIGN_END : LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(row, 4, 0);

    lv_obj_t* b = lv_obj_create(row);
    lv_obj_set_size(b, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_max_width(b, 520, 0);
    lv_obj_set_style_bg_color(b, m.mine ? MINE : CARD2, 0);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_radius(b, 26, 0);
    lv_obj_set_style_pad_hor(b, 24, 0);
    lv_obj_set_style_pad_ver(b, 16, 0);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t* t = label(b, m.text, &t5_font_28, TEXT);
    lv_label_set_long_mode(t, LV_LABEL_LONG_WRAP);
    // Short messages hug their text; long ones wrap at the bubble's width.
    lv_point_t sz;
    lv_text_get_size(&sz, m.text.c_str(), &t5_font_28, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    lv_obj_set_width(t, sz.x > 472 ? 472 : LV_SIZE_CONTENT);

    std::string meta = when(m.at);
    if (m.mine && m.state == 0) meta = "Sending…";
    if (m.mine && m.state == 2) meta = "Not sent";
    label(row, meta, &t5_font_24, m.mine && m.state == 2 ? BAD : MUTED);
}

static void send_draft(lv_obj_t* ta) {
    std::string text = lv_textarea_get_text(ta);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\n')) text.pop_back();
    if (text.empty()) return;
    std::string peer = open_peer;
    lv_textarea_set_text(ta, "");
    draft.text.clear();
    // Runs on its own; the chat redraws through on_change as it goes.
    std::thread([peer, text] {
        std::string err;
        if (!M->send(peer, text, err)) {
            T5LOG("dm", "send failed: %s", err.c_str());
            ui_post([err] { toast(err); });
        }
    }).detach();
}

static void show_chat(const std::string peer_in) {
    const std::string peer = peer_in;
    if (draft.peer != peer) draft = ChatDraft{peer, "", false};
    lv_obj_t* s = screen();
    lv_obj_t* h = header(s, "", [] { show_list(); });
    lv_obj_t* title = label(h, one_line(M->name_of(peer), 24), &t5_font_32, TEXT);
    lv_obj_center(title);
    lv_obj_t* del = lv_button_create(h);
    lv_obj_set_size(del, 96, 72);
    lv_obj_align(del, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_style_bg_opa(del, LV_OPA_TRANSP, 0);
    lv_obj_set_style_shadow_width(del, 0, 0);
    lv_obj_center(label(del, LV_SYMBOL_TRASH, &lv_font_montserrat_28, MUTED));
    on_click(del, [peer] {
        lv_obj_t* s2 = screen();
        header(s2, "Delete chat", [peer] { show_chat(peer); });
        lv_obj_t* c2 = content(s2);
        wrap_label(c2, "Delete this chat from the Tab5? It stays in the other person's app.", &t5_font_28, TEXT);
        button(c2, "Delete", BAD, [peer] {
            M->forget(peer);
            show_list();
        });
        button(c2, "Keep", CARD2, [peer] { show_chat(peer); });
        show_screen(s2);
    });

    // Messages, then the typing bar; the keyboard pushes both up.
    const int kBar = 120, kKb = 440;
    lv_obj_t* list = lv_obj_create(s);
    lv_obj_set_size(list, LV_PCT(100), 1280 - 110 - kBar);
    lv_obj_align(list, LV_ALIGN_TOP_MID, 0, 110);
    lv_obj_set_style_bg_opa(list, 0, 0);
    lv_obj_set_style_border_width(list, 0, 0);
    lv_obj_set_style_pad_hor(list, 28, 0);
    lv_obj_set_style_pad_row(list, 14, 0);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);

    auto msgs = M->messages(peer);
    if (msgs.empty()) {
        lv_obj_t* l = wrap_label(list,
                                 "Messages are end-to-end encrypted (NIP-17). Relays can't see who you are "
                                 "talking to or what you say.",
                                 &t5_font_24, MUTED);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    }
    size_t from = msgs.size() > 60 ? msgs.size() - 60 : 0;  // keep the screen light
    for (size_t i = from; i < msgs.size(); i++) bubble(list, msgs[i]);
    lv_obj_update_layout(list);
    lv_obj_scroll_to_y(list, LV_COORD_MAX, LV_ANIM_OFF);

    lv_obj_t* bar = lv_obj_create(s);
    lv_obj_set_size(bar, LV_PCT(100), kBar);
    lv_obj_align(bar, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(bar, CARD, 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_radius(bar, 0, 0);
    lv_obj_set_style_pad_all(bar, 14, 0);
    lv_obj_set_style_pad_column(bar, 14, 0);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* ta = lv_textarea_create(bar);
    lv_obj_set_height(ta, 92);
    lv_obj_set_flex_grow(ta, 1);
    lv_textarea_set_one_line(ta, true);
    lv_textarea_set_max_length(ta, 2000);
    lv_textarea_set_placeholder_text(ta, "Message");
    lv_textarea_set_text(ta, draft.text.c_str());
    lv_obj_set_style_text_font(ta, &t5_font_28, 0);
    lv_obj_set_style_bg_color(ta, CARD2, 0);
    lv_obj_set_style_text_color(ta, TEXT, 0);
    lv_obj_set_style_border_width(ta, 0, 0);
    lv_obj_set_style_radius(ta, 46, 0);
    lv_obj_set_style_pad_hor(ta, 28, 0);
    lv_obj_set_style_pad_top(ta, 26, 0);
    lv_obj_add_event_cb(
        ta, [](lv_event_t* e) { draft.text = lv_textarea_get_text(lv_event_get_target_obj(e)); },
        LV_EVENT_VALUE_CHANGED, nullptr);
    // Enter on a real keyboard (simulator) sends too.
    lv_obj_add_event_cb(
        ta, [](lv_event_t* e) { send_draft(lv_event_get_target_obj(e)); }, LV_EVENT_READY, nullptr);

    lv_obj_t* send = lv_button_create(bar);
    lv_obj_set_size(send, 92, 92);
    lv_obj_set_style_radius(send, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(send, MINE, 0);
    lv_obj_set_style_shadow_width(send, 0, 0);
    lv_obj_center(label(send, LV_SYMBOL_UP, &lv_font_montserrat_32, TEXT));
    on_click(send, [ta] { send_draft(ta); });

    lv_obj_t* kb = lv_keyboard_create(s);
    lv_keyboard_set_textarea(kb, ta);
    lv_obj_set_size(kb, LV_PCT(100), kKb);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_add_flag(kb, LV_OBJ_FLAG_HIDDEN);
    struct Parts {
        lv_obj_t *list, *bar, *kb;
    };
    auto* parts = new Parts{list, bar, kb};
    lv_obj_add_event_cb(
        s, [](lv_event_t* e) { delete static_cast<Parts*>(lv_event_get_user_data(e)); }, LV_EVENT_DELETE, parts);
    auto set_kb = [](Parts* p, bool on) {
        draft.keyboard = on;
        if (on == !lv_obj_has_flag(p->kb, LV_OBJ_FLAG_HIDDEN)) return;
        if (on)
            lv_obj_remove_flag(p->kb, LV_OBJ_FLAG_HIDDEN);
        else
            lv_obj_add_flag(p->kb, LV_OBJ_FLAG_HIDDEN);
        lv_obj_align(p->bar, LV_ALIGN_BOTTOM_MID, 0, on ? -kKb : 0);
        lv_obj_set_height(p->list, 1280 - 110 - kBar - (on ? kKb : 0));
        lv_obj_update_layout(p->list);
        lv_obj_scroll_to_y(p->list, LV_COORD_MAX, LV_ANIM_OFF);
    };
    static decltype(set_kb) set_kb_s = set_kb;
    lv_obj_add_event_cb(
        ta, [](lv_event_t* e) { set_kb_s(static_cast<Parts*>(lv_event_get_user_data(e)), true); },
        LV_EVENT_FOCUSED, parts);
    // The keyboard's tick sends; its close key hides it.
    lv_obj_add_event_cb(
        kb,
        [](lv_event_t* e) {
            auto* p = static_cast<Parts*>(lv_event_get_user_data(e));
            if (lv_event_get_code(e) == LV_EVENT_READY) send_draft(lv_keyboard_get_textarea(p->kb));
            if (lv_event_get_code(e) == LV_EVENT_CANCEL) set_kb_s(p, false);
        },
        LV_EVENT_ALL, parts);
    if (draft.keyboard) {
        lv_obj_add_state(ta, LV_STATE_FOCUSED);
        set_kb(parts, true);
    }

    show_screen(s);
    open_peer = peer;
    M->mark_read(peer);
    last_unread = M->unread_total();
}

// ---------------------------------------------------------------- entry

void dm_attach(Messenger& m) {
    M = &m;
    m.on_change = [] { changed(); };
}

void dm_show(Messenger& m) {
    dm_attach(m);
    if (!m.is_open()) {
        toast("Unlock first");
        return;
    }
    show_list();
}

}  // namespace t5
