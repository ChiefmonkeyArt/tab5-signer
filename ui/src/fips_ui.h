#pragma once
#include <functional>
#include <string>

#include "t5/fips.h"

namespace t5 {

// What the FIPS screens need from the apps layer.
struct FipsHooks {
    Fips* fips = nullptr;
    std::function<FipsConfig()> config;
    // Saves the config and restarts the node (empty daemon = turn off).
    std::function<bool(const FipsConfig&, std::string& err)> apply;
    std::function<std::string()> npub;  // this device's npub (its FIPS identity)
};

// Settings -> FIPS mesh: status, this device's address, daemon setup.
void fips_show(const FipsHooks& h);

}  // namespace t5
