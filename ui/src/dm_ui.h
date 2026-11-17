#pragma once
#include "t5/dm.h"

namespace t5 {
// Hooks the messenger to the screen (toasts for new messages).
void dm_attach(Messenger& m);
// Opens Messages (needs the device unlocked).
void dm_show(Messenger& m);
}  // namespace t5
