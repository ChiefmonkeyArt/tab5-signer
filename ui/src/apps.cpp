// Companion apps. Each app lives in its own file; this wires them to the home screen.
#include "t5apps.h"
#include "t5till.h"

namespace t5 {

struct CompanionApps::Impl {
    Storage& st;
    RelayPool& pool;
    Signer& signer;
    Till till;
    NwcClient nwc;
    Impl(Storage& s, RelayPool& p, Signer& g) : st(s), pool(p), signer(g), till(s, g) {}
};

static void coming_soon(const char* title, const char* text) {
    lv_obj_t* s = ui::screen();
    ui::header(s, title, [] { ui::go_home(); });
    lv_obj_t* c = ui::content(s);
    lv_obj_t* k = ui::card(c);
    lv_obj_t* l = ui::label(k, text, &lv_font_montserrat_24, ui::MUTED);
    lv_obj_set_width(l, LV_PCT(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    ui::show(s);
}

CompanionApps::CompanionApps(Storage& st, RelayPool& pool, Signer& signer) : d_(new Impl(st, pool, signer)) {}
CompanionApps::~CompanionApps() = default;
void CompanionApps::on_unlock() { till_unlocked(d_->till, d_->nwc); }
void CompanionApps::on_lock() { till_locked(d_->till, d_->nwc); }

std::vector<HomeApp> CompanionApps::home_apps() {
    Impl* d = d_.get();
    return {
        {"Till", LV_SYMBOL_CHARGE, lv_color_hex(0xF7931A), [d] { till_open(d->till, d->nwc); }, nullptr},
        {"Messages", LV_SYMBOL_ENVELOPE, lv_color_hex(0x0A84FF), [] { coming_soon("Messages", "Private Nostr messages. Coming next."); }, nullptr},
        {"Quest", LV_SYMBOL_HOME, lv_color_hex(0x8E44AD), [] { coming_soon("Quest", "Torii Quest companion. Coming next."); }, nullptr},
        {"Mesh", LV_SYMBOL_GPS, lv_color_hex(0x16A085), [] { coming_soon("Mesh", "Offline mesh messaging. Coming next."); }, nullptr},
    };
}

}  // namespace t5
