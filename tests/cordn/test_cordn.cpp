// Stage 14 step 2: the Tab5's Cordn coordinator client (C++, ContextVM over
// Nostr, gift-wrapped) against a real cordn-rs coordinator and a Node member
// using Cordn's own client code. MLS on this side is the mls-rs interop driver
// (tools/cordn-interop/host), standing in for the on-device library.
// Run through tests/cordn/run.sh.
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <functional>
#include <string>

#include "file_storage.h"
#include "t5/cordn.h"
#include "t5/keys.h"
#include "t5/platform.h"
#include "t5/signer.h"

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

// mls-rs driver over stdin/stdout JSON lines.
struct Mls {
    FILE *in = nullptr, *out = nullptr;
    pid_t pid = -1;
    bool start(const char* bin) {
        int a[2], b[2];
        if (pipe(a) || pipe(b)) return false;
        pid = fork();
        if (pid == 0) {
            dup2(a[0], 0);
            dup2(b[1], 1);
            close(a[1]);
            close(b[0]);
            execl(bin, bin, (char*)nullptr);
            _exit(127);
        }
        close(a[0]);
        close(b[1]);
        in = fdopen(a[1], "w");
        out = fdopen(b[0], "r");
        return in && out;
    }
    Json call(cJSON* req) {
        std::string s = json_print(req);
        cJSON_Delete(req);
        std::fprintf(in, "%s\n", s.c_str());
        std::fflush(in);
        std::string line;
        char buf[65536];
        while (std::fgets(buf, sizeof buf, out)) {
            line += buf;
            if (!line.empty() && line.back() == '\n') break;
        }
        return json_parse(line);
    }
    ~Mls() {
        if (in) std::fclose(in);
        if (out) std::fclose(out);
        if (pid > 0) waitpid(pid, nullptr, 0);
    }
};

static cJSON* cmd(const char* c) {
    cJSON* o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "cmd", c);
    return o;
}

static bool poll_until(std::function<bool()> f, int ms = 30000) {
    for (int t = 0; t < ms; t += 250) {
        if (f()) return true;
        platform_sleep_ms(250);
    }
    return false;
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc < 5) {
        std::printf("usage: test_cordn DIR RELAY SERVER_HEX MLS_DRIVER\n");
        return 2;
    }
    std::string relay = argv[2], server = argv[3];

    // The device's own key, behind the real Signer (as on the Tab5).
    FileStorage st(argv[1]);
    RelayPool spool;
    Signer signer(st, spool, SignerConfig{});
    VaultSecrets vs;
    vs.user_sk = generate_seckey();
    vs.transport_sk = generate_seckey();
    signer.unlock(vs);
    std::string me = to_hex(signer.user_pubkey());
    std::printf("tab %s\n", me.c_str());

    // Wire helpers on their own.
    {
        Secret32 a = generate_seckey(), b = generate_seckey();
        nip59::Identity ia = cvm::key_identity(a), ib = cvm::key_identity(b);
        Event in, w, back;
        in.kind = cvm::kMessages;
        in.content = "{}";
        std::string err;
        CHECK(ia.sign(in) && cvm::wrap(in, ib.pub, cvm::kEphemeralGiftWrap, w, err));
        CHECK(w.kind == 21059 && w.pubkey != in.pubkey && w.tag_value("p") == to_hex(ib.pub));
        CHECK(cvm::unwrap(ib, w, back, err) && back.id == in.id);
        CHECK(!cvm::unwrap(ia, w, back, err));
    }

    Mls mls;
    CHECK(mls.start(argv[4]));
    {
        cJSON* r = cmd("init");
        cJSON_AddStringToObject(r, "pubkey", me.c_str());
        mls.call(r);
    }

    cordn::Coordinator co;
    std::string err;
    CHECK(co.configure(server, {relay}, nip59::from_signer(signer), err));
    CHECK(poll_until([&] { return co.connected(); }, 10000));

    // Bad input is refused by the coordinator, and the error comes back.
    bool lr = false;
    CHECK(!co.publish_key_package("x", Bytes{1, 2, 3}, lr, err) && err.find("kp_64") != std::string::npos);

    // 1. Publish an mls-rs key package (stable key = credential identity).
    Json kp = mls.call(cmd("kp"));
    Bytes kpb;
    std::string kp_ref = json_str(kp.get(), "ref");
    CHECK(base64_decode(json_str(kp.get(), "kp"), kpb) && kp_ref.size() == 64);
    err.clear();
    CHECK(co.publish_key_package(kp_ref, kpb, lr, err) && !lr);
    if (!err.empty()) std::printf("  err: %s\n", err.c_str());
    std::vector<cordn::KeyPackageRef> list;
    CHECK(co.list_key_packages(list, err));
    bool listed = false;
    for (auto& k : list) listed |= k.pk == me && k.kp_ref == kp_ref;
    CHECK(listed);
    std::printf("published %s\n", kp_ref.c_str());

    // 2. Alice takes it, adds the Tab5 and leaves a Welcome.
    std::vector<cordn::Welcome> ws;
    CHECK(poll_until([&] { return co.take_welcomes({}, ws, err) && !ws.empty(); }));
    CHECK(!ws.empty() && ws[0].kp_ref == kp_ref && ws[0].after > 0);
    if (ws.empty()) return 1;
    std::string gid;
    {
        cJSON* r = cmd("join");
        cJSON_AddStringToObject(r, "welcome", base64_encode(ws[0].welcome).c_str());
        Json j = mls.call(r);
        gid = json_str(j.get(), "gid");
        CHECK(json_str(j.get(), "name") == "Torii CVM room");
    }
    CHECK(!gid.empty());
    // Acknowledge it: the coordinator drops it.
    std::vector<cordn::Welcome> ws2;
    CHECK(co.take_welcomes({{ws[0].kp_ref, ws[0].at}}, ws2, err) && ws2.empty());

    // 3. Read the room from after the add commit: one greeting plus big
    // messages, so the reply needs an oversized transfer.
    int64_t after = ws[0].after;
    std::vector<std::string> texts;
    size_t bytes = 0;
    CHECK(poll_until([&] {
        std::vector<cordn::GroupMessage> ms;
        if (!co.fetch_messages({{gid, after}}, ms, err)) return false;
        for (auto& m : ms) {
            after = m.cursor;
            bytes += m.msg.size();
            cJSON* r = cmd("process");
            cJSON_AddStringToObject(r, "payload", base64_encode(m.msg).c_str());
            Json p = mls.call(r);
            const cJSON* ev = cJSON_GetObjectItemCaseSensitive(p.get(), "event");
            if (json_str(p.get(), "type") == "app" && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(p.get(), "id_ok")))
                texts.push_back(json_str(ev, "content"));
        }
        return texts.size() >= 7;
    }));
    CHECK(!texts.empty() && texts[0] == "hello Tab5 \xF0\x9F\xA6\x8A");
    CHECK(texts.size() == 7 && texts[6].size() == 12000);
    std::printf("read %zu messages, %zu bytes of MLS\n", texts.size(), bytes);
    CHECK(bytes > 60000);  // more than one Nostr event can carry
    CHECK(co.client().big_replies() >= 1);  // so it came as an oversized transfer

    // 4. Reply.
    {
        cJSON* r = cmd("send");
        cJSON_AddStringToObject(r, "content", "hi from the Tab5");
        Json s = mls.call(r);
        Bytes pl;
        CHECK(base64_decode(json_str(s.get(), "payload"), pl));
        int64_t cur = 0;
        CHECK(co.post_message(gid, pl, cur, err) && cur > after);
        after = cur;  // skip our own message
    }

    // 5. Alice's goodbye.
    CHECK(poll_until([&] {
        std::vector<cordn::GroupMessage> ms;
        if (!co.fetch_messages({{gid, after}}, ms, err)) return false;
        for (auto& m : ms) {
            after = m.cursor;
            cJSON* r = cmd("process");
            cJSON_AddStringToObject(r, "payload", base64_encode(m.msg).c_str());
            Json p = mls.call(r);
            const cJSON* ev = cJSON_GetObjectItemCaseSensitive(p.get(), "event");
            if (json_str(ev, "content") == "bye Tab5") return true;
        }
        return false;
    }));

    // 6. Plain (unencrypted) transport also works.
    cordn::Coordinator plain;
    Secret32 e2 = generate_seckey();
    CHECK(plain.configure(server, {relay}, cvm::key_identity(generate_seckey()), err, &e2, false));
    CHECK(poll_until([&] { return plain.connected(); }, 10000));
    CHECK(plain.list_key_packages(list, err));
    plain.stop();

    co.stop();
    std::printf("%d checks, %d failed\n", checks, fails);
    if (fails == 0) std::printf("CORDN CLIENT PASSED\n");
    return fails ? 1 : 0;
}
