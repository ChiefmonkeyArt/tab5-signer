// Torii Quest companion: sign in to Quest with this device, your score and
// rank, and the gamestr.io leaderboard with the people you follow starred.
// Read-only. Network work runs on a worker thread.
#include "quest_ui.h"

#include <atomic>
#include <thread>

#include "t5/nip19.h"
#include "t5/platform.h"
#include "t5ui.h"

namespace t5 {

using namespace ui;

static QuestCompanion* Q = nullptr;
static uint32_t gen = 0;
static std::atomic<bool> busy{false};
static const lv_color_t QUEST = lv_color_hex(0x8E44AD);
static const lv_color_t GOLD = lv_color_hex(0xF5C542);

static void draw();

static lv_obj_t* wrap_label(lv_obj_t* p, const std::string& t, const lv_font_t* f, lv_color_t c) {
    lv_obj_t* l = label(p, t, f, c);
    lv_obj_set_width(l, LV_PCT(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    return l;
}

static std::string who(const QuestScore& r) {
    if (!r.name.empty()) return r.name;
    Key32 k;
    if (!from_hex32(r.pubkey, k)) return "?";
    std::string n = npub_encode(k);
    return n.substr(0, 12) + "..." + n.substr(n.size() - 4);
}

static void refresh() {
    if (busy.exchange(true)) return;
    uint32_t g = gen;
    Key32 me = services()->signer->user_pubkey();
    std::thread([g, me] {
        std::string err;
        bool ok = Q->refresh(me, err);
        busy = false;
        ui_post([g, ok, err] {
            if (g != gen) return;
            if (!ok) toast(err);
            draw();
        });
    }).detach();
}

static void row(lv_obj_t* parent, int rank, const QuestScore& r, bool me) {
    lv_obj_t* o = lv_obj_create(parent);
    lv_obj_set_size(o, LV_PCT(100), 76);
    lv_obj_set_style_bg_color(o, me ? QUEST : CARD2, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_radius(o, 18, 0);
    lv_obj_set_style_pad_hor(o, 20, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t* n = label(o, "#" + std::to_string(rank), &lv_font_montserrat_24, rank <= 3 ? GOLD : MUTED);
    lv_obj_align(n, LV_ALIGN_LEFT_MID, 0, 0);
    std::string name = who(r) + (r.follow ? "  " LV_SYMBOL_OK : "");
    lv_obj_t* w = label(o, name, &lv_font_montserrat_24, TEXT);
    lv_obj_set_width(w, 400);
    lv_label_set_long_mode(w, LV_LABEL_LONG_DOT);
    lv_obj_align(w, LV_ALIGN_LEFT_MID, 80, 0);
    lv_obj_t* sc = label(o, std::to_string(r.score), &lv_font_montserrat_28, TEXT);
    lv_obj_align(sc, LV_ALIGN_RIGHT_MID, 0, 0);
}

static void draw() {
    uintptr_t g = ++gen;
    lv_obj_t* s = screen();
    lv_obj_t* h = header(s, "Torii Quest", [] { go_home(); });
    lv_obj_t* rb = lv_button_create(h);
    lv_obj_set_size(rb, 96, 72);
    lv_obj_align(rb, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_style_bg_opa(rb, LV_OPA_TRANSP, 0);
    lv_obj_set_style_shadow_width(rb, 0, 0);
    lv_obj_center(label(rb, LV_SYMBOL_REFRESH, &lv_font_montserrat_32, ACCENT));
    on_click(rb, [] {
        toast("Refreshing");
        refresh();
    });
    lv_obj_t* c = content(s);

    // Sign in to Quest with this device.
    lv_obj_t* k = card(c);
    label(k, "Play with this device", &lv_font_montserrat_28, TEXT);
    wrap_label(k, "On Quest's sign-in, choose Nostr Connect and scan its code. You approve each request here; your key never leaves.",
               &lv_font_montserrat_24, MUTED);
    button(k, LV_SYMBOL_EYE_OPEN "  Scan Quest's code", QUEST, [] { open_login_scan(); });

    // Your score.
    k = card(c);
    label(k, "Your score", &lv_font_montserrat_28, TEXT);
    int64_t up = Q->updated();
    if (!up) {
        wrap_label(k, busy ? "Loading..." : "Tap refresh to load.", &lv_font_montserrat_24, MUTED);
    } else if (Q->my_rank()) {
        QuestScore m = Q->mine();
        label(k, std::to_string(m.score), &lv_font_montserrat_48, GOLD);
        std::string t = "#" + std::to_string(Q->my_rank()) + " of " + std::to_string(Q->players()) + " players";
        if (m.duration >= 0) t += ", " + std::to_string(m.duration / 60) + "m " + std::to_string(m.duration % 60) + "s run";
        wrap_label(k, t, &lv_font_montserrat_24, MUTED);
    } else {
        wrap_label(k, "No score yet. Finish a run and share it to gamestr.io in Quest's settings.", &lv_font_montserrat_24,
                   MUTED);
    }

    // Leaderboard.
    k = card(c);
    label(k, "Leaderboard", &lv_font_montserrat_28, TEXT);
    auto top = Q->top();
    if (up && top.empty()) wrap_label(k, "No scores yet.", &lv_font_montserrat_24, MUTED);
    std::string me = to_hex(services()->signer->user_pubkey());
    for (size_t i = 0; i < top.size(); i++) row(k, int(i) + 1, top[i], top[i].pubkey == me);
    if (up) {
        std::string f = std::to_string(Q->follows_on_board()) + " people you follow are on the board (" LV_SYMBOL_OK ").";
        wrap_label(k, f, &lv_font_montserrat_20, MUTED);
        wrap_label(k, "Scores from gamestr.io. Nothing is posted from this screen.", &lv_font_montserrat_20, MUTED);
    }

    lv_obj_add_event_cb(
        s, [](lv_event_t* e) { if (uintptr_t(lv_event_get_user_data(e)) == gen) ++gen; }, LV_EVENT_SCREEN_UNLOAD_START,
        reinterpret_cast<void*>(g));
    show(s);
}

void quest_show(QuestCompanion& q) {
    Q = &q;
    draw();
    // Refresh when opened, at most once a minute.
    if (!q.updated() || platform_unix_time() - q.updated() > 60) refresh();
}

}  // namespace t5
