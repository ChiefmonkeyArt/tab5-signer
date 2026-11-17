// Companion apps. Each app lives in its own file; this wires them to the home screen.
#include "t5apps.h"

#include "clanker_ui.h"
#include "dm_ui.h"
#include "mesh_ui.h"
#include "quest_ui.h"
#include "t5/clanker.h"
#include "t5/dm.h"
#include "t5/mesh.h"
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
    Mesh mesh{st};
    Clanker clanker{st, signer};
};

CompanionApps::CompanionApps(Storage& st, RelayPool& pool, Signer& signer, AppsConfig cfg)
    : d_(new Impl{st, pool, signer, std::move(cfg)}) {
    dm_attach(d_->msgs);
    mesh_attach(d_->mesh);
}
CompanionApps::~CompanionApps() = default;
void CompanionApps::on_unlock() {
    std::string err;
    d_->till.open(err);
    d_->msgs.open(d_->cfg.dm_relays, err, d_->cfg.lookup_relays);
    d_->mesh.start();
    d_->clanker.open(err);
}
void CompanionApps::on_lock() {
    d_->clanker.close();
    d_->mesh.stop();
    d_->msgs.close();
    d_->till.close();
}

std::vector<HomeApp> CompanionApps::home_apps() {
    return {
        {"Till", LV_SYMBOL_SHUFFLE, lv_color_hex(0xF7931A), [this] { till_show(d_->till); }, nullptr},
        {"Messages", LV_SYMBOL_ENVELOPE, lv_color_hex(0x0A84FF), [this] { dm_show(d_->msgs); },
         [this] { return d_->msgs.unread_total(); }},
        {"Quest", LV_SYMBOL_HOME, lv_color_hex(0x8E44AD), [this] { quest_show(d_->quest); }, nullptr},
        {"Mesh", LV_SYMBOL_GPS, lv_color_hex(0x16A085), [this] { mesh_show(d_->mesh); },
         [this] { return d_->mesh.unread(); }},
        {"Clanker", "AI", lv_color_hex(0xE67E22), [this] { clanker_show(d_->clanker); }, nullptr},
    };
}

}  // namespace t5
