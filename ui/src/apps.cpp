// Companion apps. Each app lives in its own file; this wires them to the home screen.
#include "t5apps.h"

#include "call_ui.h"
#include "clanker_ui.h"
#include "dm_ui.h"
#include "fips_ui.h"
#include "vpn_ui.h"
#include "mesh_ui.h"
#include "quest_ui.h"
#include "t5/clanker.h"
#include "t5/dm.h"
#include "t5/fips.h"
#include "t5/json.h"
#include "t5/nip19.h"
#include "t5/platform.h"
#include "t5/mesh.h"
#include "t5/quest.h"
#include "t5/teams.h"
#include "t5/till.h"
#include "teams_ui.h"
#include "till_ui.h"

namespace t5 {

struct CompanionApps::Impl {
    Storage& st;
    RelayPool& pool;
    Signer& signer;
    AppsConfig cfg;
    Till till{st, signer};
    Fips fips{}; // before msgs: the messenger points at it until it is destroyed
    Messenger msgs{st, signer};
    Teams teams{st, signer};  // Torii Teams rooms (stage 14)
    QuestCompanion quest{cfg.quest};
    Mesh mesh{st};
    Clanker clanker{st, signer};
    std::unique_ptr<Calls> calls{};  // while unlocked

    bool calls_possible() const { return cfg.call_audio && call_media_available(); }
    // Call settings, sealed with a key derived from the nsec ("call.cfg").
    CallSettings call_load() {
        CallSettings c;
        std::string blob;
        Key32 k;
        if (st.get_str("call.cfg", blob) && signer.local_key("t5-call-v1", k)) {
            if (!call_settings_open(k, blob, c)) c = CallSettings();
            secure_zero(k.data(), k.size());
        }
        return c;
    }
    bool call_save(const CallSettings& c, std::string& err) {
        Key32 k;
        if (!signer.local_key("t5-call-v1", k)) {
            err = "Unlock first";
            return false;
        }
        std::string blob;
        bool ok = call_settings_seal(k, c, blob);
        secure_zero(k.data(), k.size());
        if (!ok || !st.put_str("call.cfg", blob)) {
            err = "Could not save";
            return false;
        }
        if (calls) calls->set_settings(c);
        return true;
    }
    void calls_start() {
        calls.reset(new Calls(
            signer.user_pubkey(),
            [this](const std::string& to, const Event& r, int wk, std::string& err) {
                return msgs.send_signal(to, r, wk, err);
            },
            [this]() -> std::unique_ptr<CallMedia> {
                std::shared_ptr<CallAudio> a = cfg.call_audio ? cfg.call_audio() : nullptr;
                if (!a) return nullptr;
                return make_call_media(a);
            },
            [this](const std::string& p) { return msgs.is_contact(p); }));
        CallSettings c = call_load();
        if (!calls_possible()) c.enabled = false;  // stay silent: we couldn't answer
        calls->set_settings(c);
        Calls* raw = calls.get();
        msgs.on_signal = [raw](const Event& r) { raw->on_rumor(r); };
        call_hooks(raw);
    }
    void call_hooks(Calls* c) {
        CallHooks h;
        h.calls = c;
        h.available = calls_possible();
        h.name_of = [this](const std::string& p) { return msgs.name_of(p); };
        h.unlocked = [this] { return signer.unlocked(); };
        h.save = [this](const CallSettings& s, std::string& err) {
            CallSettings n = s;
            if (!calls_possible()) n.enabled = false;
            return call_save(n, err);
        };
        call_attach(h);
    }

    // FIPS daemon settings: the user's choice in storage, else the build's.
    FipsConfig fips_config() {
        std::string j;
        if (st.get_str("fips.cfg", j)) {
            Json o = json_parse(j);
            if (o) return {json_str(o.get(), "daemon"), json_str(o.get(), "pub")};
        }
        return cfg.fips;
    }
    bool fips_apply(const FipsConfig& c, std::string& err) {
        Json o(cJSON_CreateObject());
        cJSON_AddStringToObject(o.get(), "daemon", c.daemon.c_str());
        cJSON_AddStringToObject(o.get(), "pub", c.daemon_pub.c_str());
        st.put_str("fips.cfg", json_print(o.get()));
        return fips_start(err);
    }
    bool fips_start(std::string& err) {
        fips.stop();
        FipsConfig c = fips_config();
        if (c.daemon.empty() || !Fips::available()) return c.daemon.empty();
        Key32 k;
        if (!signer.fips_identity(k)) {
            err = "Unlock first";
            return false;
        }
        bool ok = fips.start(k, c, err);
        secure_zero(k.data(), k.size());
        return ok;
    }

    // WireGuard settings, sealed with a key derived from the nsec ("wg.cfg").
    bool wg_load(WgConfig& c) {
        std::string blob;
        Key32 k;
        if (!st.get_str("wg.cfg", blob) || !signer.local_key("t5-wg-v1", k)) return false;
        bool ok = wg_open(k, blob, c);
        secure_zero(k.data(), k.size());
        return ok;
    }
    bool wg_save(const WgConfig& c, std::string& err) {
        Key32 k;
        if (!signer.local_key("t5-wg-v1", k)) {
            err = "Unlock first";
            return false;
        }
        std::string blob;
        bool ok = wg_seal(k, c, blob);
        secure_zero(k.data(), k.size());
        if (!ok || !st.put_str("wg.cfg", blob)) {
            err = "Could not save";
            return false;
        }
        return wg_apply(err);
    }
    // Starts, restarts or stops the tunnel to match the saved settings.
    bool wg_apply(std::string& err) {
        if (!cfg.tunnel.start) return true;  // simulator
        WgConfig c;
        if (!wg_load(c) || !c.enabled || !c.has_server()) {
            if (cfg.tunnel.stop) cfg.tunnel.stop();
            return true;
        }
        if (!wg_valid(c, err)) return false;
        bool ok = cfg.tunnel.start(c, err);
        secure_zero(&c.private_key[0], c.private_key.size());
        return ok;
    }
    void wg_forget() {
        st.erase("wg.cfg");
        if (cfg.tunnel.stop) cfg.tunnel.stop();
    }
};

CompanionApps::CompanionApps(Storage& st, RelayPool& pool, Signer& signer, AppsConfig cfg)
    : d_(new Impl{st, pool, signer, std::move(cfg)}) {
    dm_attach(d_->msgs);
    d_->teams.name_of = [this](const std::string& p) {
        d_->msgs.want_name(p);
        return d_->msgs.name_of(p);
    };
    teams_attach(d_->teams);
    auto dm_changed = d_->msgs.on_change;  // names learned there show in Teams too
    d_->msgs.on_change = [dm_changed] {
        if (dm_changed) dm_changed();
        teams_refresh();
    };
    mesh_attach(d_->mesh);
}
CompanionApps::~CompanionApps() = default;
void CompanionApps::on_unlock() {
    std::string err;
    if (!d_->wg_apply(err)) T5LOG("wg", "not started: %s", err.c_str());  // first: relays may need it
    d_->till.open(err);
    d_->calls_start();  // before the messenger opens: it hands call signals over
    d_->msgs.open(d_->cfg.dm_relays, err, d_->cfg.lookup_relays);
    d_->msgs.set_fips(&d_->fips);
    if (!d_->fips_start(err)) T5LOG("fips", "not started: %s", err.c_str());
    d_->mesh.start();
    d_->clanker.open(err);
    if (!d_->teams.open(err)) T5LOG("teams", "not started: %s", err.c_str());
}
void CompanionApps::on_lock() {
    d_->teams.close();
    d_->clanker.close();
    d_->mesh.stop();
    d_->fips.stop();
    d_->call_hooks(nullptr);
    d_->msgs.close();  // no more signals after this
    d_->msgs.on_signal = nullptr;
    d_->calls.reset();  // hangs up and stops the audio
    d_->till.close();
}

std::vector<std::pair<std::string, std::function<void()>>> CompanionApps::settings_items() {
    return {{"FIPS mesh", [this] {
                 FipsHooks h;
                 h.fips = &d_->fips;
                 h.config = [this] { return d_->fips_config(); };
                 h.apply = [this](const FipsConfig& c, std::string& err) { return d_->fips_apply(c, err); };
                 h.npub = [this] { return npub_encode(d_->signer.user_pubkey()); };
                 fips_show(h);
             }},
            {"WireGuard VPN", [this] {
                 VpnHooks h;
                 h.tunnel = &d_->cfg.tunnel;
                 h.load = [this](WgConfig& c) { return d_->wg_load(c); };
                 h.save = [this](const WgConfig& c, std::string& err) { return d_->wg_save(c, err); };
                 h.forget = [this] { d_->wg_forget(); };
                 vpn_show(h);
             }},
            {"Calls", [] { call_settings_show(); }},
            {"Torii Teams", [this] { teams_open_settings(d_->teams); }}};
}

std::vector<HomeApp> CompanionApps::home_apps() {
    return {
        {"Till", LV_SYMBOL_SHUFFLE, lv_color_hex(0xF7931A), [this] { till_show(d_->till); }, nullptr},
        {"Messages", LV_SYMBOL_ENVELOPE, lv_color_hex(0x0A84FF), [this] { dm_show(d_->msgs); },
         [this] { return d_->msgs.unread_total(); }},
        {"Teams", "#", lv_color_hex(0xC2185B), [this] { teams_show(d_->teams); },
         [this] { return d_->teams.unread_total(); }},
        {"Quest", LV_SYMBOL_HOME, lv_color_hex(0x8E44AD), [this] { quest_show(d_->quest); }, nullptr},
        {"Mesh", LV_SYMBOL_GPS, lv_color_hex(0x16A085), [this] { mesh_show(d_->mesh); },
         [this] { return d_->mesh.unread(); }},
        {"Clanker", "AI", lv_color_hex(0xE67E22), [this] { clanker_show(d_->clanker); }, nullptr},
    };
}

}  // namespace t5
