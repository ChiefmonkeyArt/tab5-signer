// Human-readable names for Nostr event kinds shown on the approval screen.
#pragma once
#include <string>

namespace t5 {

// e.g. "Post (kind 1)". Never empty.
std::string kind_label(int kind);
// true for kinds that are risky to sign without looking (profile, contacts,
// relay lists, deletions, zaps, wallet). The UI never offers "always allow"
// for these.
bool kind_is_sensitive(int kind);

}  // namespace t5
