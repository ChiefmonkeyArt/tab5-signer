// Mesh messaging through a Meshtastic radio on the local network.
//
// The Tab5 has no LoRa radio of its own, so it talks to a Meshtastic node
// (Heltec, T-Beam, RAK, T-Deck...) over Wi-Fi using Meshtastic's TCP API
// (port 4403). Text sent here goes out over LoRa with no internet needed.
// Messages are kept in memory only.
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "t5/bytes.h"
#include "t5/storage.h"

namespace t5 {

namespace meshpb {  // the handful of Meshtastic protobuf messages we use
constexpr uint32_t BROADCAST = 0xFFFFFFFF;
struct Node {
    uint32_t num = 0;
    std::string id, long_name, short_name;
    uint32_t last_heard = 0;
};
struct Text {
    uint32_t from = 0, to = 0, id = 0, channel = 0, rx_time = 0;
    std::string text;
};
struct FromRadio {
    enum Kind { OTHER, MY_INFO, NODE, TEXT, CONFIG_DONE } kind = OTHER;
    uint32_t my_num = 0, config_id = 0;
    Node node;
    Text text;
};
Bytes want_config(uint32_t id);
Bytes heartbeat();
Bytes send_text(const std::string& text, uint32_t to, uint32_t channel, uint32_t packet_id);
bool parse_from_radio(const uint8_t* p, size_t n, FromRadio& out);
// Stream framing: 0x94 0xC3 <len hi> <len lo> <protobuf>.
Bytes frame(const Bytes& pb);
}  // namespace meshpb

struct MeshMessage {
    uint32_t from = 0, to = 0, id = 0;
    int64_t at = 0;
    std::string text;
    bool mine = false, direct = false;
};

class Mesh {
   public:
    explicit Mesh(Storage& st);
    ~Mesh();

    // The radio's address on your network, e.g. "192.168.1.50" or "meshtastic.local".
    std::string host() const;
    void set_host(const std::string& host);  // saved; "" forgets the radio
    void start();                            // connects (and reconnects) in the background
    void stop();

    bool connected() const;
    std::string status() const;  // short text for the screen
    uint32_t my_num() const;
    std::string node_name(uint32_t num) const;  // long name, or !hex id
    std::vector<meshpb::Node> nodes() const;
    std::vector<MeshMessage> messages() const;  // oldest first, up to 200
    int unread() const;
    void mark_read();

    // Sends to the primary channel, or to one node if `to` is given.
    bool send(const std::string& text, std::string& err, uint32_t to = meshpb::BROADCAST);

    void on_change(std::function<void()> fn) { on_change_ = std::move(fn); }

   private:
    void run();
    void changed();
    Storage& st_;
    mutable std::mutex mu_;
    std::thread th_;
    std::atomic<bool> run_{false};
    std::string host_, status_ = "Not connected";
    bool connected_ = false;
    uint32_t my_num_ = 0;
    std::vector<meshpb::Node> nodes_;
    std::vector<MeshMessage> msgs_;
    std::vector<Bytes> outbox_;
    int unread_ = 0;
    std::function<void()> on_change_;
};

}  // namespace t5
