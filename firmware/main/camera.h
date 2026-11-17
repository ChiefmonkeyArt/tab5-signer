#pragma once
#include <functional>
#include <string>

#include "t5ui.h"

namespace t5 {
// Shows a live preview in `parent` and calls `on_code` (on the UI thread) with
// the first QR code read. Call with the display lock held.
void camera_scan_start(lv_obj_t* parent, std::function<void(const std::string&)> on_code);
void camera_scan_stop();
}  // namespace t5
