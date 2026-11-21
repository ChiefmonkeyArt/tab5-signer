// FIPS mesh screens (Settings -> FIPS mesh). The node links to one FIPS
// daemon; other Tab5s and FIPS nodes reach this one by its npub.
#include "fips_ui.h"

#include "t5ui.h"

namespace t5 {

using namespace ui;

static FipsHooks H;
static const lv_color_t FIPSC = lv_color_hex(0x5E5CE6);

static void show_main();

static lv_obj_t* wrap_label(lv_obj_t* p, const std::string& t, const lv_font_t* f, lv_color_t c) {
    lv_obj_t* l = label(p, t, f, c);
    lv_obj_set_width(l, LV_PCT(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    return l;
}

static std::string short_key(const std::string& k) {
    return k.size() > 24 ? k.substr(0, 14) + "…" + k.substr(k.size() - 6) : k;
}

static void status_text(lv_obj_t* l) {
    Fips::State st = H.fips ? H.fips->state() : Fips::Off;
    bool configured = H.config && !H.config().daemon.empty();
    const char* t = st == Fips::Up        ? LV_SYMBOL_OK "  Connected to the mesh"
                    : st == Fips::Linking ? "Connecting to the daemon…"
                    : configured          ? "Not connected"
                                          : "Off";
    lv_label_set_text(l, t);
    lv_obj_set_style_text_color(l, st == Fips::Up ? GOOD : MUTED, 0);
}

// ---------------------------------------------------------------- setup

static lv_obj_t* field(lv_obj_t* parent, const char* title, const char* placeholder, const std::string& value) {
    label(parent, title, &t5_font_24, MUTED);
    lv_obj_t* ta = lv_textarea_create(parent);
    lv_obj_set_width(ta, LV_PCT(100));
    lv_textarea_set_one_line(ta, true);
    lv_textarea_set_placeholder_text(ta, placeholder);
    lv_textarea_set_text(ta, value.c_str());
    lv_obj_set_style_text_font(ta, &t5_font_28, 0);
    lv_obj_set_style_bg_color(ta, CARD2, 0);
    lv_obj_set_style_text_color(ta, TEXT, 0);
    lv_obj_set_style_border_width(ta, 0, 0);
    lv_obj_set_style_radius(ta, 20, 0);
    return ta;
}

static void show_setup() {
    lv_obj_t* s = screen();
    header(s, "FIPS daemon", [] { show_main(); });
    lv_obj_t* c = content(s);
    wrap_label(c,
               "Your Tab5 joins the FIPS mesh through one FIPS daemon, for example the one on your Torii "
               "server. Type its UDP address and its npub.",
               &t5_font_24, MUTED);
    FipsConfig cfg = H.config ? H.config() : FipsConfig{};
    static lv_obj_t *addr_ta, *pub_ta, *kb;
    addr_ta = field(c, "Address", "torii.example:2121", cfg.daemon);
    pub_ta = field(c, "Daemon npub", "npub1…", cfg.daemon_pub);
    button(c, "Connect", FIPSC, [] {
        FipsConfig n;
        n.daemon = lv_textarea_get_text(addr_ta);
        n.daemon_pub = lv_textarea_get_text(pub_ta);
        for (auto* v : {&n.daemon, &n.daemon_pub}) {
            while (!v->empty() && v->back() == ' ') v->pop_back();
            while (!v->empty() && v->front() == ' ') v->erase(0, 1);
        }
        if (n.daemon.empty() || n.daemon_pub.empty()) {
            toast("Type the address and the npub");
            return;
        }
        std::string err;
        if (!H.apply || !H.apply(n, err)) {
            toast(err.empty() ? "Could not start FIPS" : err);
            return;
        }
        show_main();
    });
    kb = lv_keyboard_create(s);
    lv_obj_set_size(kb, LV_PCT(100), 440);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(kb, addr_ta);
    auto focus = [](lv_event_t* e) { lv_keyboard_set_textarea(kb, lv_event_get_target_obj(e)); };
    lv_obj_add_event_cb(addr_ta, focus, LV_EVENT_FOCUSED, nullptr);
    lv_obj_add_event_cb(pub_ta, focus, LV_EVENT_FOCUSED, nullptr);
    lv_obj_add_event_cb(addr_ta, focus, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_event_cb(pub_ta, focus, LV_EVENT_CLICKED, nullptr);
    show(s);
}

// ----------------------------------------------------------------- main

static void show_main() {
    lv_obj_t* s = screen();
    header(s, "FIPS mesh", [] { open_settings(); });
    lv_obj_t* c = content(s);

    if (!Fips::available()) {
        lv_obj_t* k = card(c);
        label(k, "Not in this build yet", &t5_font_28, TEXT);
        wrap_label(k, "FIPS runs in the simulator for now. The Tab5 firmware gets it in a later update.",
                   &t5_font_24, MUTED);
        show(s);
        return;
    }

    lv_obj_t* k = card(c);
    lv_obj_t* st = label(k, "", &t5_font_28, MUTED);
    status_text(st);
    lv_timer_t* t = lv_timer_create([](lv_timer_t* t) { status_text((lv_obj_t*)lv_timer_get_user_data(t)); }, 1000, st);
    lv_obj_add_event_cb(
        s, [](lv_event_t* e) { lv_timer_delete((lv_timer_t*)lv_event_get_user_data(e)); }, LV_EVENT_DELETE, t);

    std::string npub = H.npub ? H.npub() : "";
    label(k, "Your FIPS address", &t5_font_24, MUTED);
    lv_obj_t* a = label(k, npub, &t5_font_24, TEXT);
    lv_obj_set_width(a, LV_PCT(100));
    lv_label_set_long_mode(a, LV_LABEL_LONG_WRAP);
    wrap_label(k, "It is your npub: other FIPS nodes reach this Tab5 by your Nostr key.", &t5_font_24, MUTED);

    FipsConfig cfg = H.config ? H.config() : FipsConfig{};
    k = card(c);
    label(k, "Daemon", &t5_font_28, TEXT);
    if (cfg.daemon.empty()) {
        wrap_label(k, "None yet.", &t5_font_24, MUTED);
    } else {
        label(k, cfg.daemon, &t5_font_24, TEXT);
        label(k, short_key(cfg.daemon_pub), &t5_font_24, MUTED);
    }

    k = card(c);
    label(k, "Private messages", &t5_font_28, TEXT);
    wrap_label(k,
               "When you are connected, messages go straight to the other person's FIPS node. If it does not "
               "answer, they go through Nostr relays as before. Either way they stay end-to-end encrypted.",
               &t5_font_24, MUTED);

    button(c, cfg.daemon.empty() ? "Set up daemon" : "Change daemon", CARD2, [] { show_setup(); });
    if (!cfg.daemon.empty())
        button(c, "Turn off FIPS", BAD, [] {
            std::string err;
            if (H.apply) H.apply(FipsConfig{}, err);
            show_main();
        });
    show(s);
}

void fips_show(const FipsHooks& h) {
    H = h;
    show_main();
}

}  // namespace t5
