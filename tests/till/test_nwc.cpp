// NWC client test against the mock wallet (tests/e2e/nwc_wallet.mjs).
#include <cstdio>
#include <string>

#include "t5/nwc.h"
#include "t5/platform.h"

using namespace t5;

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc < 2) return 2;
    NwcClient c;
    std::string err, alias;
    std::vector<std::string> methods;
    int fails = 0;
    auto check = [&](bool ok, const char* what) {
        std::printf("%s %s%s%s\n", ok ? "ok  " : "FAIL", what, ok ? "" : ": ", ok ? "" : err.c_str());
        fails += !ok;
    };
    check(c.configure(argv[1], err), "parse the wallet connect code");
    check(c.get_info(alias, methods, err) && alias == "Mock wallet", "get_info");
    NwcInvoice inv;
    check(c.make_invoice(2100 * 1000, "Market stall", inv, err) && inv.bolt11.rfind("lnbc", 0) == 0 &&
              inv.payment_hash.size() == 64,
          "make_invoice gives an invoice");
    NwcInvoice l = inv;
    check(c.lookup_invoice(inv.payment_hash, l, err) && !l.paid, "first lookup: not paid yet");
    check(c.lookup_invoice(inv.payment_hash, l, err) && l.paid && l.amount_msat == 2100000, "second lookup: paid");
    NwcUri u;
    std::string e2;
    check(!parse_nwc_uri("nostr+walletconnect://abc?relay=wss://x&secret=00", u, e2), "bad codes are refused");
    c.stop();
    std::printf(fails ? "NWC TEST FAILED\n" : "NWC TEST PASSED\n");
    return fails ? 1 : 0;
}
