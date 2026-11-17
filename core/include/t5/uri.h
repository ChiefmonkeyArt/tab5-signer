// URL query parsing and the NIP-46 bunker:// / nostrconnect:// URIs.
#pragma once
#include <map>
#include <string>
#include <vector>

#include "t5/bytes.h"

namespace t5 {

std::string url_decode(const std::string& s);
std::string url_encode(const std::string& s);

struct ParsedUri {
    std::string scheme;  // "nostrconnect", "bunker", "lightning", "cashu", ...
    std::string authority;
    std::multimap<std::string, std::string> query;
    std::vector<std::string> all(const std::string& k) const;
    std::string first(const std::string& k) const;
};
bool parse_uri(const std::string& s, ParsedUri& out);

struct NostrConnectUri {
    Key32 client_pubkey{};
    std::vector<std::string> relays;
    std::string secret;
    std::vector<std::string> perms;  // e.g. "sign_event:1", "nip44_encrypt"
    std::string name, url, image;
};
bool parse_nostrconnect(const std::string& s, NostrConnectUri& out, std::string& err);

std::string make_bunker_uri(const Key32& signer_pub, const std::vector<std::string>& relays,
                            const std::string& secret);

}  // namespace t5
