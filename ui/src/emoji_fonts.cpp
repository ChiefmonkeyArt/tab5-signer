// Font fallback chain for the text fonts:
//   t5_font_N (Montserrat, Latin) -> t5_sym_N (LVGL's symbols) -> t5_emoji_28 (OpenMoji)
// The built-in Montserrat fonts are const with no fallback, so t5_sym_N are
// writable copies that add one. Filled in before main(), before anything draws.
#include "lvgl.h"

extern "C" {
extern const lv_font_t t5_emoji_28;
lv_font_t t5_sym_24, t5_sym_28, t5_sym_32;
}

namespace {
struct Init {
    Init() {
        t5_sym_24 = lv_font_montserrat_24;
        t5_sym_28 = lv_font_montserrat_28;
        t5_sym_32 = lv_font_montserrat_32;
        t5_sym_24.fallback = t5_sym_28.fallback = t5_sym_32.fallback = &t5_emoji_28;
    }
} init;
}  // namespace
