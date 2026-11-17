// Market-stall till: amount keypad, Lightning (via the trader's NWC wallet),
// Cashu ecash (swapped at the mint), signed receipts and sales history.
#include <cstdio>
#include <ctime>
#include <thread>

#include "t5/cashu.h"
#include "t5/nip19.h"
#include "t5/platform.h"
#include "t5till.h"
#include "t5ui.h"

namespace t5 {

using namespace ui;

static const lv_color_t ORANGE = lv_color_hex(0xF7931A);
static const lv_color_t PURPLE = lv_color_hex(0x8E44AD);

static Till* T = nullptr;
static NwcClient* N = nullptr;
static uint64_t amount = 0;  // what the keypad shows
static uint32_t gen = 0;     // bumps on every screen change; stale callbacks are dropped
static lv_timer_t* poll_t = nullptr;
static lv_timer_t* tick_t = nullptr;
static bool scanning = false;

static void show_main();
static void show_settings();
static void show_history();
static void show_ecash();

static std::string sats(uint64_t v) {
    std::string s = std::to_string(v);
    for (int i = int(s.size()) - 3; i > 0; i -= 3) s.insert(size_t(i), ",");
    return s;
}

static std::string sats_n(uint64_t n) { return sats(n) + (n == 1 ? " sat" : " sats"); }

static std::string host_of(const std::string& url) {
    std::string h = url.substr(url.find("://") == std::string::npos ? 0 : url.find("://") + 3);
    return h.substr(0, h.find('/'));
}

static lv_obj_t* amount_lbl = nullptr;

static void leave() {
    gen++;
    amount_lbl = nullptr;
    if (poll_t) {
        lv_timer_delete(poll_t);
        poll_t = nullptr;
    }
    if (scanning && services()->scan_stop) services()->scan_stop();
    scanning = false;
}

static lv_obj_t* wrap_label(lv_obj_t* p, const std::string& t, const lv_font_t* f, lv_color_t c) {
    lv_obj_t* l = label(p, t, f, c);
    lv_obj_set_width(l, LV_PCT(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    return l;
}

static lv_obj_t* header_icon(lv_obj_t* h, const char* sym, int x, std::function<void()> fn) {
    lv_obj_t* b = lv_button_create(h);
    lv_obj_set_size(b, 88, 72);
    lv_obj_align(b, LV_ALIGN_RIGHT_MID, x, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_t* l = label(b, sym, &lv_font_montserrat_32, TEXT);
    lv_obj_center(l);
    on_click(b, std::move(fn));
    return b;
}

static lv_obj_t* waiting(lv_obj_t* c, const char* text) {
    lv_obj_t* sp = lv_spinner_create(c);
    lv_obj_set_size(sp, 120, 120);
    lv_obj_set_style_arc_color(sp, ACCENT, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(sp, CARD2, 0);
    return wrap_label(c, text, &lv_font_montserrat_28, MUTED);
}

static void show_problem(const std::string& title, const std::string& msg, std::function<void()> retry) {
    leave();
    lv_obj_t* s = screen();
    header(s, title.c_str(), [] { show_main(); });
    lv_obj_t* c = content(s);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t* k = card(c);
    lv_obj_t* i = label(k, LV_SYMBOL_WARNING, &lv_font_montserrat_48, BAD);
    lv_obj_set_style_align(i, LV_ALIGN_CENTER, 0);
    wrap_label(k, msg, &lv_font_montserrat_28, TEXT);
    if (retry) button(c, "Try again", ACCENT, retry);
    button(c, "Back to till", CARD2, [] { show_main(); });
    show(s);
}

// ---------------------------------------------------------------- paid / receipt

static void show_receipt(const Sale& sale) {
    leave();
    lv_obj_t* s = screen();
    header(s, "Receipt", [] { show_history(); });
    lv_obj_t* c = content(s);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    label(c, sats_n(sale.sats), &lv_font_montserrat_40, TEXT);
    if (!sale.receipt.empty()) {
        qr(c, sale.receipt, 600);
        wrap_label(c, "Signed by " + short_npub(services()->signer->user_pubkey()), &lv_font_montserrat_24, MUTED);
    } else {
        wrap_label(c, "Unlock to view the signed receipt.", &lv_font_montserrat_24, MUTED);
    }
    show(s);
}

static void show_paid(const Sale& sale) {
    leave();
    amount = 0;
    lv_obj_t* s = screen();
    header(s, "Paid", [] { show_main(); });
    lv_obj_t* c = content(s);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_top(c, 80, 0);
    lv_obj_t* dot = lv_obj_create(c);
    lv_obj_set_size(dot, 220, 220);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dot, GOOD, 0);
    lv_obj_set_style_border_width(dot, 0, 0);
    lv_obj_remove_flag(dot, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t* tick = label(dot, LV_SYMBOL_OK, &lv_font_montserrat_48, BG);
    lv_obj_center(tick);
    label(c, sats_n(sale.sats), &lv_font_montserrat_48, TEXT);
    std::string how = sale.method == "lightning" ? LV_SYMBOL_CHARGE "  Lightning" : "Ecash  " + host_of(sale.ref);
    label(c, how, &lv_font_montserrat_28, MUTED);
    if (sale.sats > sale.asked) label(c, "Includes " + sats_n(sale.sats - sale.asked) + " extra", &lv_font_montserrat_24, MUTED);
    if (sale.sats < sale.asked) label(c, "Mint fee " + sats_n(sale.asked - sale.sats), &lv_font_montserrat_24, MUTED);
    lv_obj_t* sp = lv_obj_create(c);
    lv_obj_remove_style_all(sp);
    lv_obj_set_size(sp, 10, 60);
    Sale copy = sale;
    button(c, LV_SYMBOL_IMAGE "  Show receipt", CARD2, [copy] { show_receipt(copy); });
    button(c, "New sale", ACCENT, [] { show_main(); });
    show(s);
}

// ---------------------------------------------------------------- Lightning

static void poll_cb(lv_timer_t* t) {
    auto* hash = static_cast<std::string*>(lv_timer_get_user_data(t));
    std::string h = *hash;
    uint64_t asked = amount;
    uint32_t g = gen;
    N->lookup_invoice(h, [g, h, asked](bool ok, const Invoice& inv, const std::string&) {
        if (!ok || !inv.settled) return;
        ui_post([g, h, asked] {
            if (g != gen) return;
            Sale s = T->record(asked, asked, "lightning", h);
            show_paid(s);
        });
    });
}

static void free_hash(lv_event_t* e) { delete static_cast<std::string*>(lv_event_get_user_data(e)); }

static void show_lightning() {
    if (!N->configured()) {
        toast("Connect your Lightning wallet first");
        show_settings();
        return;
    }
    leave();
    lv_obj_t* s = screen();
    header(s, "Lightning", [] { show_main(); });
    lv_obj_t* c = content(s);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    label(c, sats_n(amount), &lv_font_montserrat_48, TEXT);
    lv_obj_t* box = lv_obj_create(c);
    lv_obj_set_size(box, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(box, 0, 0);
    lv_obj_set_style_border_width(box, 0, 0);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(box, 24, 0);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    waiting(box, "Asking your wallet for an invoice");
    button(c, "Cancel", CARD2, [] { show_main(); });
    show(s);

    uint64_t asked = amount;
    uint32_t g = gen;
    N->make_invoice(asked * 1000, "Market stall sale", [g, box, asked](bool ok, const Invoice& inv, const std::string& err) {
        ui_post([g, box, asked, ok, inv, err] {
            if (g != gen) return;
            if (!ok || inv.bolt11.empty()) {
                show_problem("Lightning", err.empty() ? "Your wallet did not make an invoice" : err, [] { show_lightning(); });
                return;
            }
            lv_obj_clean(box);
            qr(box, "lightning:" + inv.bolt11, 560);
            lv_obj_t* row = lv_obj_create(box);
            lv_obj_set_size(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
            lv_obj_set_style_bg_opa(row, 0, 0);
            lv_obj_set_style_border_width(row, 0, 0);
            lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
            lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            lv_obj_set_style_pad_column(row, 16, 0);
            lv_obj_t* sp = lv_spinner_create(row);
            lv_obj_set_size(sp, 44, 44);
            lv_obj_set_style_arc_width(sp, 6, 0);
            lv_obj_set_style_arc_width(sp, 6, LV_PART_INDICATOR);
            lv_obj_set_style_arc_color(sp, ORANGE, LV_PART_INDICATOR);
            lv_obj_set_style_arc_color(sp, CARD2, 0);
            label(row, "Waiting for payment", &lv_font_montserrat_28, MUTED);
            if (inv.payment_hash.empty()) return;  // wallet can't be polled; trader confirms on their phone
            auto* h = new std::string(inv.payment_hash);
            poll_t = lv_timer_create(poll_cb, 2500, h);
            lv_obj_add_event_cb(box, free_hash, LV_EVENT_DELETE, h);
            (void)asked;
        });
    });
}

// ---------------------------------------------------------------- ecash

static void claim(const cashu::Token& tok, uint64_t asked) {
    leave();
    lv_obj_t* s = screen();
    header(s, "Ecash", nullptr);
    lv_obj_t* c = content(s);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_top(c, 200, 0);
    label(c, sats_n(tok.total()), &lv_font_montserrat_48, TEXT);
    waiting(c, ("Claiming at " + host_of(tok.mint)).c_str());
    show(s);
    uint32_t g = gen;
    std::thread([tok, asked, g] {
        std::vector<cashu::Proof> fresh;
        uint64_t fee = 0;
        std::string err;
        bool ok = cashu::receive(tok, fresh, fee, err);
        ui_post([ok, fresh, fee, err, tok, asked, g] {
            if (ok) {
                T->add_ecash(tok.mint, fresh);
                Sale sale = T->record(tok.total() - fee, asked, "ecash", tok.mint);
                if (g == gen) show_paid(sale);
                else toast("Ecash received: " + sats_n(sale.sats));
            } else if (g == gen) {
                show_problem("Ecash", err, nullptr);
            }
        });
    }).detach();
}

static void show_trust(const cashu::Token& tok, uint64_t asked) {
    leave();
    lv_obj_t* s = screen();
    header(s, "New mint", [] { show_ecash(); });
    lv_obj_t* c = content(s);
    lv_obj_t* k = card(c);
    label(k, host_of(tok.mint), &lv_font_montserrat_32, TEXT);
    lv_obj_t* l = label(k, "Only accept ecash from mints you trust. The ecash is only as good as the mint.",
                        &lv_font_montserrat_24, MUTED);
    lv_obj_set_width(l, LV_PCT(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    button(c, "Trust and accept", ACCENT, [tok, asked] {
        T->trust_mint(tok.mint, true);
        claim(tok, asked);
    });
    button(c, "Cancel", CARD2, [] { show_main(); });
    show(s);
}

static void on_ecash_code(const std::string& code) {
    if (services()->scan_stop) services()->scan_stop();
    scanning = false;
    cashu::Token tok;
    std::string err;
    uint64_t asked = amount;
    if (!cashu::decode_token(code, tok, err)) {
        toast(err);
        show_ecash();
        return;
    }
    if (tok.total() < asked) {
        toast("Token is " + sats(tok.total()) + " sats. Sale is " + sats(asked) + ".");
        show_ecash();
        return;
    }
    if (!T->trusted_mints().count(tok.mint)) show_trust(tok, asked);
    else claim(tok, asked);
}

static void show_ecash() {
    leave();
    lv_obj_t* s = screen();
    header(s, "Ecash", [] { show_main(); });
    lv_obj_t* c = content(s);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    label(c, sats_n(amount), &lv_font_montserrat_48, TEXT);
    wrap_label(c, "Scan the customer's ecash QR", &lv_font_montserrat_28, MUTED);
    lv_obj_t* view = lv_obj_create(c);
    lv_obj_set_size(view, LV_PCT(100), 700);
    lv_obj_set_style_bg_color(view, lv_color_black(), 0);
    lv_obj_set_style_border_width(view, 0, 0);
    lv_obj_set_style_radius(view, 28, 0);
    lv_obj_set_style_pad_all(view, 0, 0);
    lv_obj_remove_flag(view, LV_OBJ_FLAG_SCROLLABLE);
    show(s);
    if (services()->scan_start) {
        scanning = true;
        services()->scan_start(view, [](const std::string& code) { on_ecash_code(code); });
    }
}

// ---------------------------------------------------------------- settings

static void show_wallet_scan() {
    leave();
    lv_obj_t* s = screen();
    header(s, "Wallet code", [] { show_settings(); });
    lv_obj_t* c = content(s);
    wrap_label(c, "In your wallet, add a Nostr Wallet Connect app with \"receive\" only, then scan its QR.",
               &lv_font_montserrat_24, MUTED);
    lv_obj_t* view = lv_obj_create(c);
    lv_obj_set_size(view, LV_PCT(100), 700);
    lv_obj_set_style_bg_color(view, lv_color_black(), 0);
    lv_obj_set_style_border_width(view, 0, 0);
    lv_obj_set_style_radius(view, 28, 0);
    lv_obj_set_style_pad_all(view, 0, 0);
    lv_obj_remove_flag(view, LV_OBJ_FLAG_SCROLLABLE);
    show(s);
    if (services()->scan_start) {
        scanning = true;
        services()->scan_start(view, [](const std::string& code) {
            if (services()->scan_stop) services()->scan_stop();
            scanning = false;
            std::string err;
            if (!N->configure(code, err)) {
                toast(err);
                show_wallet_scan();
                return;
            }
            T->set_nwc_uri(code);
            toast("Wallet connected");
            show_settings();
        });
    }
}

static void show_move_ecash(const std::string& mint) {
    leave();
    cashu::Token t = T->ecash_token(mint);
    std::string tok;
    if (t.proofs.empty() || !cashu::encode_token_v4(t, tok)) {
        show_settings();
        return;
    }
    lv_obj_t* s = screen();
    header(s, "Move ecash", [] { show_settings(); });
    lv_obj_t* c = content(s);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    label(c, sats_n(t.total()), &lv_font_montserrat_48, TEXT);
    wrap_label(c, "Scan with your Cashu wallet", &lv_font_montserrat_28, MUTED);
    qr(c, tok, 620);
    auto armed = std::make_shared<bool>(false);
    lv_obj_t* b = button(c, "I've received it", CARD2, nullptr);
    lv_obj_t* bl = lv_obj_get_child(b, 0);
    on_click(b, [armed, b, bl, mint] {
        if (!*armed) {
            *armed = true;
            lv_obj_set_style_bg_color(b, BAD, 0);
            lv_label_set_text(bl, "Tap again to remove from Tab5");
            return;
        }
        T->drop_ecash(mint);
        toast("Removed from this Tab5");
        show_settings();
    });
    show(s);
}

static void show_settings() {
    leave();
    lv_obj_t* s = screen();
    header(s, "Till settings", [] { show_main(); });
    lv_obj_t* c = content(s);

    lv_obj_t* k = card(c);
    label(k, LV_SYMBOL_CHARGE "  Lightning wallet", &lv_font_montserrat_28, TEXT);
    std::string st = N->configured() ? std::string(N->connected() ? "Connected via " : "Connecting to ") + N->relay_host()
                                     : "Not connected";
    label(k, st, &lv_font_montserrat_24, N->configured() ? GOOD : MUTED);
    button(k, N->configured() ? "Scan a new wallet code" : "Scan wallet code", N->configured() ? CARD2 : ACCENT,
           [] { show_wallet_scan(); });
    if (N->configured())
        button(k, "Disconnect", CARD2, [] {
            N->clear();
            T->set_nwc_uri("");
            show_settings();
        });

    lv_obj_t* e = card(c);
    label(e, "Ecash on this Tab5", &lv_font_montserrat_28, TEXT);
    auto held = T->ecash_by_mint();
    if (held.empty()) label(e, "None", &lv_font_montserrat_24, MUTED);
    for (auto& kv : held) {
        std::string m = kv.first;
        label(e, host_of(m) + "   " + sats_n(kv.second), &lv_font_montserrat_24, TEXT);
        button(e, "Move to my wallet", CARD2, [m] { show_move_ecash(m); });
    }

    lv_obj_t* tm = card(c);
    label(tm, "Trusted mints", &lv_font_montserrat_28, TEXT);
    auto mints = T->trusted_mints();
    if (mints.empty()) label(tm, "You'll be asked the first time.", &lv_font_montserrat_24, MUTED);
    for (auto& m : mints) {
        std::string mm = m;
        lv_obj_t* row = lv_obj_create(tm);
        lv_obj_set_size(row, LV_PCT(100), 80);
        lv_obj_set_style_bg_opa(row, 0, 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_pad_all(row, 0, 0);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_t* l = label(row, host_of(m), &lv_font_montserrat_24, TEXT);
        lv_obj_align(l, LV_ALIGN_LEFT_MID, 0, 0);
        lv_obj_t* rb = lv_button_create(row);
        lv_obj_set_size(rb, 150, 64);
        lv_obj_align(rb, LV_ALIGN_RIGHT_MID, 0, 0);
        lv_obj_set_style_bg_color(rb, CARD2, 0);
        lv_obj_set_style_shadow_width(rb, 0, 0);
        lv_obj_set_style_radius(rb, 20, 0);
        lv_obj_t* rl = label(rb, "Remove", &lv_font_montserrat_24, TEXT);
        lv_obj_center(rl);
        on_click(rb, [mm] {
            T->trust_mint(mm, false);
            show_settings();
        });
    }
    show(s);
}

// ---------------------------------------------------------------- history

static void show_history() {
    leave();
    lv_obj_t* s = screen();
    header(s, "Sales", [] { show_main(); });
    lv_obj_t* c = content(s);
    time_t now = time(nullptr);
    struct tm lt;
    localtime_r(&now, &lt);
    lt.tm_hour = lt.tm_min = lt.tm_sec = 0;
    int64_t midnight = int64_t(mktime(&lt));
    auto all = T->sales();
    int today_n = 0;
    for (auto& x : all)
        if (x.at >= midnight) today_n++;
    lv_obj_t* k = card(c);
    label(k, "Today", &lv_font_montserrat_24, MUTED);
    label(k, sats_n(T->total_since(midnight)), &lv_font_montserrat_48, TEXT);
    label(k, std::to_string(today_n) + (today_n == 1 ? " sale" : " sales"), &lv_font_montserrat_24, MUTED);
    if (all.empty()) wrap_label(c, "No sales yet", &lv_font_montserrat_28, MUTED);
    for (auto& x : all) {
        Sale sale = x;
        lv_obj_t* row = lv_button_create(c);
        lv_obj_set_size(row, LV_PCT(100), 100);
        lv_obj_set_style_bg_color(row, CARD, 0);
        lv_obj_set_style_radius(row, 24, 0);
        lv_obj_set_style_shadow_width(row, 0, 0);
        char tbuf[32];
        time_t at = time_t(sale.at);
        struct tm st;
        localtime_r(&at, &st);
        strftime(tbuf, sizeof tbuf, sale.at >= midnight ? "%H:%M" : "%d %b", &st);
        lv_obj_t* tl = label(row, tbuf, &lv_font_montserrat_24, MUTED);
        lv_obj_align(tl, LV_ALIGN_LEFT_MID, 8, 0);
        lv_obj_t* ml = label(row, sale.method == "lightning" ? LV_SYMBOL_CHARGE : "e", &lv_font_montserrat_28,
                             sale.method == "lightning" ? ORANGE : PURPLE);
        lv_obj_align(ml, LV_ALIGN_LEFT_MID, 130, 0);
        lv_obj_t* al = label(row, sats_n(sale.sats), &lv_font_montserrat_28, TEXT);
        lv_obj_align(al, LV_ALIGN_RIGHT_MID, -8, 0);
        on_click(row, [sale] { show_receipt(sale); });
    }
    show(s);
}

// ---------------------------------------------------------------- main

static void show_main() {
    leave();
    lv_obj_t* s = screen();
    lv_obj_t* h = header(s, "Till", [] {
        leave();
        go_home();
    });
    header_icon(h, LV_SYMBOL_SETTINGS, -8, [] { show_settings(); });
    header_icon(h, LV_SYMBOL_LIST, -100, [] { show_history(); });

    amount_lbl = label(s, sats(amount), &lv_font_montserrat_48, TEXT);
    lv_obj_set_style_transform_scale(amount_lbl, 384, 0);  // 1.5x
    lv_obj_align(amount_lbl, LV_ALIGN_TOP_MID, 0, 160);
    lv_obj_t* unit = label(s, "sats", &lv_font_montserrat_28, MUTED);
    lv_obj_align(unit, LV_ALIGN_TOP_MID, 0, 250);

    std::string chip = N->configured() ? LV_SYMBOL_CHARGE " Wallet ready" : LV_SYMBOL_CHARGE " No wallet";
    uint64_t bal = T->ecash_balance();
    if (bal) chip += "     Ecash " + sats(bal);
    lv_obj_t* st = label(s, chip, &lv_font_montserrat_24, N->configured() ? GOOD : MUTED);
    lv_obj_align(st, LV_ALIGN_TOP_MID, 0, 310);

    static const char* map[] = {"1", "2", "3", "\n", "4", "5", "6", "\n", "7", "8", "9", "\n",
                                "00", "0", LV_SYMBOL_BACKSPACE, ""};
    lv_obj_t* kp = keypad(s, map, [](const char* key) {
        std::string k = key;
        if (k == LV_SYMBOL_BACKSPACE) amount /= 10;
        else if (amount < 1000000) amount = k == "00" ? amount * 100 : amount * 10 + uint64_t(k[0] - '0');
        if (amount > 100000000) amount = 100000000;
        if (amount_lbl) lv_label_set_text(amount_lbl, sats(amount).c_str());
    });
    lv_obj_set_size(kp, 640, 560);
    lv_obj_align(kp, LV_ALIGN_TOP_MID, 0, 380);

    lv_obj_t* row = lv_obj_create(s);
    lv_obj_set_size(row, 656, 130);
    lv_obj_align(row, LV_ALIGN_TOP_MID, 0, 990);
    lv_obj_set_style_bg_opa(row, 0, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    auto pay = [&](const char* text, lv_color_t col, lv_align_t al, std::function<void()> fn) {
        lv_obj_t* b = lv_button_create(row);
        lv_obj_set_size(b, 316, 120);
        lv_obj_align(b, al, 0, 0);
        lv_obj_set_style_bg_color(b, col, 0);
        lv_obj_set_style_radius(b, 28, 0);
        lv_obj_set_style_shadow_width(b, 0, 0);
        lv_obj_t* l = label(b, text, &lv_font_montserrat_32, TEXT);
        lv_obj_center(l);
        on_click(b, std::move(fn));
    };
    pay(LV_SYMBOL_CHARGE " Lightning", ORANGE, LV_ALIGN_LEFT_MID, [] {
        if (!amount) return toast("Enter an amount");
        show_lightning();
    });
    pay("Ecash", PURPLE, LV_ALIGN_RIGHT_MID, [] {
        if (!amount) return toast("Enter an amount");
        show_ecash();
    });
    show(s);
}

static void tick_cb(lv_timer_t*) {
    if (N) N->tick();
}

void till_open(Till& till, NwcClient& nwc) {
    T = &till;
    N = &nwc;
    if (!T->loaded() && !T->load()) {
        toast("Unlock first");
        return;
    }
    if (!tick_t) tick_t = lv_timer_create(tick_cb, 1000, nullptr);
    show_main();
}

void till_unlocked(Till& till, NwcClient& nwc) {
    T = &till;
    N = &nwc;
    if (!till.load()) return;
    std::string uri = till.nwc_uri(), err;
    if (!uri.empty() && !nwc.configured()) nwc.configure(uri, err);
}

void till_locked(Till& till, NwcClient& nwc) {
    leave();
    amount = 0;
    amount_lbl = nullptr;
    nwc.clear();
    till.unload();
}

}  // namespace t5
