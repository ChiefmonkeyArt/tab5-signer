// One-off relay queries: connect, ask, wait for every relay to finish, close.
#pragma once
#include <string>
#include <vector>

#include "t5/event.h"

namespace t5 {

// `filter_json` is one NIP-01 filter object. Returns verified events, deduped.
// Waits until every connected relay sent EOSE, or `timeout_ms`. Blocking.
std::vector<Event> fetch_events(const std::vector<std::string>& relays, const std::string& filter_json,
                                int timeout_ms = 6000);

// Newest event per (pubkey, kind) — for replaceable kinds like 0, 3, 10050.
std::vector<Event> newest_per_author(const std::vector<Event>& evs);

}  // namespace t5
