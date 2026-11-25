// Torii Teams rooms (stage 14): rooms list, room chat with replies and
// reactions, room info, joining by QR, and the team setup.
#include "teams_ui.h"

#include <algorithm>
#include <ctime>
#include <memory>
#include <thread>

#include "t5/nip19.h"
#include "t5/platform.h"
#include "t5ui.h"

namespace t5 {
using namespace ui;

static Teams* T = nullptr;
static uint32_t gen = 0;
static std::string open_gid;  // room on screen, or ""
static bool on_list = false, sheet_open = false;
static size_t asked_at = SIZE_MAX;  // rooms count when we asked to join; SIZE_MAX = not waiting
static int last_unread = 0;
static bool from_settings = false;

static const lv_color_t TORII = lv_color_hex(0xC0392B);
static const lv_color_t MINE = lv_color_hex(0x9B2C22);
// Torii Teams' quick reactions.
static const char* kQuick[] = {"\xF0\x9F\x91\x8D", "\xE2\x9D\xA4\xEF\xB8\x8F", "\xF0\x9F\x98\x82",
                               "\xF0\x9F\x98\xAE", "\xF0\x9F\x8E\x89", "\xF0\x9F\x94\xA5"};

static void show_list();
static void show_room(const std::string gid);
static void show_setup();

static void show_screen(lv_obj_t* s) {
    uintptr_t g = ++gen;
    open_gid.clear();
    on_list = false;
    sheet_open = false;
    if (T) T->set_active(false);
    lv_obj_add_event_cb(
        s,
        [](lv_event_t* e) {
            if (uintptr_t(lv_event_get_user_data(e)) != gen) return;
            open_gid.clear();
            on_list = false;
            if (T) T->set_active(false);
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
    while (cut > 0 && (uint8_t(s[cut]) & 0xC0) == 0x80) cut--;
    return s.substr(0, cut) + "\xE2\x80\xA6";
}

static std::string who(const std::string& hex) {
    if (T && hex == T->device_pubkey()) return "You";
    // Your own messages from Torii Teams on a computer or phone.
    if (services()->signer && hex == to_hex(services()->signer->user_pubkey())) return "You (Teams)";
    std::string owner, label;
    if (T && T->device_owner(hex, owner, label)) return who(owner) + "'s " + label;
    if (T && T->name_of) return T->name_of(hex);
    return hex.substr(0, 8);
}

static lv_obj_t* plain(lv_obj_t* p) {
    lv_obj_t* o = lv_obj_create(p);
    lv_obj_set_size(o, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(o, 0, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    return o;
}

static lv_obj_t* icon_button(lv_obj_t* h, const char* sym, lv_color_t c, int x) {
    lv_obj_t* b = lv_button_create(h);
    lv_obj_set_size(b, 96, 72);
    lv_obj_align(b, LV_ALIGN_RIGHT_MID, x, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_center(label(b, sym, &lv_font_montserrat_28, c));
    return b;
}

// Rooms and messages arrive on the worker; redraw whatever is showing.
static void changed() {
    ui_post([] {
        if (!T || !T->is_open()) return;
        int u = T->unread_total();
        if (!open_gid.empty()) {
            if (!sheet_open) {
                std::string g = open_gid;
                show_room(g);
            }
        } else if (on_list) {
            show_list();
        } else if (u > last_unread) {
            for (auto& r : T->rooms())
                if (r.unread) {
                    toast("Message in " + r.name);
                    break;
                }
        }
        last_unread = T->unread_total();
    });
}

// ---------------------------------------------------------------- setup

static void show_setup() {
    lv_obj_t* s = screen();
    header(s, "Torii Teams", [] {
        if (from_settings) open_settings();
        else go_home();
    });
    lv_obj_t* c = content(s);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLL_ON_FOCUS);
    wrap_label(c, "Join your team's rooms. Type the team's domain; the Tab5 finds its server there.", &t5_font_28,
               TEXT);
    lv_obj_t* ta = lv_textarea_create(c);
    lv_obj_set_size(ta, LV_PCT(100), 96);
    lv_textarea_set_one_line(ta, true);
    lv_textarea_set_max_length(ta, 200);
    lv_textarea_set_placeholder_text(ta, "chiefmonkey.art");
    lv_obj_set_style_text_color(ta, MUTED, LV_PART_TEXTAREA_PLACEHOLDER);
    std::string d = T->config().domain;
    lv_textarea_set_text(ta, d.c_str());
    lv_obj_set_style_text_font(ta, &t5_font_28, 0);
    lv_obj_set_style_bg_color(ta, CARD2, 0);
    lv_obj_set_style_text_color(ta, TEXT, 0);
    lv_obj_set_style_border_width(ta, 0, 0);
    lv_obj_set_style_radius(ta, 24, 0);
    lv_obj_set_style_pad_hor(ta, 24, 0);
    lv_obj_set_style_pad_top(ta, 28, 0);
    lv_obj_add_state(ta, LV_STATE_FOCUSED);
    lv_obj_t* note = wrap_label(c, "Looks up teams.<domain>/torii-node.json.", &t5_font_24, MUTED);
    auto go = [ta, note] {
        std::string dom = lv_textarea_get_text(ta);
        lv_label_set_text(note, "Looking\xE2\x80\xA6");
        auto cfg = std::make_shared<TeamsConfig>();
        auto err = std::make_shared<std::string>();
        auto ok = std::make_shared<bool>(false);
        bg([dom, cfg, err, ok] { *ok = Teams::lookup(dom, *cfg, *err); },
           [cfg, err, ok, note] {
               if (!*ok) {
                   lv_label_set_text(note, err->c_str());
                   lv_obj_set_style_text_color(note, BAD, 0);
                   return;
               }
               lv_obj_t* s2 = screen();
               header(s2, "Torii Teams", [] { show_setup(); });
               lv_obj_t* c2 = content(s2);
               lv_obj_t* k = card(c2);
               label(k, cfg->name.empty() ? cfg->domain : cfg->name, &t5_font_32, TEXT);
               wrap_label(k, "Server " + cfg->coordinator.substr(0, 12) + "\xE2\x80\xA6", &t5_font_24, MUTED);
               for (auto& r : cfg->relays) wrap_label(k, "Relay " + r, &t5_font_24, MUTED);
               wrap_label(c2,
                          "Rooms are end-to-end encrypted (MLS). The team's server only passes sealed messages "
                          "along; it can't read them.",
                          &t5_font_24, MUTED);
               TeamsConfig c = *cfg;
               button(c2, "Join this team", TORII, [c] {
                   std::string e;
                   if (!T->set_config(c, e)) {
                       toast(e);
                       return;
                   }
                   show_list();
               });
               show_screen(s2);
           });
    };
    button(c, "Connect", TORII, go);
    lv_obj_t* kb = lv_keyboard_create(s);
    lv_keyboard_set_textarea(kb, ta);
    lv_obj_set_size(kb, LV_PCT(100), 440);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    auto* fp = new std::function<void()>(go);
    lv_obj_add_event_cb(
        s, [](lv_event_t* e) { delete static_cast<std::function<void()>*>(lv_event_get_user_data(e)); },
        LV_EVENT_DELETE, fp);
    lv_obj_add_event_cb(
        kb,
        [](lv_event_t* e) {
            auto* f = static_cast<std::function<void()>*>(lv_event_get_user_data(e));
            ui_post([g = *f] { g(); });
        },
        LV_EVENT_READY, fp);
    show_screen(s);
}

// ---------------------------------------------------------------- my code / scan

static void show_my_code() {
    lv_obj_t* s = screen();
    header(s, "Add this Tab5", [] { show_list(); });
    lv_obj_t* c = content(s);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    // The Tab5's own room key, not your npub (Torii Teams ADR 0025).
    Key32 dk;
    std::string npub = T && from_hex32(T->device_pubkey(), dk) ? npub_encode(dk) : "";
    if (npub.empty()) {
        wrap_label(c, "Teams is still starting. Try again in a moment.", &t5_font_28, TEXT);
        show_screen(s);
        return;
    }
    qr(c, npub, 520);
    lv_obj_t* l = wrap_label(c, npub, &t5_font_24, MUTED);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    wrap_label(c,
               "In Torii Teams, open a room, choose Add people and scan or paste this code. It is this Tab5's "
               "own key, so the room shows it as your Tab5. The room shows up here a few seconds later.",
               &t5_font_28, TEXT);
    show_screen(s);
}

static void show_scan() {
    UiServices* S = services();
    lv_obj_t* s = screen();
    header(s, "Scan a room code", [S] {
        if (S->scan_stop) S->scan_stop();
        show_list();
    });
    lv_obj_t* c = content(s);
    wrap_label(c, "Scan a room's QR code from Torii Teams (Share room).", &t5_font_28, TEXT);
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
            RoomLink rl;
            if (!parse_room_link(code, rl)) {
                toast("That isn't a Torii Teams room code");
                show_list();
                return;
            }
            toast("Asking to join\xE2\x80\xA6");
            auto err = std::make_shared<std::string>();
            auto ok = std::make_shared<bool>(false);
            std::string link = code;
            bg([link, err, ok] { *ok = T->request_join(link, *err); },
               [err, ok] {
                   toast(*ok ? "Asked to join. A room admin accepts it in Torii Teams." : *err);
                   if (*ok) asked_at = T->rooms().size();
                   show_list();
               });
        });
}

// ---------------------------------------------------------------- rooms list

static void show_list() {
    lv_obj_t* s = screen();
    lv_obj_t* h = header(s, "Teams", [] { go_home(); });
    lv_obj_t* gear = icon_button(h, LV_SYMBOL_SETTINGS, MUTED, 0);
    on_click(gear, [] {
        from_settings = false;
        teams_settings_show(*T);
    });

    lv_obj_t* c = content(s);
    lv_obj_set_style_pad_row(c, 16, 0);
    std::string st = T->status();
    bool good = st.rfind("Connected", 0) == 0;
    lv_obj_t* sl = label(c, std::string(good ? LV_SYMBOL_OK "  " : LV_SYMBOL_REFRESH "  ") + st, &t5_font_24,
                         good ? GOOD : MUTED);
    lv_obj_set_width(sl, LV_PCT(100));
    lv_label_set_long_mode(sl, LV_LABEL_LONG_DOT);

    auto rooms = T->rooms();
    if (rooms.empty()) {
        lv_obj_t* k = card(c);
        wrap_label(k, "No rooms yet", &t5_font_32, TEXT);
        wrap_label(k,
                   "Ask a room admin in Torii Teams to add this Tab5, or scan a room's code and ask to join.",
                   &t5_font_28, MUTED);
    }
    for (auto& r : rooms) {
        lv_obj_t* row = card(c);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_pad_row(row, 6, 0);
        lv_obj_t* top = plain(row);
        lv_obj_t* n = label(top, "# " + one_line(r.name, 26), &t5_font_32, r.removed ? MUTED : TEXT);
        lv_obj_align(n, LV_ALIGN_LEFT_MID, 0, 0);
        lv_obj_t* w = label(top, when(r.last_at), &t5_font_24, r.unread ? TORII : MUTED);
        lv_obj_align(w, LV_ALIGN_RIGHT_MID, 0, 0);
        std::string last = r.removed ? "Removed from this room"
                                     : r.last_text.empty() ? std::to_string(r.members.size()) + " members"
                                                           : one_line(r.last_text, 60);
        if (r.unread) last = std::to_string(r.unread) + " new \xC2\xB7 " + last;
        lv_obj_t* l = label(row, one_line(last, 44), &t5_font_24, r.unread ? TEXT : MUTED);
        lv_obj_set_width(l, LV_PCT(100));
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
        std::string g = r.gid;
        on_click(row, [g] { show_room(g); });
    }
    if (asked_at != SIZE_MAX && rooms.size() > asked_at) asked_at = SIZE_MAX;
    if (asked_at != SIZE_MAX)
        wrap_label(c, LV_SYMBOL_REFRESH "  Asked to join a room. It shows up here once an admin accepts.", &t5_font_24,
                   MUTED);
    button(c, LV_SYMBOL_IMAGE "  Scan a room code", CARD2, [] { show_scan(); });
    button(c, LV_SYMBOL_PLUS "  Add this Tab5 from Teams", CARD2, [] { show_my_code(); });
    show_screen(s);
    on_list = true;
    T->set_active(true);  // poll every few seconds while the list is open
}

// ---------------------------------------------------------------- room info

static void show_room_info(const std::string gid) {
    TeamRoom room;
    for (auto& r : T->rooms())
        if (r.gid == gid) room = r;
    lv_obj_t* s = screen();
    header(s, "Room", [gid] { show_room(gid); });
    lv_obj_t* c = content(s);
    lv_obj_t* k = card(c);
    wrap_label(k, "# " + room.name, &t5_font_32, TEXT);
    if (!room.description.empty()) wrap_label(k, room.description, &t5_font_24, MUTED);
    wrap_label(k, "End-to-end encrypted with MLS", &t5_font_24, GOOD);
    label(c, std::to_string(room.members.size()) + " members", &t5_font_24, MUTED);
    lv_obj_t* m = card(c);
    lv_obj_set_style_pad_row(m, 12, 0);
    std::string me = T ? T->device_pubkey() : "";
    for (auto& p : room.members) {
        lv_obj_t* row = plain(m);
        lv_obj_t* n = label(row, one_line(p == me ? "This Tab5" : who(p), 30), &t5_font_28, TEXT);
        lv_obj_align(n, LV_ALIGN_LEFT_MID, 0, 0);
        bool admin = std::find(room.admins.begin(), room.admins.end(), p) != room.admins.end();
        if (admin) lv_obj_align(label(row, "admin", &t5_font_24, TORII), LV_ALIGN_RIGHT_MID, 0, 0);
    }
    wrap_label(c,
               room.removed ? "An admin removed this Tab5. You can still read what's here."
                            : "To leave, ask an admin to remove this Tab5 in Torii Teams.",
               &t5_font_24, MUTED);
    button(c, "Forget this room", BAD, [gid] {
        lv_obj_t* s2 = screen();
        header(s2, "Forget room", [gid] { show_room_info(gid); });
        lv_obj_t* c2 = content(s2);
        wrap_label(c2, "Delete this room and its messages from the Tab5? It stays in Torii Teams.", &t5_font_28,
                   TEXT);
        button(c2, "Forget", BAD, [gid] {
            T->forget(gid);
            show_list();
        });
        button(c2, "Keep", CARD2, [gid] { show_room_info(gid); });
        show_screen(s2);
    });
    show_screen(s);
}

// ---------------------------------------------------------------- room chat

struct RoomDraft {
    std::string gid, text, reply_to, reply_label;
    bool keyboard = false;
};
static RoomDraft draft;

static void open_sheet(lv_obj_t* scr, const TeamMessage& m);

static void bubble(lv_obj_t* list, lv_obj_t* scr, const TeamMessage& m, const std::vector<TeamMessage>& all,
                   bool show_from) {
    if (m.kind == 0) {  // joins, leaves
        lv_obj_t* l = wrap_label(list, m.text, &t5_font_24, MUTED);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        return;
    }
    lv_obj_t* row = plain(list);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, m.mine ? LV_FLEX_ALIGN_END : LV_FLEX_ALIGN_START,
                          m.mine ? LV_FLEX_ALIGN_END : LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(row, 4, 0);
    if (show_from) {
        lv_obj_t* f = label(row, one_line(who(m.from), 28), &t5_font_24, TORII);
        lv_obj_set_style_pad_left(f, 16, 0);
    }
    lv_obj_t* b = lv_obj_create(row);
    lv_obj_set_size(b, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_max_width(b, 560, 0);
    lv_obj_set_style_bg_color(b, m.mine ? MINE : CARD2, 0);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_radius(b, 26, 0);
    lv_obj_set_style_pad_hor(b, 24, 0);
    lv_obj_set_style_pad_ver(b, 16, 0);
    lv_obj_set_style_pad_row(b, 8, 0);
    lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    if (!m.reply_to.empty()) {
        std::string q = "Earlier message";
        for (auto& o : all)
            if (o.id == m.reply_to) q = who(o.from) + ": " + (o.deleted ? "deleted" : o.text);
        lv_obj_t* qb = lv_obj_create(b);
        lv_obj_set_size(qb, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_style_max_width(qb, 512, 0);
        lv_obj_set_style_bg_color(qb, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(qb, LV_OPA_30, 0);
        lv_obj_set_style_border_side(qb, LV_BORDER_SIDE_LEFT, 0);
        lv_obj_set_style_border_width(qb, 4, 0);
        lv_obj_set_style_border_color(qb, TORII, 0);
        lv_obj_set_style_radius(qb, 10, 0);
        lv_obj_set_style_pad_all(qb, 10, 0);
        lv_obj_remove_flag(qb, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(qb, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t* ql = label(qb, one_line(q, 34), &t5_font_24, MUTED);
        lv_label_set_long_mode(ql, LV_LABEL_LONG_DOT);
    }
    std::string text = m.deleted ? "Message deleted" : m.text;
    lv_obj_t* t = label(b, text, &t5_font_28, m.deleted ? MUTED : TEXT);
    lv_label_set_long_mode(t, LV_LABEL_LONG_WRAP);
    lv_point_t sz;
    lv_text_get_size(&sz, tidy_text(text).c_str(), &t5_font_28, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    lv_obj_set_width(t, sz.x > 512 ? 512 : LV_SIZE_CONTENT);
    if (!m.deleted && !m.id.empty()) {
        lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
        TeamMessage copy = m;
        on_click(b, [scr, copy] { open_sheet(scr, copy); });
    }

    if (!m.reactions.empty()) {
        lv_obj_t* rr = lv_obj_create(row);
        lv_obj_set_size(rr, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(rr, 0, 0);
        lv_obj_set_style_border_width(rr, 0, 0);
        lv_obj_set_style_pad_all(rr, 0, 0);
        lv_obj_set_style_pad_column(rr, 8, 0);
        lv_obj_set_flex_flow(rr, LV_FLEX_FLOW_ROW);
        lv_obj_remove_flag(rr, LV_OBJ_FLAG_SCROLLABLE);
        std::string me = T ? T->device_pubkey() : "";
        for (auto& kv : m.reactions) {
            bool mine = std::find(kv.second.begin(), kv.second.end(), me) != kv.second.end();
            lv_obj_t* chip = lv_obj_create(rr);
            lv_obj_set_size(chip, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
            lv_obj_set_style_bg_color(chip, mine ? MINE : CARD, 0);
            lv_obj_set_style_border_width(chip, mine ? 0 : 2, 0);
            lv_obj_set_style_border_color(chip, CARD2, 0);
            lv_obj_set_style_radius(chip, 24, 0);
            lv_obj_set_style_pad_hor(chip, 14, 0);
            lv_obj_set_style_pad_ver(chip, 4, 0);
            lv_obj_remove_flag(chip, LV_OBJ_FLAG_SCROLLABLE);
            label(chip, kv.first + " " + std::to_string(kv.second.size()), &t5_font_24, TEXT);
            std::string gid = draft.gid, id = m.id, emoji = kv.first;
            on_click(chip, [gid, id, emoji] {
                std::thread([gid, id, emoji] {
                    std::string err;
                    if (!T->react(gid, id, emoji, err)) ui_post([err] { toast(err); });
                }).detach();
            });
        }
    }
    std::string meta = when(m.at);
    if (m.edited) meta += "  \xC2\xB7  edited";
    if (m.mine && m.state == 0) meta = "Sending\xE2\x80\xA6";
    if (m.mine && m.state == 2) meta = "Not sent";
    label(row, meta, &t5_font_24, m.mine && m.state == 2 ? BAD : MUTED);
}

// Tap a message: react with one of Teams' quick reactions, or reply.
static void open_sheet(lv_obj_t* scr, const TeamMessage& m) {
    sheet_open = true;
    lv_obj_t* dim = lv_obj_create(scr);
    lv_obj_set_size(dim, LV_PCT(100), LV_PCT(100));
    lv_obj_align(dim, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_set_style_bg_color(dim, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(dim, LV_OPA_60, 0);
    lv_obj_set_style_border_width(dim, 0, 0);
    lv_obj_set_style_radius(dim, 0, 0);
    lv_obj_remove_flag(dim, LV_OBJ_FLAG_SCROLLABLE);
    std::string gid = draft.gid;
    on_click(dim, [gid] {
        sheet_open = false;
        show_room(gid);
    });
    lv_obj_t* k = lv_obj_create(dim);
    lv_obj_set_size(k, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_align(k, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(k, CARD, 0);
    lv_obj_set_style_border_width(k, 0, 0);
    lv_obj_set_style_radius(k, 32, 0);
    lv_obj_set_style_pad_all(k, 28, 0);
    lv_obj_set_style_pad_row(k, 20, 0);
    lv_obj_set_flex_flow(k, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(k, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t* q = label(k, one_line(who(m.from) + ": " + m.text, 52), &t5_font_24, MUTED);
    lv_label_set_long_mode(q, LV_LABEL_LONG_DOT);
    lv_obj_set_width(q, LV_PCT(100));
    lv_obj_t* er = plain(k);
    lv_obj_set_flex_flow(er, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(er, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    std::string id = m.id;
    for (const char* e : kQuick) {
        lv_obj_t* b = lv_button_create(er);
        lv_obj_set_size(b, 100, 100);
        lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(b, CARD2, 0);
        lv_obj_set_style_shadow_width(b, 0, 0);
        lv_obj_center(label(b, e, &t5_font_28, TEXT));
        std::string emoji = e;
        on_click(b, [gid, id, emoji] {
            sheet_open = false;
            show_room(gid);
            std::thread([gid, id, emoji] {
                std::string err;
                if (!T->react(gid, id, emoji, err)) ui_post([err] { toast(err); });
            }).detach();
        });
    }
    std::string rl = who(m.from) + ": " + m.text;
    button(k, LV_SYMBOL_LEFT "  Reply", CARD2, [gid, id, rl] {
        draft.reply_to = id;
        draft.reply_label = rl;
        draft.keyboard = true;
        sheet_open = false;
        show_room(gid);
    });
}

static void send_draft(lv_obj_t* ta) {
    std::string text = lv_textarea_get_text(ta);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\n')) text.pop_back();
    if (text.empty()) return;
    std::string gid = draft.gid, re = draft.reply_to;
    lv_textarea_set_text(ta, "");
    draft.text.clear();
    draft.reply_to.clear();
    draft.reply_label.clear();
    std::thread([gid, text, re] {
        std::string err;
        if (!T->send(gid, text, re, err)) ui_post([err] { toast(err); });
    }).detach();
}

static void show_room(const std::string gid) {
    if (draft.gid != gid) draft = RoomDraft{gid, "", "", "", false};
    TeamRoom room;
    room.gid = gid;
    for (auto& r : T->rooms())
        if (r.gid == gid) room = r;
    lv_obj_t* s = screen();
    lv_obj_t* h = header(s, "", [] {
        draft.keyboard = false;
        show_list();
    });
    lv_obj_t* title = label(h, "# " + one_line(room.name, 20), &t5_font_32, TEXT);
    lv_obj_align(title, LV_ALIGN_CENTER, 0, -14);
    lv_obj_t* sub = label(h, std::to_string(room.members.size()) + " members", &t5_font_24, MUTED);
    lv_obj_align(sub, LV_ALIGN_CENTER, 0, 22);
    lv_obj_t* info = icon_button(h, LV_SYMBOL_LIST, MUTED, 0);
    on_click(info, [gid] { show_room_info(gid); });

    const bool reply = !draft.reply_to.empty();
    const int kBar = room.removed ? 0 : 120 + (reply ? 70 : 0), kKb = 440;
    lv_obj_t* list = lv_obj_create(s);
    lv_obj_set_size(list, LV_PCT(100), 1280 - 110 - kBar);
    lv_obj_align(list, LV_ALIGN_TOP_MID, 0, 110);
    lv_obj_set_style_bg_opa(list, 0, 0);
    lv_obj_set_style_border_width(list, 0, 0);
    lv_obj_set_style_pad_hor(list, 28, 0);
    lv_obj_set_style_pad_row(list, 14, 0);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);

    auto msgs = T->messages(gid);
    lv_obj_t* intro = wrap_label(list,
                                 "End-to-end encrypted (MLS). Tap a message to react or reply. Pictures, files and "
                                 "polls open in Torii Teams.",
                                 &t5_font_24, MUTED);
    lv_obj_set_style_text_align(intro, LV_TEXT_ALIGN_CENTER, 0);
    size_t from = msgs.size() > 60 ? msgs.size() - 60 : 0;
    for (size_t i = from; i < msgs.size(); i++) {
        bool show_from = !msgs[i].mine && msgs[i].kind != 0 &&
                         (i == from || msgs[i - 1].from != msgs[i].from || msgs[i - 1].kind == 0);
        bubble(list, s, msgs[i], msgs, show_from);
    }
    if (room.removed) {
        lv_obj_t* l = wrap_label(list, "An admin removed this Tab5 from the room.", &t5_font_24, BAD);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    }
    lv_obj_update_layout(list);
    lv_obj_scroll_to_y(list, LV_COORD_MAX, LV_ANIM_OFF);

    if (!room.removed) {
        lv_obj_t* bar = lv_obj_create(s);
        lv_obj_set_size(bar, LV_PCT(100), kBar);
        lv_obj_align(bar, LV_ALIGN_BOTTOM_MID, 0, 0);
        lv_obj_set_style_bg_color(bar, CARD, 0);
        lv_obj_set_style_border_width(bar, 0, 0);
        lv_obj_set_style_radius(bar, 0, 0);
        lv_obj_set_style_pad_all(bar, 14, 0);
        lv_obj_set_style_pad_column(bar, 14, 0);
        lv_obj_set_style_pad_row(bar, 6, 0);
        lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW_WRAP);
        lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
        if (reply) {
            lv_obj_t* rb = plain(bar);
            lv_obj_set_height(rb, 56);
            lv_obj_t* rl = label(rb, one_line("Replying to " + draft.reply_label, 46), &t5_font_24, TORII);
            lv_obj_align(rl, LV_ALIGN_LEFT_MID, 8, 0);
            lv_obj_t* x = lv_button_create(rb);
            lv_obj_set_size(x, 72, 56);
            lv_obj_align(x, LV_ALIGN_RIGHT_MID, 0, 0);
            lv_obj_set_style_bg_opa(x, LV_OPA_TRANSP, 0);
            lv_obj_set_style_shadow_width(x, 0, 0);
            lv_obj_center(label(x, LV_SYMBOL_CLOSE, &lv_font_montserrat_28, MUTED));
            on_click(x, [gid] {
                draft.reply_to.clear();
                draft.reply_label.clear();
                show_room(gid);
            });
        }
        lv_obj_t* ta = lv_textarea_create(bar);
        lv_obj_set_size(ta, 720 - 2 * 14 - 14 - 92, 92);  // a fixed width: the reply line above wraps the row
        if (reply) lv_obj_add_flag(ta, LV_OBJ_FLAG_FLEX_IN_NEW_TRACK);
        lv_textarea_set_one_line(ta, true);
        lv_textarea_set_max_length(ta, 2000);
        lv_textarea_set_placeholder_text(ta, ("Message #" + one_line(room.name, 20)).c_str());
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
        lv_obj_add_event_cb(
            ta, [](lv_event_t* e) { send_draft(lv_event_get_target_obj(e)); }, LV_EVENT_READY, nullptr);
        lv_obj_t* send = lv_button_create(bar);
        lv_obj_set_size(send, 92, 92);
        lv_obj_set_style_radius(send, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(send, TORII, 0);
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
            int bar_h;
        };
        auto* parts = new Parts{list, bar, kb, kBar};
        lv_obj_add_event_cb(
            s, [](lv_event_t* e) { delete static_cast<Parts*>(lv_event_get_user_data(e)); }, LV_EVENT_DELETE,
            parts);
        auto set_kb = [](Parts* p, bool on) {
            draft.keyboard = on;
            if (on == !lv_obj_has_flag(p->kb, LV_OBJ_FLAG_HIDDEN)) return;
            if (on) lv_obj_remove_flag(p->kb, LV_OBJ_FLAG_HIDDEN);
            else lv_obj_add_flag(p->kb, LV_OBJ_FLAG_HIDDEN);
            lv_obj_align(p->bar, LV_ALIGN_BOTTOM_MID, 0, on ? -kKb : 0);
            lv_obj_set_height(p->list, 1280 - 110 - p->bar_h - (on ? kKb : 0));
            lv_obj_update_layout(p->list);
            lv_obj_scroll_to_y(p->list, LV_COORD_MAX, LV_ANIM_OFF);
        };
        static decltype(set_kb) set_kb_s = set_kb;
        lv_obj_add_event_cb(
            ta, [](lv_event_t* e) { set_kb_s(static_cast<Parts*>(lv_event_get_user_data(e)), true); },
            LV_EVENT_CLICKED, parts);  // a tap, not group focus: opening a room never pops the keyboard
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
            if (lv_obj_get_group(ta)) lv_group_focus_obj(ta);
            set_kb(parts, true);
        }
    }

    show_screen(s);
    open_gid = gid;
    T->set_active(true);
    T->mark_read(gid);
    last_unread = T->unread_total();
}

// ---------------------------------------------------------------- settings

void teams_settings_show(Teams& t) {
    T = &t;
    if (!t.is_open()) {
        toast("Unlock first");
        return;
    }
    lv_obj_t* s = screen();
    header(s, "Torii Teams", [] {
        if (from_settings) open_settings();
        else show_list();
    });
    lv_obj_t* c = content(s);
    TeamsConfig cfg = t.config();
    if (!cfg.configured()) {
        wrap_label(c, "Not set up. Join your team to use its rooms on this Tab5.", &t5_font_28, TEXT);
        button(c, "Set up", TORII, [] { show_setup(); });
        show_screen(s);
        return;
    }
    lv_obj_t* k = card(c);
    label(k, cfg.name.empty() ? cfg.domain : cfg.name, &t5_font_32, TEXT);
    wrap_label(k, cfg.domain, &t5_font_24, MUTED);
    wrap_label(k, t.status(), &t5_font_24, t.status().rfind("Connected", 0) == 0 ? GOOD : MUTED);
    for (auto& r : cfg.relays) wrap_label(k, "Relay " + r, &t5_font_24, MUTED);
    wrap_label(c,
               "This Tab5 joins rooms as its own member, with its own keys. Messages are sealed on the Tab5 "
               "before they leave it.",
               &t5_font_24, MUTED);
    button(c, "Change team", CARD2, [] { show_setup(); });
    button(c, "Turn off Teams", BAD, [] {
        std::string e;
        if (!T->set_config(TeamsConfig{}, e)) toast(e);
        else toast("Teams turned off");
        if (from_settings) open_settings();
        else go_home();
    });
    show_screen(s);
}

// ---------------------------------------------------------------- entry

void teams_attach(Teams& t) {
    T = &t;
    t.on_change = [] { changed(); };
}

void teams_refresh() {
    if (T && (on_list || !open_gid.empty())) changed();
}

void teams_show(Teams& t) {
    teams_attach(t);
    from_settings = false;
    if (!t.is_open()) {
        toast("Unlock first");
        return;
    }
    if (!t.config().configured()) {
        show_setup();
        return;
    }
    last_unread = t.unread_total();
    show_list();
}

void teams_open_settings(Teams& t) {
    from_settings = true;
    teams_settings_show(t);
}

}  // namespace t5
