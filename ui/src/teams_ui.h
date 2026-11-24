#pragma once
#include "t5/teams.h"

namespace t5 {
// Hooks the Teams service to the screen (redraws, toasts for new messages).
void teams_attach(Teams& t);
// Redraws an open Teams screen (e.g. after Messages learned a member's name).
void teams_refresh();
// Opens Torii Teams rooms (needs the device unlocked).
void teams_show(Teams& t);
// Settings -> Torii Teams: the team this Tab5 belongs to.
void teams_settings_show(Teams& t);
// The same, opened from Settings (back returns there).
void teams_open_settings(Teams& t);
}  // namespace t5
