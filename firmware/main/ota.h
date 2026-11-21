#pragma once
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "t5/update.h"

namespace t5 {
// Writes an update into the spare app slot.
std::unique_ptr<UpdateSink> ota_sink();
// Keeps a freshly updated firmware (stops the bootloader rolling it back).
void ota_confirm();
void ota_restart();
// Publisher and relays from menuconfig (Torii Companion menu).
UpdateConfig ota_config();
// Version, partition, memory, reset reason, Wi-Fi... for About & self-test.
std::vector<std::pair<std::string, std::string>> device_diagnostics();
}  // namespace t5
