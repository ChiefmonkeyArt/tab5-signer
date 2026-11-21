// WireGuard screens (Settings -> WireGuard VPN). One tunnel to one server,
// set up by scanning the server's config QR. The key can be made on this
// Tab5 so it never leaves the device.
#include "vpn_ui.h"

#include "t5ui.h"

namespace t5 {

using namespace ui;

static VpnHooks H;
static const lv_color_t WGC = lv_color_hex(0xA4262C);
static WgConfig pending;  // scanned, waiting for the user to say yes

static void show_main();
void vpn_scan();

static lv_obj_t* wrap_label(lv_obj_t* p, const std::string& t, const lv_font_t* f, lv_color_t c) {
    lv_obj_t* l = label(p, t, f, c);
    lv_obj_set_width(l, LV_PCT(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    return l;
}

static bool live() { return H.tunnel && H.tunnel->status; }

static WgConfig saved() {
    WgConfig c;
    c.allowed_ips.clear();
    if (!H.load || !H.load(c)) {
        c = WgConfig{};
        c.allowed_ips.clear();
    }
    return c;
}

static std::string routes_text(const WgConfig& c) {
    if (wg_full_tunnel(c)) return "All traffic";
    std::string out;
    for (auto& r : c.allowed_ips) out += (out.empty() ? "" : ", ") + r;
    return out.empty() ? "Nothing" : out;
}

static void status_text(lv_obj_t* l) {
    WgConfig c = saved();
    WgStatus st;
    if (live()) st = H.tunnel->status();
    std::string t;
    lv_color_t col = MUTED;
    if (!c.has_server()) {
        t = "Not set up";
    } else if (!c.enabled) {
        t = "Off";
    } else if (!live()) {
        t = "Saved. The tunnel runs on the Tab5; the simulator uses this computer's network.";
    } else {
        switch (st.state) {
            case WgStatus::Up: t = LV_SYMBOL_OK "  Connected"; col = GOOD; break;
            case WgStatus::Blocked: t = "Tunnel down, traffic blocked"; col = BAD; break;
            case WgStatus::Failed: t = st.detail.empty() ? "Could not connect" : st.detail; col = BAD; break;
            case WgStatus::Off: t = "Off"; break;
            default: t = st.detail.empty() ? "Connecting…" : st.detail; break;
        }
    }
    lv_label_set_text(l, t.c_str());
    lv_obj_set_style_text_color(l, col, 0);
}

static void save_or_toast(const WgConfig& c) {
    std::string err;
    if (!H.save || !H.save(c, err)) toast(err.empty() ? "Could not save" : err);
}

// ------------------------------------------------------------ device key

static void show_key() {
    WgConfig c = saved();
    if (!wg_key_ok(c.private_key)) {
        c.private_key = wg_new_private_key();
        c.enabled = c.has_server() && c.enabled;
        save_or_toast(c);
    }
    std::string pub = wg_public_key(c.private_key);
    lv_obj_t* s = screen();
    header(s, "This Tab5's key", [] { show_main(); });
    lv_obj_t* c2 = content(s);
    lv_obj_set_flex_align(c2, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    wrap_label(c2,
               "Add this public key as a peer on your WireGuard server. The private key stays on this Tab5. "
               "Then scan the server's config here (it can leave out PrivateKey).",
               &t5_font_24, MUTED);
    qr(c2, pub, 420);
    lv_obj_t* k = card(c2);
    label(k, "Public key", &t5_font_24, MUTED);
    wrap_label(k, pub, &t5_font_24, TEXT);
    button(c2, "Scan the server's config", WGC, [] { vpn_scan(); });
    show(s);
}

// ------------------------------------------------------------ scan, review

static void show_review() {
    lv_obj_t* s = screen();
    header(s, "Use this tunnel?", [] { show_main(); });
    lv_obj_t* c = content(s);
    lv_obj_t* k = card(c);
    label(k, "Server", &t5_font_24, MUTED);
    label(k, pending.host + ":" + std::to_string(pending.port), &t5_font_28, TEXT);
    label(k, "Server key", &t5_font_24, MUTED);
    wrap_label(k, pending.peer_key, &t5_font_24, TEXT);
    k = card(c);
    label(k, "This Tab5 in the tunnel", &t5_font_24, MUTED);
    label(k, pending.address, &t5_font_28, TEXT);
    label(k, "Goes through the tunnel", &t5_font_24, MUTED);
    wrap_label(k, routes_text(pending), &t5_font_28, TEXT);
    if (!pending.dns.empty()) {
        label(k, "DNS", &t5_font_24, MUTED);
        label(k, pending.dns, &t5_font_28, TEXT);
    }
    auto un = wg_unrouted(pending);
    if (!un.empty()) {
        std::string t;
        for (auto& r : un) t += (t.empty() ? "" : ", ") + r;
        wrap_label(c, "The Tab5 can only reach its own tunnel subnet, so these stay outside it: " + t, &t5_font_24,
                   BAD);
    }
    if (wg_full_tunnel(pending) && pending.dns.empty())
        wrap_label(c, "No DNS in this config: name lookups still go to your Wi-Fi's DNS server.", &t5_font_24,
                   MUTED);
    button(c, "Connect", WGC, [] {
        std::string err;
        if (!H.save || !H.save(pending, err)) {
            toast(err.empty() ? "Could not save" : err);
            return;
        }
        show_main();
    });
    button(c, "Cancel", CARD2, [] { show_main(); });
    show(s);
}

static void handle_scan(const std::string& code) {
    WgConfig old = saved();
    WgConfig n;
    std::string err;
    if (!wg_parse(code, n, err)) {
        toast(err);
        show_main();
        return;
    }
    if (n.private_key.empty()) n.private_key = old.private_key;  // the key made here
    if (n.private_key.empty()) {
        toast("No PrivateKey. Make a key on this Tab5 first.");
        show_main();
        return;
    }
    if (!wg_valid(n, err)) {
        toast(err);
        show_main();
        return;
    }
    n.block_if_down = old.block_if_down && wg_full_tunnel(n);
    n.enabled = true;
    pending = n;
    show_review();
}

void vpn_scan() {
    UiServices* S = services();
    lv_obj_t* s = screen();
    header(s, "Scan WireGuard config", [S] {
        if (S->scan_stop) S->scan_stop();
        show_main();
    });
    lv_obj_t* c = content(s);
    wrap_label(c, "Show the config as a QR code on the server, e.g. qrencode -t ansiutf8 < tab5.conf", &t5_font_24,
               MUTED);
    lv_obj_t* view = lv_obj_create(c);
    lv_obj_set_size(view, LV_PCT(100), 700);
    lv_obj_set_style_bg_color(view, lv_color_black(), 0);
    lv_obj_set_style_border_width(view, 0, 0);
    lv_obj_set_style_radius(view, 28, 0);
    lv_obj_set_style_pad_all(view, 0, 0);
    lv_obj_remove_flag(view, LV_OBJ_FLAG_SCROLLABLE);
    show(s);
    if (S->scan_start)
        S->scan_start(view, [S](const std::string& code) {
            if (S->scan_stop) S->scan_stop();
            handle_scan(code);
        });
}

// ----------------------------------------------------------------- main

static void show_main() {
    WgConfig c = saved();
    lv_obj_t* s = screen();
    header(s, "WireGuard VPN", [] { open_settings(); });
    lv_obj_t* ct = content(s);

    lv_obj_t* k = card(ct);
    lv_obj_t* st = wrap_label(k, "", &t5_font_28, MUTED);
    status_text(st);
    lv_timer_t* t = lv_timer_create([](lv_timer_t* t) { status_text((lv_obj_t*)lv_timer_get_user_data(t)); }, 1000, st);
    lv_obj_add_event_cb(
        s, [](lv_event_t* e) { lv_timer_delete((lv_timer_t*)lv_event_get_user_data(e)); }, LV_EVENT_DELETE, t);

    if (!c.has_server()) {
        wrap_label(k,
                   "Reach your own server (relays, Cashu mint, FIPS daemon) privately from any Wi-Fi. Make a key "
                   "here and add it to your server, or scan a full config from the server.",
                   &t5_font_24, MUTED);
        button(ct, "Make a key on this Tab5", WGC, [] { show_key(); });
        button(ct, "Scan a config", CARD2, [] { vpn_scan(); });
        if (wg_key_ok(c.private_key))
            button(ct, "Forget the key", BAD, [] {
                if (H.forget) H.forget();
                show_main();
            });
        show(s);
        return;
    }

    label(k, "Server", &t5_font_24, MUTED);
    label(k, c.host + ":" + std::to_string(c.port), &t5_font_28, TEXT);
    label(k, "This Tab5 in the tunnel", &t5_font_24, MUTED);
    label(k, c.address, &t5_font_28, TEXT);
    label(k, "Goes through the tunnel", &t5_font_24, MUTED);
    wrap_label(k, routes_text(c), &t5_font_28, TEXT);

    if (wg_full_tunnel(c)) {
        lv_obj_t* r = card(ct);
        lv_obj_t* row = lv_obj_create(r);
        lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(row, 0, 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_pad_all(row, 0, 0);
        lv_obj_t* l = label(row, "Block traffic if the tunnel drops", &t5_font_28, TEXT);
        lv_obj_set_width(l, 480);
        lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
        lv_obj_t* sw = lv_switch_create(row);
        lv_obj_set_size(sw, 100, 54);
        lv_obj_align(sw, LV_ALIGN_RIGHT_MID, 0, 0);
        if (c.block_if_down) lv_obj_add_state(sw, LV_STATE_CHECKED);
        lv_obj_set_style_bg_color(sw, WGC, LV_PART_INDICATOR | LV_STATE_CHECKED);
        on_click(sw, [sw] {
            WgConfig n = saved();
            n.block_if_down = lv_obj_has_state(sw, LV_STATE_CHECKED);
            save_or_toast(n);
        });
        wrap_label(r, "Nothing leaves over plain Wi-Fi while the tunnel is down.", &t5_font_24, MUTED);
    }

    button(ct, c.enabled ? "Turn off" : "Turn on", c.enabled ? CARD2 : WGC, [] {
        WgConfig n = saved();
        n.enabled = !n.enabled;
        save_or_toast(n);
        show_main();
    });
    button(ct, "This Tab5's key", CARD2, [] { show_key(); });
    button(ct, "Scan a new config", CARD2, [] { vpn_scan(); });
    button(ct, "Forget this tunnel", BAD, [] {
        if (H.forget) H.forget();
        toast("Tunnel forgotten");
        show_main();
    });
    show(s);
}

void vpn_show(const VpnHooks& h) {
    H = h;
    show_main();
}

}  // namespace t5
