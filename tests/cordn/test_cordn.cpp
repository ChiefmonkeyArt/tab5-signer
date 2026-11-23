// Stage 14: the Tab5's Cordn side (coordinator client: ContextVM over Nostr,
// gift-wrapped; MLS: t5::mls, the on-device library) against a real cordn-rs
// coordinator and a Node member using Cordn's own client code (ts-mls).
// Run through tests/cordn/run.sh.
#include <cstdio>
#include <ctime>
#include <memory>
#include <functional>
#include <string>

#include "file_storage.h"
#include "t5/cordn.h"
#include "t5/keys.h"
#include "t5/mls.h"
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

static bool poll_until(std::function<bool()> f, int ms = 30000) {
    for (int t = 0; t < ms; t += 250) {
        if (f()) return true;
        platform_sleep_ms(250);
    }
    return false;
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc < 4) {
        std::printf("usage: test_cordn DIR RELAY SERVER_HEX\n");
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

    // Cordn envelope: the same id as Cordn's (nostr-tools getEventHash), no sig.
    {
        Event e = mls::make_envelope(std::string(64, 'a'), "hi", 9, {}, 1700000000);
        CHECK(e.id == "2c9dbe82b6d57f9c1b263d474ade057ef6abfc30ade8a8a059b7e196a163fab0");
        std::string j = mls::encode_envelope(e);
        CHECK(j.find("\"sig\"") == std::string::npos);
        Event back;
        std::string er;
        CHECK(mls::open_envelope(Bytes(j.begin(), j.end()), e.pubkey, back, er) && back.id == e.id);
        CHECK(!mls::open_envelope(Bytes(j.begin(), j.end()), std::string(64, 'b'), back, er));
        std::string bad = j;
        bad.replace(bad.find("\"hi\""), 4, "\"ho\"");
        CHECK(!mls::open_envelope(Bytes(bad.begin(), bad.end()), e.pubkey, back, er) && er == "envelope id mismatch");
    }

    auto mls = std::make_unique<mls::Member>();
    CHECK(mls::available() && mls->create(me));
    const int64_t now = std::time(nullptr);

    cordn::Coordinator co;
    std::string err;
    CHECK(co.configure(server, {relay}, nip59::from_signer(signer), err));
    CHECK(poll_until([&] { return co.connected(); }, 10000));

    // Bad input is refused by the coordinator, and the error comes back.
    bool lr = false;
    CHECK(!co.publish_key_package("x", Bytes{1, 2, 3}, lr, err) && err.find("kp_64") != std::string::npos);

    // 1. Publish an mls-rs key package (stable key = credential identity).
    Bytes kpb;
    std::string kp_ref;
    CHECK(mls->key_package(now, kpb, kp_ref) && kp_ref.size() == 64);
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
    CHECK(mls->join(ws[0].welcome, now, gid) && gid == "torii-cvm-test");
    mls::RoomInfo ri;
    CHECK(mls->info(gid, ri) && ri.name == "Torii CVM room" && ri.members.size() == 2 && ri.me == 1);
    CHECK(ri.admins.size() == 1 && ri.admins[0] == ri.members[0] && ri.members[1] == me);
    // State survives a save and reload (as across a reboot).
    {
        Bytes blob;
        CHECK(mls->save(blob) && blob.size() > 1000);
        mls = std::make_unique<mls::Member>();
        CHECK(mls->load(blob) && mls->pubkey() == me && mls->rooms() == std::vector<std::string>{gid});
        mls::Member broken;
        CHECK(!broken.load(Bytes(blob.begin(), blob.begin() + 20)));
    }
    std::string alice;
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
            mls::Incoming in;
            if (!mls->process(gid, m.msg, now, in)) {
                std::printf("  %s\n", mls->error().c_str());
                continue;
            }
            if (in.type == mls::Incoming::App) {
                texts.push_back(in.event.content);
                alice = in.sender;
            }
        }
        return texts.size() >= 7;
    }));
    CHECK(!texts.empty() && texts[0] == "hello Tab5 \xF0\x9F\xA6\x8A");
    CHECK(texts.size() == 7 && texts[6].size() == 12000);
    std::printf("read %zu messages, %zu bytes of MLS\n", texts.size(), bytes);
    CHECK(bytes > 60000);  // more than one Nostr event can carry
    CHECK(co.client().big_replies() >= 1);  // so it came as an oversized transfer

    CHECK(alice == ri.members[0]);

    // 4. Reply, then a self-update commit (fresh keys; sealed under the old epoch).
    std::string reply_id;
    {
        Event ev = mls::make_envelope(me, "hi from the Tab5");
        reply_id = ev.id;
        Bytes pl;
        CHECK(mls->send(gid, ev, pl));
        int64_t cur = 0;
        CHECK(co.post_message(gid, pl, cur, err) && cur > after);
        after = cur;  // skip our own message
        CHECK(mls->update(gid, pl));
        CHECK(co.post_message(gid, pl, cur, err) && cur > after);
        after = cur;
        CHECK(mls->info(gid, ri) && ri.epoch == 2);
    }

    // 5. Alice applies the commit, reacts to the reply (kind 7) and says bye.
    bool reacted = false;
    CHECK(poll_until([&] {
        std::vector<cordn::GroupMessage> ms;
        if (!co.fetch_messages({{gid, after}}, ms, err)) return false;
        for (auto& m : ms) {
            after = m.cursor;
            mls::Incoming in;
            if (!mls->process(gid, m.msg, now, in)) {
                std::printf("  %s\n", mls->error().c_str());
                continue;
            }
            if (in.type != mls::Incoming::App) continue;
            if (in.event.kind == 7) reacted |= in.event.content == "+" && in.event.tag_value("e") == reply_id;
            if (in.event.content == "bye Tab5") return in.epoch == 2;
        }
        return false;
    }));

    CHECK(reacted);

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
