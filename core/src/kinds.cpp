#include "t5/kinds.h"

namespace t5 {

struct K {
    int kind;
    const char* name;
    bool sensitive;
};

static const K KINDS[] = {
    {0, "Profile update", true},
    {1, "Post", false},
    {3, "Follow list", true},
    {4, "Old-style DM", false},
    {5, "Delete", true},
    {6, "Repost", false},
    {7, "Reaction", false},
    {13, "Sealed message", false},
    {14, "Private message", false},
    {16, "Repost", false},
    {1059, "Gift-wrapped message", false},
    {1111, "Comment", false},
    {1984, "Report", false},
    {9734, "Zap request", true},
    {9735, "Zap receipt", false},
    {10000, "Mute list", true},
    {10002, "Relay list", true},
    {10050, "DM relay list", true},
    {13194, "Wallet info", true},
    {17375, "Cashu wallet", true},
    {22242, "Relay login", false},
    {23194, "Wallet request", true},
    {24133, "Signer message", false},
    {27235, "Website login (HTTP auth)", false},
    {30023, "Article", false},
    {30078, "App data", false},
    {30311, "Live event", false},
    {30402, "Classified listing", false},
    {31923, "Calendar event", false},
    // Torii Quest kinds are added as the game defines them.
};

std::string kind_label(int kind) {
    for (auto& k : KINDS)
        if (k.kind == kind) return std::string(k.name) + " (kind " + std::to_string(kind) + ")";
    const char* range = kind >= 30000 && kind < 40000   ? "Editable item"
                        : kind >= 20000 && kind < 30000 ? "Short-lived message"
                        : kind >= 10000 && kind < 20000 ? "Replaceable list"
                                                        : "Event";
    return std::string(range) + " (kind " + std::to_string(kind) + ")";
}

bool kind_is_sensitive(int kind) {
    for (auto& k : KINDS)
        if (k.kind == kind) return k.sensitive;
    return false;
}

}  // namespace t5
