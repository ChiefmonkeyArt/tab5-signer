// Cordn coordinator client (Torii Teams rooms, stage 14). Speaks the
// coordinator's ContextVM tools; MLS itself lives elsewhere and hands this
// raw bytes. The stable key is the device's own key (its member identity);
// the ephemeral key is per session so the coordinator cannot link group
// traffic to the device.
//
// Calls block; run them off the UI thread.
#pragma once
#include <string>
#include <utility>
#include <vector>

#include "t5/bytes.h"
#include "t5/cvm.h"

namespace t5 {
namespace cordn {

struct KeyPackageRef {
    std::string pk, kp_ref;
    bool last_resort = false;
    int64_t at = 0;
};
struct Welcome {
    std::string kp_ref;
    Bytes welcome;  // MLSMessage bytes
    int64_t at = 0, after = 0;
};
struct JoinRequest {
    std::string pk, kp_ref, gid;
    int64_t at = 0;
};
struct GroupMessage {
    int64_t cursor = 0, at = 0;
    std::string gid;
    Bytes msg;
};

class Coordinator {
   public:
    // `ephemeral` empty = a fresh random key.
    bool configure(const std::string& server_hex, const std::vector<std::string>& relays,
                   const nip59::Identity& stable, std::string& err, const Secret32* ephemeral = nullptr,
                   bool encrypt = true);
    void stop() { c_.stop(); }
    bool connected() const { return c_.connected(); }
    Key32 ephemeral_pub() const { return eph_pub_; }

    // Stable key.
    bool publish_key_package(const std::string& kp_ref, const Bytes& kp, bool& last_resort, std::string& err);
    bool remove_key_packages(const std::vector<std::string>& refs, std::string& err);
    // `consumed` acknowledges welcomes already handled (kp_ref, at).
    bool take_welcomes(const std::vector<std::pair<std::string, int64_t>>& consumed, std::vector<Welcome>& out,
                       std::string& err);
    bool store_join_request(const std::string& gid, const std::string& kp_ref, std::string& err);

    // Ephemeral key.
    bool list_key_packages(std::vector<KeyPackageRef>& out, std::string& err);
    // `id` is a member pubkey or kp_ref; `found` false when none is left.
    bool take_key_package(const std::string& id, bool& found, KeyPackageRef& ref, Bytes& kp, std::string& err);
    bool store_welcome(const std::string& target_pk, const std::string& kp_ref, const Bytes& welcome,
                       int64_t after, std::string& err);
    bool take_join_requests(const std::vector<std::string>& gids, std::vector<JoinRequest>& out, std::string& err);
    bool post_message(const std::string& gid, const Bytes& msg, int64_t& cursor, std::string& err);
    // (gid, after cursor; 0 = from the start). Oldest first.
    bool fetch_messages(const std::vector<std::pair<std::string, int64_t>>& groups, std::vector<GroupMessage>& out,
                        std::string& err);

    cvm::Client& client() { return c_; }

   private:
    cvm::Client c_;
    int stable_ = -1, eph_ = -1;
    Key32 eph_pub_{};
};

}  // namespace cordn
}  // namespace t5
