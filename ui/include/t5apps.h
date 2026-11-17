// Companion apps on the home screen: till, messages, Quest and mesh.
#pragma once
#include <memory>

#include "t5ui.h"

namespace t5 {

class CompanionApps : public AppHost {
   public:
    CompanionApps(Storage& st, RelayPool& pool, Signer& signer);
    ~CompanionApps() override;
    std::vector<HomeApp> home_apps() override;
    void on_unlock() override;
    void on_lock() override;

    struct Impl;

   private:
    std::unique_ptr<Impl> d_;
};

}  // namespace t5
