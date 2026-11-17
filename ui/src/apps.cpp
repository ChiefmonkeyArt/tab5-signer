// Companion apps. Each app lives in its own file; this wires them to the home screen.
#include "t5apps.h"

#include "dm_ui.h"
#include "quest_ui.h"
#include "t5/dm.h"
#include "t5/quest.h"
#include "t5/till.h"
#include "till_ui.h"

namespace t5 {

struct CompanionApps::Impl {
    Storage& st;
    RelayPool& pool;
    Signer& signer;
    AppsConfig cfg;
    Till till{st, signer};
    Messenger msgs{st, signer};
    QuestCompanion quest{cfg.quest};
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

CompanionApps::CompanionApps(Storage& st, RelayPool& pool, Signer& signer, AppsConfig cfg)
    : d_(new Impl{st, pool, signer, std::move(cfg)}) {
    dm_attach(d_->msgs);
}
CompanionApps::~CompanionApps() = default;
void CompanionApps::on_unlock() {
    std::string err;
    d_->till.open(err);
    d_->msgs.open(d_->cfg.dm_relays, err, d_->cfg.lookup_relays);
}
void CompanionApps::on_lock() {
    d_->msgs.close();
    d_->till.close();
}

std::vector<HomeApp> CompanionApps::home_apps() {
    return {
        {"Till", LV_SYMBOL_SHUFFLE, lv_color_hex(0xF7931A), [this] { till_show(d_->till); }, nullptr},
        {"Messages", LV_SYMBOL_ENVELOPE, lv_color_hex(0x0A84FF), [this] { dm_show(d_->msgs); },
         [this] { return d_->msgs.unread_total(); }},
        {"Quest", LV_SYMBOL_HOME, lv_color_hex(0x8E44AD), [this] { quest_show(d_->quest); }, nullptr},
        {"Mesh", LV_SYMBOL_GPS, lv_color_hex(0x16A085), [] { coming_soon("Mesh", "Offline mesh messaging. Coming next."); }, nullptr},
    };
}

}  // namespace t5
