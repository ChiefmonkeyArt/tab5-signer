// Companion apps on the home screen: till, messages, Quest and mesh.
#pragma once
#include <memory>

#include "t5/quest.h"
#include "t5ui.h"

namespace t5 {

struct AppsConfig {
    // Where this device reads private messages (published as its NIP-17 list).
    std::vector<std::string> dm_relays = {"wss://nos.lol", "wss://relay.damus.io", "wss://auth.nostr1.com"};
    // For finding profiles and other people's message relays. Empty = defaults.
    std::vector<std::string> lookup_relays;
    // Torii Quest leaderboard and profile relays.
    QuestConfig quest;
};

class CompanionApps : public AppHost {
   public:
    CompanionApps(Storage& st, RelayPool& pool, Signer& signer, AppsConfig cfg = {});
    ~CompanionApps() override;
    std::vector<HomeApp> home_apps() override;
    void on_unlock() override;
    void on_lock() override;

    struct Impl;

   private:
    std::unique_ptr<Impl> d_;
};

}  // namespace t5
