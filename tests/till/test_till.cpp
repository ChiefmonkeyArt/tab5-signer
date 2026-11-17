// Till end-to-end test against a real Cashu mint (Nutshell with FakeWallet).
// Run through tests/till/run.sh, which starts the mint and makes tokens.
#include <cstdio>
#include <cstdlib>
#include <string>

#include "file_storage.h"
#include "t5/cashu.h"
#include "t5/keys.h"
#include "t5/relay.h"
#include "t5/signer.h"
#include "t5/till.h"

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

int main(int argc, char** argv) {
    if (argc < 4) {
        std::printf("usage: test_till DIR TOKEN1 TOKEN2\n");
        return 2;
    }
    setvbuf(stdout, nullptr, _IOLBF, 0);
    std::string dir = argv[1], tok1 = argv[2], tok2 = argv[3], err;
    FileStorage st(dir);
    RelayPool pool;
    SignerConfig cfg;
    Signer signer(st, pool, cfg);
    VaultSecrets vs;
    vs.user_sk = generate_seckey();
    vs.transport_sk = generate_seckey();
    signer.unlock(vs);

    Till till(st, signer);
    CHECK(till.open(err));
    cashu::Token t;
    CHECK(cashu::decode_token(tok1, t, err));
    std::printf("     token: %llu sats from %s, %zu proofs\n", (unsigned long long)t.total(), t.mint.c_str(),
                t.proofs.size());
    CHECK(!till.mint_trusted(t.mint));
    till.trust_mint(t.mint);
    CHECK(till.mint_trusted(t.mint));

    uint64_t got = 0;
    bool ok = till.receive_token(t, got, err);
    if (!ok) std::printf("     error: %s\n", err.c_str());
    CHECK(ok);
    uint64_t fee = 0;
    cashu::MintClient mc(t.mint);
    mc.fee_for(t.proofs, fee, err);
    std::printf("     received %llu (fee %llu)\n", (unsigned long long)got, (unsigned long long)fee);
    CHECK(got == t.total() - fee && got > 0);
    CHECK(till.ecash_balance() == got);
    CHECK(!till.has_pending());

    // Spending the same token again must fail.
    uint64_t again = 0;
    CHECK(!till.receive_token(t, again, err) && err.find("spent") != std::string::npos);
    std::printf("     second try: %s\n", err.c_str());

    // Receipt.
    Sale sale;
    CHECK(till.record_sale(got, "ecash", "\xC2\xA3" "0.01", t.mint, sale, err));
    Event re;
    CHECK(Event::from_json(sale.receipt, re) && re.verify() && re.pubkey == to_hex(signer.user_pubkey()));
    CHECK(till.takings_today() == got);

    // Second token, then reopen: everything must survive and stay encrypted.
    cashu::Token t2;
    CHECK(cashu::decode_token(tok2, t2, err));
    uint64_t got2 = 0;
    CHECK(till.receive_token(t2, got2, err));
    uint64_t bal = till.ecash_balance();
    CHECK(bal == got + got2);
    till.close();
    CHECK(till.ecash_balance() == 0);
    CHECK(till.open(err));
    CHECK(till.ecash_balance() == bal && till.sales().size() == 1 && till.mint_trusted(t.mint));
    Bytes raw;
    CHECK(st.get("till.wallet", raw) && std::string(raw.begin(), raw.end()).find("secret") == std::string::npos);

    // A different nsec cannot open the data.
    {
        Signer s2(st, pool, cfg);
        VaultSecrets v2;
        v2.user_sk = generate_seckey();
        v2.transport_sk = generate_seckey();
        s2.unlock(v2);
        Till other(st, s2);
        CHECK(other.open(err) && other.ecash_balance() == 0);
        other.close();
    }

    // Move the takings out and check the exported token is good at the mint.
    std::string out;
    CHECK(till.export_mint(t.mint, out, err));
    cashu::Token ex;
    CHECK(cashu::decode_token(out, ex, err) && ex.total() == bal && ex.mint == t.mint);
    CHECK(till.ecash_balance() == 0 && till.exported().size() == 1 && !till.exported()[0].claimed);
    std::vector<bool> spent;
    CHECK(mc.spent(ex.proofs, spent, err) && !spent.empty() && !spent[0]);
    // Claim it (as the stall holder's wallet would) by swapping it elsewhere.
    std::vector<cashu::Proof> claimed;
    uint64_t exfee = 0;
    mc.fee_for(ex.proofs, exfee, err);
    CHECK(mc.swap(ex.proofs, cashu::split_amount(ex.total() - exfee), claimed, err));
    till.refresh_exported();
    CHECK(till.exported()[0].claimed);

    // NUT-09 restore: outputs the mint signed can be recovered; unsent ones cannot.
    cashu::PendingSwap ps;
    std::vector<cashu::Proof> fresh, restored;
    uint64_t cfee = 0;
    mc.fee_for(claimed, cfee, err);
    uint64_t ctotal = 0;
    for (auto& p : claimed) ctotal += p.amount;
    CHECK(mc.prepare_swap(claimed, cashu::split_amount(ctotal - cfee), ps, err));
    CHECK(mc.restore(ps, restored, err) && restored.empty());
    CHECK(mc.send_swap(ps, fresh, err));
    CHECK(mc.restore(ps, restored, err) && restored.size() == fresh.size() && restored[0].C == fresh[0].C);

    std::printf("%d checks, %d failed\n", checks, fails);
    signer.lock();
    pool.stop();
    return fails ? 1 : 0;
}
