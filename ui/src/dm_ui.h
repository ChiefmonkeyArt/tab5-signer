#pragma once
#include <functional>
#include <string>

#include "t5/dm.h"

namespace t5 {
// Hooks the messenger to the screen (toasts for new messages).
void dm_attach(Messenger& m);
// Opens Messages (needs the device unlocked).
void dm_show(Messenger& m);
// Shows a call button on one-to-one chats; `call` starts a voice call.
void dm_set_caller(std::function<void(const std::string& peer)> call);
// Back to a chat (after a call).
void dm_open_chat(const std::string& peer);
}  // namespace t5
