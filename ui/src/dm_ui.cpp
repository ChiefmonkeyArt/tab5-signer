// Private messages screens: conversations, one chat, new chat by scanning an
// npub QR, group chats (NIP-17), and our own QR. Network work runs on worker
// threads.
#include "dm_ui.h"

#include <algorithm>
#include <ctime>
#include <memory>
#include <thread>

#include "t5/keys.h"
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
static std::function<void(const std::string&)> caller;

static const lv_color_t MINE = lv_color_hex(0x0A84FF);

static void show_list();
static void show_chat(const std::string peer);
static void show_new_group();
static void show_group_info(const std::string id);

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
                    toast((t.group ? "Message in " : "Message from ") + t.name);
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

// ---------------------------------------------------------------- text entry

// One line of text with the keyboard up: a name, or a pasted npub.
static void show_text_entry(const std::string& title, const std::string& hint, const std::string& initial,
                            const std::string& placeholder, std::function<void(const std::string&)> done,
                            std::function<void()> back) {
    lv_obj_t* s = screen();
    header(s, title.c_str(), back);
    lv_obj_t* c = content(s);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLL_ON_FOCUS);
    if (!hint.empty()) wrap_label(c, hint, &t5_font_24, MUTED);
    lv_obj_t* ta = lv_textarea_create(c);
    lv_obj_set_size(ta, LV_PCT(100), 96);
    lv_textarea_set_one_line(ta, true);
    lv_textarea_set_max_length(ta, 200);
    lv_textarea_set_placeholder_text(ta, placeholder.c_str());
    lv_textarea_set_text(ta, initial.c_str());
    lv_obj_set_style_text_font(ta, &t5_font_28, 0);
    lv_obj_set_style_bg_color(ta, CARD2, 0);
    lv_obj_set_style_text_color(ta, TEXT, 0);
    lv_obj_set_style_border_width(ta, 0, 0);
    lv_obj_set_style_radius(ta, 24, 0);
    lv_obj_set_style_pad_hor(ta, 24, 0);
    lv_obj_set_style_pad_top(ta, 28, 0);
    lv_obj_add_state(ta, LV_STATE_FOCUSED);
    auto fire = std::make_shared<std::function<void(const std::string&)>>(done);
    button(c, "Done", ACCENT, [ta, fire] { (*fire)(lv_textarea_get_text(ta)); });
    lv_obj_t* kb = lv_keyboard_create(s);
    lv_keyboard_set_textarea(kb, ta);
    lv_obj_set_size(kb, LV_PCT(100), 440);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    auto* f = new std::shared_ptr<std::function<void(const std::string&)>>(fire);
    lv_obj_add_event_cb(
        s, [](lv_event_t* e) { delete static_cast<decltype(f)>(lv_event_get_user_data(e)); }, LV_EVENT_DELETE, f);
    auto ready = [](lv_event_t* e) {
        auto* fp = static_cast<decltype(f)>(lv_event_get_user_data(e));
        lv_obj_t* t = lv_event_get_target_obj(e);
        if (lv_obj_check_type(t, &lv_keyboard_class)) t = lv_keyboard_get_textarea(t);
        std::string v = lv_textarea_get_text(t);
        ui_post([fp2 = *fp, v] { (*fp2)(v); });  // not while LVGL is inside this widget
    };
    lv_obj_add_event_cb(ta, ready, LV_EVENT_READY, f);
    lv_obj_add_event_cb(kb, ready, LV_EVENT_READY, f);
    show_screen(s);
}

static std::string trim(std::string s) {
    while (!s.empty() && isspace(uint8_t(s.back()))) s.pop_back();
    while (!s.empty() && isspace(uint8_t(s.front()))) s.erase(0, 1);
    return s;
}

// ---------------------------------------------------------------- new group

struct GroupDraft {
    std::string name;
    std::vector<std::string> picks;  // hex
};
static GroupDraft gdraft;

static std::string who(const std::string& hex) {
    std::string n = M->name_of(hex);
    return n;
}

static void add_pick(const std::string& code) {
    Key32 k;
    std::string s = trim(code);
    if (s.rfind("nostr:", 0) == 0) s = s.substr(6);
    if (!parse_pubkey(s, k) || !xonly_valid(k)) {
        toast("Not a Nostr public key (npub)");
        return;
    }
    std::string hex = to_hex(k.data(), 32);
    Key32 me = services()->signer->user_pubkey();
    if (hex == to_hex(me.data(), 32)) {
        toast("You're in it already");
        return;
    }
    if (std::find(gdraft.picks.begin(), gdraft.picks.end(), hex) != gdraft.picks.end()) return;
    if (gdraft.picks.size() >= kMaxGroupMembers) {
        toast("Up to " + std::to_string(kMaxGroupMembers) + " people per group");
        return;
    }
    gdraft.picks.push_back(hex);
}

static void scan_into_group() {
    UiServices* S = services();
    lv_obj_t* s = screen();
    header(s, "Add by QR", [S] {
        if (S->scan_stop) S->scan_stop();
        show_new_group();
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
            add_pick(code);
            show_new_group();
        });
}

static lv_obj_t* check_row(lv_obj_t* c, const std::string& text, bool on) {
    lv_obj_t* row = card(c);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 20, 0);
    lv_obj_t* box = lv_obj_create(row);
    lv_obj_set_size(box, 52, 52);
    lv_obj_set_style_radius(box, 14, 0);
    lv_obj_set_style_border_width(box, on ? 0 : 3, 0);
    lv_obj_set_style_border_color(box, MUTED, 0);
    lv_obj_set_style_bg_color(box, on ? MINE : CARD, 0);
    lv_obj_set_style_pad_all(box, 0, 0);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_CLICKABLE);
    if (on) lv_obj_center(label(box, LV_SYMBOL_OK, &lv_font_montserrat_28, TEXT));
    lv_obj_t* l = label(row, one_line(text, 28), &t5_font_28, TEXT);
    lv_obj_set_flex_grow(l, 1);
    return row;
}

static void show_new_group() {
    lv_obj_t* s = screen();
    header(s, "New group", [] {
        gdraft = GroupDraft{};
        show_list();
    });
    lv_obj_t* c = content(s);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLL_ON_FOCUS);
    lv_obj_set_style_pad_row(c, 14, 0);

    lv_obj_t* nk = card(c);
    lv_obj_add_flag(nk, LV_OBJ_FLAG_CLICKABLE);
    label(nk, "Name", &t5_font_24, MUTED);
    label(nk, gdraft.name.empty() ? "Tap to name it (optional)" : one_line(gdraft.name, 30), &t5_font_32,
          gdraft.name.empty() ? MUTED : TEXT);
    on_click(nk, [] {
        show_text_entry(
            "Group name", "Everyone in the group sees this name.", gdraft.name, "e.g. Night market",
            [](const std::string& v) {
                gdraft.name = trim(v).substr(0, 64);
                show_new_group();
            },
            [] { show_new_group(); });
    });

    button(c, LV_SYMBOL_IMAGE "  Add by QR", CARD2, [] { scan_into_group(); });
    button(c, LV_SYMBOL_EDIT "  Add by npub", CARD2, [] {
        show_text_entry(
            "Add by npub", "Paste or type their npub.", "", "npub1...",
            [](const std::string& v) {
                add_pick(v);
                show_new_group();
            },
            [] { show_new_group(); });
    });
    label(c, "People (" + std::to_string(gdraft.picks.size()) + ")", &t5_font_28, MUTED);
    // Picked people first, then everyone you already chat with.
    std::vector<std::string> rows = gdraft.picks;
    Key32 mek = services()->signer->user_pubkey();
    std::string me = to_hex(mek.data(), 32);
    for (auto& t : M->threads())
        if (!t.group && t.peer != me && std::find(rows.begin(), rows.end(), t.peer) == rows.end())
            rows.push_back(t.peer);
    for (auto& hex : rows) {
        bool on = std::find(gdraft.picks.begin(), gdraft.picks.end(), hex) != gdraft.picks.end();
        lv_obj_t* r = check_row(c, who(hex), on);
        on_click(r, [hex] {
            auto it = std::find(gdraft.picks.begin(), gdraft.picks.end(), hex);
            if (it != gdraft.picks.end())
                gdraft.picks.erase(it);
            else
                add_pick(npub_encode([&] {
                    Key32 k;
                    from_hex32(hex, k);
                    return k;
                }()));
            show_new_group();
        });
    }
    bool ready = gdraft.picks.size() >= 2;
    if (!ready) wrap_label(c, "Pick at least two people.", &t5_font_24, MUTED);
    lv_obj_t* go = button(c, "Create group", ACCENT, [] {
        std::vector<std::string> who;
        for (auto& h : gdraft.picks) {
            Key32 k;
            if (from_hex32(h, k)) who.push_back(npub_encode(k));
        }
        std::string id, err;
        if (!M->create_group(who, gdraft.name, id, err)) {
            toast(err);
            return;
        }
        gdraft = GroupDraft{};
        show_chat(id);
    });
    if (!ready) lv_obj_add_state(go, LV_STATE_DISABLED);
    show_screen(s);
}

// ---------------------------------------------------------------- group info

static void show_group_info(const std::string id) {
    lv_obj_t* s = screen();
    header(s, "Group", [id] { show_chat(id); });
    lv_obj_t* c = content(s);
    lv_obj_set_style_pad_row(c, 14, 0);
    lv_obj_t* nk = card(c);
    label(nk, "Name", &t5_font_24, MUTED);
    wrap_label(nk, M->name_of(id), &t5_font_32, TEXT);
    lv_obj_t* rn = button(nk, LV_SYMBOL_EDIT "  Rename", CARD2, nullptr);
    on_click(rn, [id] {
        show_text_entry(
            "Rename group", "Sends the new name to everyone in the group.", "", M->name_of(id),
            [id](const std::string& v) {
                std::string name = trim(v);
                if (name.empty()) {
                    show_group_info(id);
                    return;
                }
                show_chat(id);
                std::thread([id, name] {
                    std::string err;
                    bool ok = M->rename_group(id, name, err);
                    if (!ok || !err.empty()) ui_post([err] { toast(err); });
                }).detach();
            },
            [id] { show_group_info(id); });
    });
    auto mem = M->members(id);
    label(c, std::to_string(mem.size() + 1) + " people", &t5_font_28, MUTED);
    lv_obj_t* mk = card(c);
    lv_obj_set_style_pad_row(mk, 10, 0);
    label(mk, "You", &t5_font_28, TEXT);
    for (auto& m : mem) label(mk, one_line(who(m), 32), &t5_font_28, TEXT);
    wrap_label(c,
               "Everyone gets their own encrypted copy (NIP-17), so relays can't see who is in the group. To "
               "change who's in it, start a new group.",
               &t5_font_24, MUTED);
    button(c, LV_SYMBOL_TRASH "  Delete chat", BAD, [id] {
        lv_obj_t* s2 = screen();
        header(s2, "Delete chat", [id] { show_group_info(id); });
        lv_obj_t* c2 = content(s2);
        wrap_label(c2, "Delete this group chat from the Tab5? It stays in everyone else's apps.", &t5_font_28,
                   TEXT);
        button(c2, "Delete", BAD, [id] {
            M->forget(id);
            show_list();
        });
        button(c2, "Keep", CARD2, [id] { show_group_info(id); });
        show_screen(s2);
    });
    show_screen(s);
}

// ---------------------------------------------------------------- new

static void show_new_menu() {
    lv_obj_t* s = screen();
    header(s, "New", [] { show_list(); });
    lv_obj_t* c = content(s);
    lv_obj_set_style_pad_row(c, 16, 0);
    lv_obj_t* a = card(c);
    lv_obj_add_flag(a, LV_OBJ_FLAG_CLICKABLE);
    label(a, LV_SYMBOL_IMAGE "  Chat", &t5_font_32, TEXT);
    wrap_label(a, "Scan one person's Nostr QR code.", &t5_font_24, MUTED);
    on_click(a, [] { show_new_chat(); });
    lv_obj_t* g = card(c);
    lv_obj_add_flag(g, LV_OBJ_FLAG_CLICKABLE);
    label(g, LV_SYMBOL_LIST "  Group", &t5_font_32, TEXT);
    wrap_label(g, "Up to " + std::to_string(kMaxGroupMembers + 1) + " people. Works with 0xchat and other NIP-17 apps.",
               &t5_font_24, MUTED);
    on_click(g, [] {
        gdraft = GroupDraft{};
        show_new_group();
    });
    show_screen(s);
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
    on_click(add, [] { show_new_menu(); });

    lv_obj_t* c = content(s);
    lv_obj_set_style_pad_row(c, 16, 0);
    if (!M->relays_published()) publish_card(c);

    auto threads = M->threads();
    if (threads.empty()) {
        lv_obj_t* k = card(c);
        wrap_label(k, "No messages yet. Tap + to scan someone's Nostr QR code or start a group, or show yours.",
                   &t5_font_28, MUTED);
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
        std::string nm = t.group ? std::string(LV_SYMBOL_LIST "  ") + one_line(t.name, 26) : one_line(t.name, 30);
        lv_obj_t* n = label(top, nm, &t5_font_32, TEXT);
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

static void bubble(lv_obj_t* list, const DmMessage& m, bool show_from) {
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
    if (show_from) {
        lv_obj_t* f = label(row, one_line(who(m.from), 28), &t5_font_24, ACCENT);
        lv_obj_set_style_pad_left(f, 16, 0);
    }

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
    lv_text_get_size(&sz, tidy_text(m.text).c_str(), &t5_font_28, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    lv_obj_set_width(t, sz.x > 472 ? 472 : LV_SIZE_CONTENT);

    std::string meta = when(m.at);
    if (m.mine && m.fips) meta += "  ·  via FIPS";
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
        bool ok = M->send(peer, text, err);
        if (!ok || !err.empty()) {  // in a group, err names anyone it missed
            T5LOG("dm", "send: %s", err.c_str());
            ui_post([err] { toast(err); });
        }
    }).detach();
}

static void show_chat(const std::string peer_in) {
    const std::string peer = peer_in;
    if (draft.peer != peer) draft = ChatDraft{peer, "", false};
    lv_obj_t* s = screen();
    lv_obj_t* h = header(s, "", [] { show_list(); });
    const bool group = is_group_id(peer);
    lv_obj_t* title = label(h, one_line(M->name_of(peer), group ? 20 : (caller ? 16 : 24)), &t5_font_32, TEXT);
    lv_obj_center(title);
    if (group) {
        lv_obj_set_y(title, -14);
        lv_obj_t* sub = label(h, std::to_string(M->members(peer).size() + 1) + " people", &t5_font_24, MUTED);
        lv_obj_align(sub, LV_ALIGN_CENTER, 0, 22);
    }
    lv_obj_t* del = lv_button_create(h);
    lv_obj_set_size(del, 96, 72);
    lv_obj_align(del, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_style_bg_opa(del, LV_OPA_TRANSP, 0);
    lv_obj_set_style_shadow_width(del, 0, 0);
    lv_obj_center(label(del, group ? LV_SYMBOL_SETTINGS : LV_SYMBOL_TRASH, &lv_font_montserrat_28, MUTED));
    if (!group && caller) {
        lv_obj_t* ph = lv_button_create(h);
        lv_obj_set_size(ph, 96, 72);
        lv_obj_align(ph, LV_ALIGN_RIGHT_MID, -100, 0);
        lv_obj_set_style_bg_opa(ph, LV_OPA_TRANSP, 0);
        lv_obj_set_style_shadow_width(ph, 0, 0);
        lv_obj_center(label(ph, LV_SYMBOL_CALL, &lv_font_montserrat_28, GOOD));
        on_click(ph, [peer] { caller(peer); });
    }
    on_click(del, [peer, group] {
        if (group) {
            show_group_info(peer);
            return;
        }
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
    for (size_t i = from; i < msgs.size(); i++) {
        // In groups, name whoever starts a run of messages.
        bool show_from = group && !msgs[i].mine && (i == from || msgs[i - 1].from != msgs[i].from);
        bubble(list, msgs[i], show_from);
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
        // Keep keys flowing to the box after a redraw (laptop keyboard in the simulator).
        if (lv_obj_get_group(ta)) lv_group_focus_obj(ta);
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

void dm_set_caller(std::function<void(const std::string&)> call) { caller = std::move(call); }

void dm_open_chat(const std::string& peer) {
    if (M && M->is_open()) show_chat(peer);
    else go_home();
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
