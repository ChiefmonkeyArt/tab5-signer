// Mesh screens: connect a Meshtastic radio on your Wi-Fi, chat on its primary
// channel, see who is in range. Updates arrive on the radio thread.
#include "mesh_ui.h"

#include <ctime>

#include "t5ui.h"

namespace t5 {

using namespace ui;

static Mesh* MS = nullptr;
static uint32_t gen = 0;
static bool on_chat = false, on_nodes = false;
static int last_unread = 0;
static std::string draft;
static bool kb_open = false;
static const lv_color_t MESHC = lv_color_hex(0x16A085);

static void show_chat();
static void show_setup();
static void show_nodes();

static void show_screen(lv_obj_t* s) {
    uintptr_t g = ++gen;
    on_chat = on_nodes = false;
    lv_obj_add_event_cb(
        s,
        [](lv_event_t* e) {
            if (uintptr_t(lv_event_get_user_data(e)) != gen) return;
            on_chat = on_nodes = false;
        },
        LV_EVENT_SCREEN_UNLOAD_START, reinterpret_cast<void*>(g));
    show(s);
}

static lv_obj_t* wrap_label(lv_obj_t* p, const std::string& t, const lv_font_t* f, lv_color_t c) {
    lv_obj_t* l = label(p, t, f, c);
    lv_obj_set_width(l, LV_PCT(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    return l;
}

static std::string hhmm(int64_t t) {
    time_t tt = time_t(t);
    struct tm a;
    localtime_r(&tt, &a);
    char s[8];
    strftime(s, sizeof s, "%H:%M", &a);
    return s;
}

static void changed() {
    ui_post([] {
        if (!MS) return;
        int u = MS->unread();
        if (on_chat) {
            show_chat();
        } else if (on_nodes) {
            show_nodes();
        } else if (u > last_unread) {
            auto ms = MS->messages();
            if (!ms.empty()) toast("Mesh: " + MS->node_name(ms.back().from));
        }
        last_unread = MS->unread();
    });
}

// A text box with a keyboard under it.
static lv_obj_t* text_entry(lv_obj_t* s, lv_obj_t* parent, const char* placeholder, bool one_line) {
    lv_obj_t* ta = lv_textarea_create(parent);
    lv_obj_set_width(ta, LV_PCT(100));
    lv_textarea_set_one_line(ta, one_line);
    lv_textarea_set_placeholder_text(ta, placeholder);
    lv_obj_set_style_text_font(ta, &t5_font_28, 0);
    lv_obj_set_style_bg_color(ta, CARD2, 0);
    lv_obj_set_style_text_color(ta, TEXT, 0);
    lv_obj_set_style_border_width(ta, 0, 0);
    lv_obj_set_style_radius(ta, 20, 0);
    lv_obj_t* kb = lv_keyboard_create(s);
    lv_keyboard_set_textarea(kb, ta);
    lv_obj_set_size(kb, LV_PCT(100), 440);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    return ta;
}

// ---------------------------------------------------------------- setup

static void show_setup() {
    lv_obj_t* s = screen();
    header(s, "Mesh", [] { go_home(); });
    lv_obj_t* c = content(s);
    wrap_label(c,
               "Chat with no internet over LoRa. Put a Meshtastic radio on your Wi-Fi (in the Meshtastic app: "
               "Network, Wi-Fi on) and type its address.",
               &t5_font_24, MUTED);
    lv_obj_t* ta = text_entry(s, c, "192.168.1.50 or meshtastic.local", true);
    lv_textarea_set_text(ta, MS->host().c_str());
    static lv_obj_t* host_ta;
    host_ta = ta;
    static auto go = [] {
        lv_obj_t* ta = host_ta;
        std::string h = lv_textarea_get_text(ta);
        while (!h.empty() && h.back() == ' ') h.pop_back();
        if (h.empty()) {
            toast("Type the radio's address");
            return;
        }
        MS->set_host(h);
        show_chat();
    };
    button(c, "Connect", MESHC, go);
    lv_obj_add_event_cb(ta, [](lv_event_t*) { go(); }, LV_EVENT_READY, nullptr);
    show_screen(s);
}

// ---------------------------------------------------------------- nodes

static void show_nodes() {
    lv_obj_t* s = screen();
    header(s, "Radio", [] { show_chat(); });
    lv_obj_t* c = content(s);
    lv_obj_t* k = card(c);
    label(k, MS->host(), &t5_font_28, TEXT);
    wrap_label(k, MS->status(), &t5_font_24, MS->connected() ? GOOD : MUTED);
    auto nodes = MS->nodes();
    k = card(c);
    label(k, std::to_string(nodes.size()) + " radios known", &t5_font_28, TEXT);
    uint32_t me = MS->my_num();
    for (auto& n : nodes) {
        std::string t = (n.long_name.empty() ? n.id : n.long_name);
        if (n.num == me) t += "  (this radio)";
        else if (n.last_heard) t += "  - heard " + hhmm(n.last_heard);
        lv_obj_t* l = label(k, t, &t5_font_24, n.num == me ? MESHC : TEXT);
        lv_obj_set_width(l, LV_PCT(100));
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    }
    button(c, "Change radio", CARD2, [] { show_setup(); });
    button(c, "Forget radio", BAD, [] {
        MS->set_host("");
        show_setup();
    });
    show_screen(s);
    on_nodes = true;
}

// ---------------------------------------------------------------- chat

static void send_draft(lv_obj_t* ta) {
    std::string text = lv_textarea_get_text(ta);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\n')) text.pop_back();
    if (text.empty()) return;
    std::string err;
    if (!MS->send(text, err)) {
        toast(err);
        return;
    }
    draft.clear();
    show_chat();
}

static void bubble(lv_obj_t* list, const MeshMessage& m) {
    lv_obj_t* row = lv_obj_create(list);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(row, 0, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_style_pad_row(row, 4, 0);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_COLUMN);
    lv_flex_align_t side = m.mine ? LV_FLEX_ALIGN_END : LV_FLEX_ALIGN_START;
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, side, side);
    if (!m.mine) label(row, MS->node_name(m.from) + (m.direct ? "  (to you)" : ""), &t5_font_24, MESHC);
    lv_obj_t* b = lv_obj_create(row);
    lv_obj_set_size(b, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(b, m.mine ? MESHC : CARD2, 0);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_radius(b, 26, 0);
    lv_obj_set_style_pad_hor(b, 24, 0);
    lv_obj_set_style_pad_ver(b, 16, 0);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t* t = label(b, m.text, &t5_font_28, TEXT);
    lv_label_set_long_mode(t, LV_LABEL_LONG_WRAP);
    lv_point_t sz;
    lv_text_get_size(&sz, m.text.c_str(), &t5_font_28, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    lv_obj_set_width(t, sz.x > 472 ? 472 : LV_SIZE_CONTENT);
    label(row, hhmm(m.at), &t5_font_24, MUTED);
}

static void show_chat() {
    lv_obj_t* s = screen();
    lv_obj_t* h = header(s, "Mesh", [] {
        kb_open = false;
        go_home();
    });
    lv_obj_t* gear = lv_button_create(h);
    lv_obj_set_size(gear, 96, 72);
    lv_obj_align(gear, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_style_bg_opa(gear, LV_OPA_TRANSP, 0);
    lv_obj_set_style_shadow_width(gear, 0, 0);
    lv_obj_center(label(gear, LV_SYMBOL_SETTINGS, &lv_font_montserrat_32, ACCENT));
    on_click(gear, [] {
        kb_open = false;
        show_nodes();
    });

    const int kTop = 110, kStatus = 56, kBar = 120, kKb = 440;
    int kb = kb_open ? kKb : 0;
    bool up = MS->connected();
    std::string st = up ? "Primary channel - " + std::to_string(MS->nodes().size()) + " radios" : MS->status();
    lv_obj_t* sl = label(s, st, &t5_font_24, up ? MESHC : MUTED);
    lv_obj_set_width(sl, 660);
    lv_label_set_long_mode(sl, LV_LABEL_LONG_DOT);
    lv_obj_align(sl, LV_ALIGN_TOP_MID, 0, kTop + 8);

    lv_obj_t* list = lv_obj_create(s);
    lv_obj_set_size(list, LV_PCT(100), 1280 - kTop - kStatus - kBar - kb);
    lv_obj_align(list, LV_ALIGN_TOP_MID, 0, kTop + kStatus);
    lv_obj_set_style_bg_opa(list, 0, 0);
    lv_obj_set_style_border_width(list, 0, 0);
    lv_obj_set_style_pad_hor(list, 28, 0);
    lv_obj_set_style_pad_row(list, 14, 0);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    auto msgs = MS->messages();
    if (msgs.empty()) {
        lv_obj_t* l = wrap_label(list,
                                 "Messages go out over LoRa to everyone on the channel. Anyone with the channel key can "
                                 "read them, so keep it to market news and meet-ups.",
                                 &t5_font_24, MUTED);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    }
    size_t from = msgs.size() > 60 ? msgs.size() - 60 : 0;
    for (size_t i = from; i < msgs.size(); i++) bubble(list, msgs[i]);
    lv_obj_update_layout(list);
    lv_obj_scroll_to_y(list, LV_COORD_MAX, LV_ANIM_OFF);

    lv_obj_t* bar = lv_obj_create(s);
    lv_obj_set_size(bar, LV_PCT(100), kBar);
    lv_obj_align(bar, LV_ALIGN_BOTTOM_MID, 0, -kb);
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
    lv_textarea_set_max_length(ta, 200);
    lv_textarea_set_placeholder_text(ta, "Message the mesh");
    lv_textarea_set_text(ta, draft.c_str());
    lv_obj_set_style_text_font(ta, &t5_font_28, 0);
    lv_obj_set_style_bg_color(ta, CARD2, 0);
    lv_obj_set_style_text_color(ta, TEXT, 0);
    lv_obj_set_style_border_width(ta, 0, 0);
    lv_obj_set_style_radius(ta, 46, 0);
    lv_obj_set_style_pad_hor(ta, 28, 0);
    lv_obj_set_style_pad_top(ta, 26, 0);
    lv_obj_add_event_cb(
        ta, [](lv_event_t* e) { draft = lv_textarea_get_text(lv_event_get_target_obj(e)); }, LV_EVENT_VALUE_CHANGED,
        nullptr);
    lv_obj_add_event_cb(
        ta, [](lv_event_t* e) { send_draft(lv_event_get_target_obj(e)); }, LV_EVENT_READY, nullptr);
    lv_obj_add_event_cb(
        ta,
        [](lv_event_t*) {
            if (kb_open) return;
            kb_open = true;
            ui_post([] { show_chat(); });
        },
        LV_EVENT_CLICKED, nullptr);
    lv_obj_t* send = lv_button_create(bar);
    lv_obj_set_size(send, 92, 92);
    lv_obj_set_style_radius(send, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(send, MESHC, 0);
    lv_obj_set_style_shadow_width(send, 0, 0);
    lv_obj_center(label(send, LV_SYMBOL_UP, &lv_font_montserrat_32, TEXT));
    on_click(send, [ta] { send_draft(ta); });

    if (kb_open) {
        lv_obj_t* k = lv_keyboard_create(s);
        lv_keyboard_set_textarea(k, ta);
        lv_obj_set_size(k, LV_PCT(100), kKb);
        lv_obj_align(k, LV_ALIGN_BOTTOM_MID, 0, 0);
        lv_obj_add_state(ta, LV_STATE_FOCUSED);
        if (lv_group_t* g = lv_group_get_default()) {  // a real keyboard (simulator) types here
            lv_group_add_obj(g, ta);
            lv_group_focus_obj(ta);
        }
        lv_textarea_set_cursor_pos(ta, LV_TEXTAREA_CURSOR_LAST);
        lv_obj_add_event_cb(
            k,
            [](lv_event_t* e) {
                lv_obj_t* kk = lv_event_get_target_obj(e);
                if (lv_event_get_code(e) == LV_EVENT_READY) send_draft(lv_keyboard_get_textarea(kk));
                if (lv_event_get_code(e) == LV_EVENT_CANCEL) {
                    kb_open = false;
                    ui_post([] { show_chat(); });
                }
            },
            LV_EVENT_ALL, nullptr);
    }
    show_screen(s);
    on_chat = true;
    MS->mark_read();
    last_unread = 0;
}

// ---------------------------------------------------------------- entry

void mesh_attach(Mesh& m) {
    MS = &m;
    m.on_change([] { changed(); });
}

void mesh_show(Mesh& m) {
    mesh_attach(m);
    if (m.host().empty()) show_setup();
    else show_chat();
}

}  // namespace t5
