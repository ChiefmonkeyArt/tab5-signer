#pragma once
#include <string>
#include <vector>

#include "t5/storage.h"
#include "t5ui.h"

namespace t5 {
void wifi_start(Storage& st);  // joins the saved network, starts SNTP
std::vector<WifiNetwork> wifi_scan();
void wifi_connect(const std::string& ssid, const std::string& pass);
std::string wifi_status();
bool wifi_online();  // has an IP address
}  // namespace t5
