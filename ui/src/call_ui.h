#pragma once
#include <functional>
#include <string>

#include "t5/call.h"

namespace t5 {

// What the call screens need from the apps layer.
struct CallHooks {
    Calls* calls = nullptr;
    bool available = false;  // this build has the WebRTC engine
    std::function<std::string(const std::string& peer)> name_of;
    std::function<bool()> unlocked;
    // Saves (sealed) and applies the settings.
    std::function<bool(const CallSettings&, std::string& err)> save;
};

// Follows the call state: incoming, in-call and ended screens appear by themselves.
void call_attach(const CallHooks& h);
// Starts a voice call (from a chat's call button).
void call_start(const std::string& peer);
// Settings -> Calls.
void call_settings_show();

}  // namespace t5
