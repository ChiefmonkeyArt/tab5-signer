// Mesh test against tests/e2e/mesh_node.mjs. Run through tests/mesh/run.sh.
#include <cstdio>
#include <functional>
#include <string>

#include "file_storage.h"
#include "t5/mesh.h"
#include "t5/platform.h"

using namespace t5;
static int checks = 0, fails = 0;
#define CHECK(c)                                                    \
    do {                                                            \
        checks++;                                                   \
        if (!(c)) {                                                 \
            fails++;                                                \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); \
        } else {                                                    \
            std::printf("ok   %s\n", #c);                          \
        }                                                           \
    } while (0)

static bool wait_for(std::function<bool()> f, int ms = 8000) {
    for (int t = 0; t < ms; t += 100) {
        if (f()) return true;
        platform_sleep_ms(100);
    }
    return f();
}

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    std::string dir = argv[1], host = argv[2];

    // Protobuf round trip on our own encoder.
    {
        Bytes pb = meshpb::send_text("hi", 0xFFFFFFFF, 0, 42);
        CHECK(pb.size() > 10 && pb[0] == 0x0A);  // ToRadio.packet
        Bytes f = meshpb::frame(pb);
        CHECK(f[0] == 0x94 && f[1] == 0xC3 && size_t(f[3]) == pb.size());
        meshpb::FromRadio fr;
        uint8_t junk[] = {0x12, 0xFF};  // truncated packet
        CHECK(!meshpb::parse_from_radio(junk, sizeof junk, fr));
    }

    FileStorage st(dir);
    {
        Mesh m(st);
        CHECK(m.host().empty());
        int changes = 0;
        m.on_change([&] { changes++; });
        m.set_host(host);
        CHECK(wait_for([&] { return m.connected(); }));
        CHECK(m.my_num() == 0x1234abcd);
        CHECK(m.nodes().size() == 2);
        CHECK(m.node_name(0x0b0b0b0b) == "Bob on the hill");
        CHECK(m.node_name(0x00000001) == "!00000001");
        CHECK(wait_for([&] { return m.unread() == 1; }));
        auto ms = m.messages();
        CHECK(ms.size() == 1 && ms[0].text == "hello mesh" && !ms[0].mine && !ms[0].direct);
        m.mark_read();
        std::string err;
        CHECK(m.send("market opens at 9", err));
        CHECK(!m.send(std::string(201, 'x'), err) && !err.empty());
        CHECK(wait_for([&] {
            auto v = m.messages();
            return v.size() == 3 && v[2].text == "echo: market opens at 9";
        }));
        CHECK(m.messages()[1].mine);
        CHECK(m.unread() == 1);
        CHECK(changes > 3);
    }
    {
        Mesh m(st);  // host is remembered
        CHECK(m.host() == host);
        m.set_host("");
        CHECK(m.host().empty() && !m.connected());
    }
    {
        Mesh m(st);
        CHECK(m.host().empty());
        m.set_host("8.8.8.8");  // public address: refused, never sent in the clear
        CHECK(wait_for([&] { return m.status().find("local network") != std::string::npos; }, 3000));
        m.stop();
    }
    std::printf("%d checks, %d failed\n", checks, fails);
    if (!fails) std::printf("MESH TEST PASSED\n");
    return fails ? 1 : 0;
}
