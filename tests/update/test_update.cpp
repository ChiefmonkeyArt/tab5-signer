// Updates over Wi-Fi against a local relay and http server. Run through tests/update/run.sh.
//   test_update <relay> <publisher-hex> <dir>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <string>

#include "t5/update.h"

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

struct MemSink : UpdateSink {
    std::string data;
    size_t want = 0;
    bool began = false, aborted = false, finished = false;
    bool begin(size_t size, std::string&) override {
        began = true;
        want = size;
        data.clear();
        return true;
    }
    bool write(const uint8_t* p, size_t n, std::string&) override {
        data.append(reinterpret_cast<const char*>(p), n);
        return true;
    }
    void abort() override {
        aborted = true;
        data.clear();
    }
    bool finish(std::string&) override {
        finished = true;
        return true;
    }
};

static std::string slurp(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    std::string relay = argv[1], pub = argv[2], dir = argv[3];
    std::map<std::string, Event> cases;
    {
        std::istringstream in(slurp(dir + "/cases.txt"));
        std::string line;
        while (std::getline(in, line)) {
            auto sp = line.find(' ');
            Event e;
            if (sp != std::string::npos && Event::from_json(line.substr(sp + 1), e)) cases[line.substr(0, sp)] = e;
        }
    }
    std::string expected = slurp(dir + "/expected.bin");
    CHECK(cases.size() == 7);

    // Versions
    CHECK(compare_versions("0.10.0", "0.9.9") == 1);
    CHECK(compare_versions("1.0.0", "1.0.0") == 0);
    CHECK(compare_versions("0.8.0", "0.8.1") == -1);
    int v[3];
    CHECK(!parse_version("1.2", v) && !parse_version("1.2.3-rc1", v) && !parse_version("v1.2.3", v));

    UpdateConfig cfg;
    cfg.relays = {relay};
    std::string err;
    Release r;

    // No publisher in this build: updates are off.
    CHECK(!find_update(cfg, "0.8.0", r, err) && !err.empty());

    cfg.publishers = {pub};
    CHECK(find_update(cfg, "0.8.0", r, err));
    CHECK(r.version == "0.9.0");  // stranger 9.9.9, other device 5.0.0, bad hash 6.0.0 and old 0.7.0 ignored
    CHECK(r.summary == "Torii Companion 0.9.0" && r.size == expected.size());
    CHECK(!find_update(cfg, "0.9.0", r, err) && err.empty());  // up to date
    CHECK(!find_update(cfg, "1.0.0", r, err) && err.empty());  // never downgrade

    // Happy path, through a redirect.
    {
        MemSink s;
        size_t last = 0;
        CHECK(release_from_event(cases["GOOD"], cfg, r, err));
        CHECK(install_update(r, s, [&](size_t d, size_t) { last = d; }, err));
        CHECK(s.finished && !s.aborted && s.data == expected && last == expected.size());
    }
    // Hash mismatch: aborted, never finished.
    {
        MemSink s;
        CHECK(release_from_event(cases["BADHASH"], cfg, r, err));
        CHECK(!install_update(r, s, nullptr, err));
        CHECK(s.aborted && !s.finished);
        std::printf("     -> %s\n", err.c_str());
    }
    // Size says one byte less than the server sends.
    {
        MemSink s;
        CHECK(release_from_event(cases["BIGGER"], cfg, r, err));
        CHECK(!install_update(r, s, nullptr, err) && !s.finished);
    }
    // Chunked replies and cut-off downloads are refused.
    {
        MemSink s;
        CHECK(release_from_event(cases["CHUNKED"], cfg, r, err));
        CHECK(!install_update(r, s, nullptr, err) && !s.finished);
        MemSink t;
        CHECK(release_from_event(cases["SHORT"], cfg, r, err));
        CHECK(!install_update(r, t, nullptr, err) && !t.finished);
    }
    // Plain http to a public host, altered content, wrong publisher.
    CHECK(!release_from_event(cases["PUBLICHTTP"], cfg, r, err));
    CHECK(!release_from_event(cases["TAMPERED"], cfg, r, err));
    {
        UpdateConfig other = cfg;
        other.publishers = {std::string(64, 'a')};
        CHECK(!release_from_event(cases["GOOD"], other, r, err));
    }
    std::printf("%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
