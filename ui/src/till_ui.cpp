// Market stall till screens: enter a price, take Lightning or Cashu ecash,
// show a signed receipt. Network work runs on worker threads; results come
// back through ui_post and are dropped if the user has moved to another screen.
#include <cmath>
#include <cstdio>
#include <ctime>
#include <thread>

#include "t5/cashu.h"
#include "t5/platform.h"
#include "t5/till.h"
#include "t5ui.h"
#include "till_ui.h"

namespace t5 {

using namespace ui;

static Till* T = nullptr;
static uint32_t gen = 0;  // bumped on every screen change

static const lv_color_t LN = lv_color_hex(0xF7931A);
static const lv_color_t ECASH = lv_color_hex(0x8E44AD);

// Runs `work` on a worker thread, then `done` on the UI thread if the same
// screen is still showing.
static void bg(std::function<void()> work, std::function<void()> done) {
    uint32_t g = gen;
    std::thread([work, done, g] {
        work();
        ui_post([done, g] {
            if (g == gen && done) done();
        });
    }).detach();
}

static void show_screen(lv_obj_t* s) {
    gen++;
    show(s);
}

static lv_obj_t* wrap_label(lv_obj_t* p, const std::string& t, const lv_font_t* f, lv_color_t c) {
    lv_obj_t* l = label(p, t, f, c);
    lv_obj_set_width(l, LV_PCT(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    return l;
}

static lv_obj_t* busy(lv_obj_t* parent, const std::string& text) {
    lv_obj_t* k = card(parent);
    lv_obj_set_flex_align(k, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t* sp = lv_spinner_create(k);
    lv_obj_set_size(sp, 96, 96);
    lv_obj_set_style_arc_color(sp, ACCENT, LV_PART_INDICATOR);
    lv_obj_t* l = wrap_label(k, text, &t5_font_28, TEXT);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    return l;
}

static std::string fiat_of(uint64_t sats, double price, const std::string& cur) {
    if (cur.empty() || price <= 0) return "";
    return format_fiat(double(sats) * price / 1e8, cur);
}

static std::string time_str(int64_t t) {
    time_t tt = time_t(t);
    struct tm tmv;
    localtime_r(&tt, &tmv);
    char b[32];
    strftime(b, sizeof b, "%d %b %H:%M", &tmv);
    return b;
}

// ---------------------------------------------------------------- forward decls

static void show_till_main();
static void show_till_settings();
static void show_ecash(bool check = true);
static void show_sales();
static void show_receipt(const Sale& s, std::function<void()> back);

// ---------------------------------------------------------------- entry state

struct Entry {
    std::string digits;   // what was typed
    bool fiat = true;     // typing in the stall's currency (else sats)
    double price = 0;     // 1 BTC in the stall currency (0 = unknown)
    uint64_t sats() const {
        if (digits.empty()) return 0;
        double v = std::atof(digits.c_str());
        if (!fiat) return uint64_t(v);
        if (price <= 0) return 0;
        return uint64_t(std::llround(v / price * 1e8));
    }
};
static Entry entry;

static void refresh_price(std::function<void()> then) {
    std::string cur = T->settings().currency;
    if (cur.empty()) return;
    auto* out = new double(0);
    bg([cur, out] {
        std::string err;
        T->btc_price(cur, *out, err);
    },
       [out, then] {
           if (*out > 0) entry.price = *out;
           delete out;
           if (then) then();
       });
}

// ---------------------------------------------------------------- paid

static void show_paid(const Sale& sale, const std::string& extra) {
    lv_obj_t* s = screen();
    header(s, "Paid", [] { show_till_main(); });
    lv_obj_t* c = content(s);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t* tick = lv_obj_create(c);
    lv_obj_set_size(tick, 220, 220);
    lv_obj_set_style_radius(tick, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(tick, GOOD, 0);
    lv_obj_set_style_border_width(tick, 0, 0);
    lv_obj_remove_flag(tick, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t* tl = label(tick, LV_SYMBOL_OK, &lv_font_montserrat_48, TEXT);
    lv_obj_center(tl);
    label(c, format_sats(sale.sats), &t5_font_48, TEXT);
    if (!sale.fiat.empty()) label(c, sale.fiat, &t5_font_32, MUTED);
    label(c, sale.method == "lightning" ? "Paid by Lightning" : "Paid in Cashu ecash", &t5_font_28, MUTED);
    if (!extra.empty()) {
        lv_obj_t* l = wrap_label(c, extra, &t5_font_24, MUTED);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    }
    Sale copy = sale;
    button(c, LV_SYMBOL_IMAGE "  Show receipt", CARD2, [copy] { show_receipt(copy, [] { show_till_main(); }); });
    button(c, "New sale", ACCENT, [] {
        entry.digits.clear();
        show_till_main();
    });
    show_screen(s);
}

static void finish_sale(uint64_t sats, const std::string& method, const std::string& ref, const std::string& extra) {
    std::string fiat = fiat_of(sats, entry.price, T->settings().currency);
    Sale sale;
    std::string err;
    if (!T->record_sale(sats, method, fiat, ref, sale, err)) {
        toast("Paid, but " + err);
        sale.sats = sats;
        sale.method = method;
        sale.fiat = fiat;
    }
    entry.digits.clear();
    show_paid(sale, extra);
}

static void show_receipt(const Sale& sale, std::function<void()> back) {
    lv_obj_t* s = screen();
    header(s, "Receipt", back);
    lv_obj_t* c = content(s);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    if (!sale.receipt.empty()) qr(c, sale.receipt, 560);
    label(c, format_sats(sale.sats) + (sale.fiat.empty() ? "" : "  " + sale.fiat), &t5_font_32, TEXT);
    if (sale.at) label(c, time_str(sale.at), &t5_font_24, MUTED);
    wrap_label(c,
               "A signed Nostr note from this stall. The customer can scan it to keep a receipt anyone can check. "
               "It is not posted anywhere.",
               &t5_font_24, MUTED);
    show_screen(s);
}

// ---------------------------------------------------------------- Lightning

struct LnState {
    NwcInvoice inv;
    bool checking = false;
    bool done = false;
    uint64_t started = 0;
};

static void show_lightning(uint64_t sats) {
    if (!T->wallet_connected()) {
        toast("Connect the stall's Lightning wallet first");
        show_till_settings();
        return;
    }
    lv_obj_t* s = screen();
    header(s, "Lightning", [] { show_till_main(); });
    lv_obj_t* c = content(s);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t* status = busy(c, "Asking your wallet for an invoice...");
    show_screen(s);
    auto st = std::make_shared<LnState>();
    auto err = std::make_shared<std::string>();
    std::string memo = T->settings().stall_name;
    bg([st, err, sats, memo] { T->nwc().make_invoice(sats * 1000, memo, st->inv, *err); },
       [st, err, sats, c, status] {
           if (st->inv.bolt11.empty()) {
               lv_label_set_text(status, ("Could not make an invoice: " + *err).c_str());
               button(c, "Try again", ACCENT, [sats] { show_lightning(sats); });
               return;
           }
           lv_obj_clean(c);
           std::string up = st->inv.bolt11;
           for (auto& ch : up) ch = char(toupper(ch));
           qr(c, "lightning:" + up, 600);
           label(c, format_sats(sats), &t5_font_48, TEXT);
           std::string f = fiat_of(sats, entry.price, T->settings().currency);
           if (!f.empty()) label(c, f, &t5_font_32, MUTED);
           lv_obj_t* wait = label(c, "Waiting for payment...", &t5_font_28, MUTED);
           button(c, "Cancel", CARD2, [] { show_till_main(); });
           st->started = platform_millis();
           // Poll the wallet every 2.5 s. The timer is deleted with the screen.
           lv_timer_t* t = lv_timer_create(
               [](lv_timer_t* tm) {
                   auto* sp = static_cast<std::shared_ptr<LnState>*>(lv_timer_get_user_data(tm));
                   auto st = *sp;
                   touch();
                   if (st->checking || st->done) return;
                   if (platform_millis() - st->started > 10 * 60 * 1000) {
                       st->done = true;
                       toast("Invoice expired");
                       show_till_main();
                       return;
                   }
                   st->checking = true;
                   auto r = std::make_shared<NwcInvoice>(st->inv);
                   bg([r] {
                       std::string e;
                       T->nwc().lookup_invoice(r->payment_hash, *r, e, 10000);
                   },
                      [st, r] {
                          st->checking = false;
                          if (r->paid && !st->done) {
                              st->done = true;
                              finish_sale(r->amount_msat / 1000 ? r->amount_msat / 1000 : st->inv.amount_msat / 1000,
                                          "lightning", st->inv.payment_hash, "");
                          }
                      });
               },
               2500, new std::shared_ptr<LnState>(st));
           (void)wait;
           lv_obj_add_event_cb(
               c,
               [](lv_event_t* e) {
                   auto* t = static_cast<lv_timer_t*>(lv_event_get_user_data(e));
                   delete static_cast<std::shared_ptr<LnState>*>(lv_timer_get_user_data(t));
                   lv_timer_delete(t);
               },
               LV_EVENT_DELETE, t);
       });
}

// ---------------------------------------------------------------- ecash

static void receive_ecash(const cashu::Token& tok, uint64_t sats);

static void confirm_mint(const cashu::Token& tok, uint64_t sats) {
    lv_obj_t* s = screen();
    header(s, "New mint", [] { show_till_main(); });
    lv_obj_t* c = content(s);
    lv_obj_t* k = card(c);
    label(k, "Accept ecash from this mint?", &t5_font_32, TEXT);
    wrap_label(k, tok.mint, &t5_font_28, ACCENT);
    wrap_label(k,
               "Ecash is only as good as the mint that issued it. Only accept mints you trust to pay out.",
               &t5_font_24, MUTED);
    button(c, "Accept and remember", GOOD, [tok, sats] {
        T->trust_mint(tok.mint);
        receive_ecash(tok, sats);
    });
    button(c, "Accept this once", CARD2, [tok, sats] { receive_ecash(tok, sats); });
    button(c, "Refuse", BAD, [] { show_till_main(); });
    show_screen(s);
}

static void receive_ecash(const cashu::Token& tok, uint64_t sats) {
    lv_obj_t* s = screen();
    header(s, "Ecash", nullptr);
    lv_obj_t* c = content(s);
    lv_obj_t* status = busy(c, "Checking the ecash with the mint...");
    show_screen(s);
    auto got = std::make_shared<uint64_t>(0);
    auto err = std::make_shared<std::string>();
    auto ok = std::make_shared<bool>(false);
    bg([tok, got, err, ok] { *ok = T->receive_token(tok, *got, *err); },
       [c, status, got, err, ok, sats, tok] {
           if (!*ok) {
               lv_label_set_text(status, ("Not accepted: " + *err).c_str());
               button(c, "Back to till", ACCENT, [] { show_till_main(); });
               return;
           }
           std::string extra;
           if (sats && *got < sats)
               extra = "Short by " + format_sats(sats - *got) + ". Ask for the rest.";
           else if (sats && *got > sats)
               extra = format_sats(*got - sats) + " more than the price (kept as a tip).";
           if (tok.total() > *got) extra += (extra.empty() ? "" : " ") + format_sats(tok.total() - *got) + " mint fee.";
           finish_sale(*got, "ecash", tok.mint, extra);
       });
}

static void handle_token(const std::string& code, uint64_t sats) {
    UiServices* S = services();
    if (S->scan_stop) S->scan_stop();
    cashu::Token tok;
    std::string err;
    if (!cashu::looks_like_token(code)) {
        toast(code.rfind("lnbc", 0) == 0 || code.rfind("lightning:", 0) == 0 ? "That is a Lightning invoice, not ecash"
                                                                            : "Not a Cashu ecash token");
        show_till_main();
        return;
    }
    if (!cashu::decode_token(code, tok, err)) {
        toast(err);
        show_till_main();
        return;
    }
    if (sats && tok.total() < sats) {
        toast("Token is " + format_sats(tok.total()) + ", the price is " + format_sats(sats));
        show_till_main();
        return;
    }
    if (!T->mint_trusted(tok.mint))
        confirm_mint(tok, sats);
    else
        receive_ecash(tok, sats);
}

static void show_scan_ecash(uint64_t sats) {
    UiServices* S = services();
    lv_obj_t* s = screen();
    header(s, "Ecash", [S] {
        if (S->scan_stop) S->scan_stop();
        show_till_main();
    });
    lv_obj_t* c = content(s);
    std::string ask = sats ? "Ask the customer to show a Cashu token for " + format_sats(sats) + "."
                           : "Scan the customer's Cashu token.";
    wrap_label(c, ask, &t5_font_28, TEXT);
    lv_obj_t* view = lv_obj_create(c);
    lv_obj_set_size(view, LV_PCT(100), 700);
    lv_obj_set_style_bg_color(view, lv_color_black(), 0);
    lv_obj_set_style_border_width(view, 0, 0);
    lv_obj_set_style_radius(view, 28, 0);
    lv_obj_set_style_pad_all(view, 0, 0);
    lv_obj_remove_flag(view, LV_OBJ_FLAG_SCROLLABLE);
    show_screen(s);
    if (S->scan_start) S->scan_start(view, [sats](const std::string& code) { handle_token(code, sats); });
}

// ---------------------------------------------------------------- main till

static void show_till_main() {
    TillSettings cfg = T->settings();
    if (cfg.currency.empty()) entry.fiat = false;
    lv_obj_t* s = screen();
    lv_obj_t* h = header(s, cfg.stall_name.c_str(), [] { go_home(); });
    lv_obj_t* gear = lv_button_create(h);
    lv_obj_set_size(gear, 96, 72);
    lv_obj_align(gear, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_style_bg_opa(gear, LV_OPA_TRANSP, 0);
    lv_obj_set_style_shadow_width(gear, 0, 0);
    lv_obj_center(label(gear, LV_SYMBOL_SETTINGS, &lv_font_montserrat_32, ACCENT));
    on_click(gear, [] { show_till_settings(); });

    lv_obj_t* c = content(s);
    lv_obj_set_style_pad_row(c, 18, 0);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);

    // Amount display; tap to switch between the stall currency and sats.
    lv_obj_t* disp = card(c);
    lv_obj_set_height(disp, 220);
    lv_obj_set_flex_align(disp, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t* big = label(disp, "", &t5_font_80, TEXT);
    lv_obj_t* small = label(disp, "", &t5_font_28, MUTED);
    auto redraw = [big, small, cfg] {
        std::string d = entry.digits.empty() ? "0" : entry.digits;
        uint64_t sats = entry.sats();
        if (entry.fiat) {
            std::string sym = format_fiat(0, cfg.currency);
            sym = sym.substr(0, sym.find('0'));
            lv_label_set_text(big, (sym + d).c_str());
            lv_label_set_text(small, entry.price > 0 ? ("\xE2\x89\x88 " + format_sats(sats)).c_str()
                                                     : "Getting the Bitcoin price...");
        } else {
            lv_label_set_text(big, (d + " sats").c_str());
            std::string f = fiat_of(sats, entry.price, cfg.currency);
            lv_label_set_text(small, f.empty() ? "" : ("\xE2\x89\x88 " + f).c_str());
        }
    };
    redraw();
    if (!cfg.currency.empty())
        on_click(disp, [redraw] {
            uint64_t sats = entry.sats();
            entry.fiat = !entry.fiat;
            entry.digits.clear();
            if (sats) {
                if (entry.fiat) {
                    char b[32];
                    snprintf(b, sizeof b, "%.2f", double(sats) * entry.price / 1e8);
                    entry.digits = b;
                } else {
                    entry.digits = std::to_string(sats);
                }
            }
            redraw();
        });

    static const char* map[] = {"1", "2", "3", "\n", "4", "5", "6", "\n", "7", "8", "9", "\n",
                                ".", "0", LV_SYMBOL_BACKSPACE, ""};
    lv_obj_t* kp = keypad(c, map, [redraw](const char* k) {
        std::string key = k;
        std::string& d = entry.digits;
        if (key == LV_SYMBOL_BACKSPACE) {
            if (!d.empty()) d.pop_back();
        } else if (key == ".") {
            if (entry.fiat && d.find('.') == std::string::npos) d += d.empty() ? "0." : ".";
        } else if (d.size() < 9) {
            size_t dot = d.find('.');
            if (dot != std::string::npos && d.size() - dot > 2) return;  // two decimals
            if (d == "0") d.clear();
            d += key;
        }
        redraw();
    });
    lv_obj_set_size(kp, LV_PCT(100), 480);
    lv_obj_set_style_text_font(kp, &t5_font_48, LV_PART_ITEMS);

    lv_obj_t* row = lv_obj_create(c);
    lv_obj_set_size(row, LV_PCT(100), 110);
    lv_obj_set_style_bg_opa(row, 0, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_style_pad_column(row, 20, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    auto charge = [](bool ln) {
        uint64_t sats = entry.sats();
        if (ln && sats == 0) {
            toast(entry.fiat && entry.price <= 0 ? "Waiting for the Bitcoin price" : "Type the price first");
            return;
        }
        if (ln)
            show_lightning(sats);
        else
            show_scan_ecash(sats);
    };
    lv_obj_t* b1 = button(row, LV_SYMBOL_CHARGE " Lightning", LN, [charge] { charge(true); });
    lv_obj_set_flex_grow(b1, 1);
    lv_obj_t* b2 = button(row, LV_SYMBOL_IMAGE " Ecash", ECASH, [charge] { charge(false); });
    lv_obj_set_flex_grow(b2, 1);

    lv_obj_t* foot = lv_obj_create(c);
    lv_obj_set_size(foot, LV_PCT(100), 90);
    lv_obj_set_style_bg_opa(foot, 0, 0);
    lv_obj_set_style_border_width(foot, 0, 0);
    lv_obj_set_style_pad_all(foot, 0, 0);
    lv_obj_set_style_pad_column(foot, 20, 0);
    lv_obj_set_flex_flow(foot, LV_FLEX_FLOW_ROW);
    lv_obj_remove_flag(foot, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t* f1 = button(foot, ("Today " + format_sats(T->takings_today())).c_str(), CARD, [] { show_sales(); });
    lv_obj_set_flex_grow(f1, 1);
    lv_obj_set_height(f1, 90);
    lv_obj_t* f2 = button(foot, ("Ecash " + format_sats(T->ecash_balance())).c_str(), CARD, [] { show_ecash(); });
    lv_obj_set_flex_grow(f2, 1);
    lv_obj_set_height(f2, 90);
    for (lv_obj_t* b : {f1, f2}) lv_obj_set_style_text_font(lv_obj_get_child(b, 0), &t5_font_24, 0);

    show_screen(s);
    refresh_price([redraw] { redraw(); });
    if (T->has_pending()) {
        auto got = std::make_shared<uint64_t>(0);
        bg([got] {
            std::string e;
            T->recover_pending(*got, e);
        },
           [got] {
               if (*got) toast("Finished an earlier ecash payment: " + format_sats(*got));
           });
    }
}

// ---------------------------------------------------------------- sales and ecash

static void show_sales() {
    lv_obj_t* s = screen();
    header(s, "Sales", [] { show_till_main(); });
    lv_obj_t* c = content(s);
    lv_obj_t* k = card(c);
    label(k, "Today", &t5_font_24, MUTED);
    label(k, format_sats(T->takings_today()), &t5_font_48, TEXT);
    auto list = T->sales();
    if (list.empty()) wrap_label(c, "No sales yet.", &t5_font_28, MUTED);
    for (size_t i = 0; i < list.size() && i < 60; i++) {
        Sale sale = list[i];
        lv_obj_t* r = card(c);
        lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(r, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_t* left = label(r, time_str(sale.at) + "\n" + (sale.method == "lightning" ? "Lightning" : "Ecash"),
                               &t5_font_24, MUTED);
        (void)left;
        label(r, format_sats(sale.sats) + (sale.fiat.empty() ? "" : "\n" + sale.fiat), &t5_font_28, TEXT);
        lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
        on_click(r, [sale] { show_receipt(sale, [] { show_sales(); }); });
    }
    show_screen(s);
}

static void show_token_qr(const ExportedToken& x) {
    lv_obj_t* s = screen();
    header(s, "Send to your wallet", [] { show_ecash(); });
    lv_obj_t* c = content(s);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    qr(c, x.token, 640);
    label(c, format_sats(x.sats), &t5_font_48, TEXT);
    wrap_label(c,
               "Scan with your own Cashu wallet (for example cashu.me or Minibits) to move the takings off the till. "
               "This code is money: don't let customers photograph it.",
               &t5_font_24, MUTED);
    show_screen(s);
}

static void show_ecash(bool check) {
    lv_obj_t* s = screen();
    header(s, "Ecash", [] { show_till_main(); });
    lv_obj_t* c = content(s);
    auto by = T->ecash_by_mint();
    lv_obj_t* k = card(c);
    label(k, "On this till", &t5_font_24, MUTED);
    label(k, format_sats(T->ecash_balance()), &t5_font_48, TEXT);
    for (auto& m : by) {
        std::string mint = m.first;
        lv_obj_t* r = card(c);
        wrap_label(r, mint, &t5_font_24, MUTED);
        label(r, format_sats(m.second), &t5_font_32, TEXT);
        button(r, "Move to my wallet", ECASH, [mint] {
            std::string tok, err;
            if (!T->export_mint(mint, tok, err)) {
                toast(err);
                return;
            }
            auto list = T->exported();
            if (!list.empty()) show_token_qr(list.front());
        });
    }
    auto ex = T->exported();
    if (!ex.empty()) {
        label(c, "Moved out", &t5_font_28, TEXT);
        lv_obj_t* note = wrap_label(c, "Checking which have been claimed...", &t5_font_24, MUTED);
        for (size_t i = 0; i < ex.size() && i < 20; i++) {
            ExportedToken x = ex[i];
            lv_obj_t* r = card(c);
            lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
            lv_obj_set_flex_align(r, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            label(r, time_str(x.at) + "\n" + format_sats(x.sats), &t5_font_24, TEXT);
            label(r, x.claimed ? "Claimed" : "Not claimed yet", &t5_font_24, x.claimed ? GOOD : ACCENT);
            lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
            on_click(r, [x] { show_token_qr(x); });
        }
        bool any_open = false;
        for (auto& x : ex) any_open |= !x.claimed;
        if (any_open && check)
            bg([] { T->refresh_exported(); }, [] { show_ecash(false); });
        else
            lv_label_set_text(note, "");
    }
    show_screen(s);
}

// ---------------------------------------------------------------- settings

static lv_obj_t* text_field(lv_obj_t* parent, const std::string& value, const char* placeholder) {
    lv_obj_t* ta = lv_textarea_create(parent);
    lv_obj_set_width(ta, LV_PCT(100));
    lv_textarea_set_one_line(ta, true);
    lv_textarea_set_placeholder_text(ta, placeholder);
    lv_textarea_set_text(ta, value.c_str());
    lv_obj_set_style_bg_color(ta, CARD2, 0);
    lv_obj_set_style_text_color(ta, TEXT, 0);
    lv_obj_set_style_text_font(ta, &t5_font_28, 0);
    lv_obj_set_style_border_width(ta, 0, 0);
    lv_obj_set_style_radius(ta, 20, 0);
    return ta;
}

static void show_stall_name() {
    lv_obj_t* s = screen();
    header(s, "Stall name", [] { show_till_settings(); });
    lv_obj_t* c = content(s);
    lv_obj_t* ta = text_field(c, T->settings().stall_name, "Stall name");
    lv_textarea_set_max_length(ta, 40);
    button(c, "Save", ACCENT, [ta] {
        TillSettings cfg = T->settings();
        std::string v = lv_textarea_get_text(ta);
        if (!v.empty()) cfg.stall_name = v;
        std::string err;
        if (!T->save_settings(cfg, err)) toast(err);
        show_till_settings();
    });
    lv_obj_t* kb = lv_keyboard_create(s);
    lv_keyboard_set_textarea(kb, ta);
    lv_obj_set_size(kb, LV_PCT(100), 480);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    show_screen(s);
}

static void connect_wallet(const std::string& code) {
    lv_obj_t* s = screen();
    header(s, "Lightning wallet", nullptr);
    lv_obj_t* c = content(s);
    lv_obj_t* status = busy(c, "Connecting to your wallet...");
    show_screen(s);
    auto alias = std::make_shared<std::string>();
    auto err = std::make_shared<std::string>();
    auto ok = std::make_shared<bool>(false);
    bg([code, alias, err, ok] { *ok = T->connect_wallet(code, *alias, *err); },
       [ok, alias, err, status, c] {
           if (*ok) {
               toast(alias->empty() ? "Wallet connected" : "Connected to " + *alias);
               show_till_settings();
               return;
           }
           lv_label_set_text(status, ("Could not connect: " + *err).c_str());
           button(c, "Back", ACCENT, [] { show_till_settings(); });
       });
}

static void show_scan_wallet() {
    UiServices* S = services();
    lv_obj_t* s = screen();
    header(s, "Connect wallet", [S] {
        if (S->scan_stop) S->scan_stop();
        show_till_settings();
    });
    lv_obj_t* c = content(s);
    wrap_label(c,
               "In your Lightning wallet (Alby Hub, LNbits, Coinos...) make a Nostr Wallet Connect code that can only "
               "receive: allow \"make invoice\" and \"lookup invoice\", nothing else. Then scan it.",
               &t5_font_24, MUTED);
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
            NwcUri u;
            std::string err;
            if (!parse_nwc_uri(code, u, err)) {
                toast(err);
                show_till_settings();
                return;
            }
            connect_wallet(code);
        });
}

static void show_till_settings() {
    TillSettings cfg = T->settings();
    lv_obj_t* s = screen();
    header(s, "Till settings", [] { show_till_main(); });
    lv_obj_t* c = content(s);

    lv_obj_t* k = card(c);
    label(k, "Stall name", &t5_font_24, MUTED);
    label(k, cfg.stall_name, &t5_font_32, TEXT);
    button(k, "Change name", CARD2, [] { show_stall_name(); });

    lv_obj_t* w = card(c);
    label(w, "Lightning wallet", &t5_font_24, MUTED);
    bool conn = T->wallet_connected();
    label(w, conn ? "Connected (receive only)" : "Not connected", &t5_font_32, conn ? GOOD : TEXT);
    button(w, conn ? "Change wallet" : "Connect wallet", LN, [] { show_scan_wallet(); });
    if (conn)
        button(w, "Disconnect", CARD2, [] {
            std::string a, e;
            T->connect_wallet("", a, e);
            show_till_settings();
        });

    lv_obj_t* cur = card(c);
    label(cur, "Prices in", &t5_font_24, MUTED);
    static const char* cmap[] = {"\xC2\xA3 GBP", "\xE2\x82\xAC EUR", "$ USD", "sats", ""};
    lv_obj_t* bm = lv_buttonmatrix_create(cur);
    lv_buttonmatrix_set_map(bm, cmap);
    lv_obj_set_size(bm, LV_PCT(100), 100);
    lv_obj_set_style_bg_opa(bm, 0, 0);
    lv_obj_set_style_border_width(bm, 0, 0);
    lv_obj_set_style_pad_all(bm, 0, 0);
    lv_obj_set_style_bg_color(bm, CARD2, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(bm, ACCENT, LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_text_color(bm, TEXT, LV_PART_ITEMS);
    lv_obj_set_style_text_font(bm, &t5_font_28, LV_PART_ITEMS);
    lv_buttonmatrix_set_button_ctrl_all(bm, LV_BUTTONMATRIX_CTRL_CHECKABLE);
    lv_buttonmatrix_set_one_checked(bm, true);
    const char* codes[] = {"GBP", "EUR", "USD", ""};
    for (int i = 0; i < 4; i++)
        if (cfg.currency == codes[i]) lv_buttonmatrix_set_button_ctrl(bm, uint32_t(i), LV_BUTTONMATRIX_CTRL_CHECKED);
    lv_obj_add_event_cb(
        bm,
        [](lv_event_t* e) {
            lv_obj_t* m = static_cast<lv_obj_t*>(lv_event_get_target(e));
            uint32_t id = lv_buttonmatrix_get_selected_button(m);
            const char* codes[] = {"GBP", "EUR", "USD", ""};
            if (id > 3) return;
            TillSettings cfg = T->settings();
            cfg.currency = codes[id];
            std::string err;
            T->save_settings(cfg, err);
            entry.price = 0;
            entry.digits.clear();
            entry.fiat = !cfg.currency.empty();
        },
        LV_EVENT_VALUE_CHANGED, nullptr);
    if (!cfg.currency.empty())
        wrap_label(cur, "The Bitcoin price comes from mempool.space.", &t5_font_24, MUTED);

    lv_obj_t* m = card(c);
    label(m, "Trusted ecash mints", &t5_font_24, MUTED);
    if (cfg.trusted_mints.empty()) wrap_label(m, "None yet. You'll be asked the first time.", &t5_font_24, TEXT);
    for (auto& mint : cfg.trusted_mints) {
        std::string url = mint;
        wrap_label(m, url, &t5_font_24, TEXT);
        lv_obj_t* b = button(m, "Forget", CARD2, [url] {
            TillSettings cfg = T->settings();
            cfg.trusted_mints.erase(url);
            std::string err;
            T->save_settings(cfg, err);
            show_till_settings();
        });
        lv_obj_set_height(b, 72);
    }
    show_screen(s);
}

// ---------------------------------------------------------------- entry point

void till_show(Till& till) {
    T = &till;
    std::string err;
    if (!T->is_open() && !T->open(err)) {
        toast(err);
        return;
    }
    show_till_main();
}

}  // namespace t5
