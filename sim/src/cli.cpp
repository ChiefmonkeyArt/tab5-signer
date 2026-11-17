// t5cli: the signer without a screen, for testing on the laptop.
//
//   t5cli --data DIR init [--import nsec1...]     (asks for a PIN)
//   t5cli --data DIR run [--relay wss://...]...   (asks for the PIN)
//
// While running, type:
//   y <n>       allow request n once
//   a <n>       always allow this kind for that app
//   n <n>       deny request n
//   nostrconnect://...   connect an app from its code
//   apps        list connected apps
//   q           quit
#include <termios.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "file_storage.h"
#include "t5/nip19.h"
#include "t5/platform.h"
#include "t5/relay.h"
#include "t5/signer.h"
#include "t5/vault.h"

using namespace t5;

static std::string read_pin(const char* prompt) {
    if (const char* p = getenv("T5_PIN")) return p;  // tests only
    std::fprintf(stderr, "%s", prompt);
    termios old{}, quiet{};
    bool tty = tcgetattr(STDIN_FILENO, &old) == 0;
    if (tty) {
        quiet = old;
        quiet.c_lflag &= ~tcflag_t(ECHO);
        tcsetattr(STDIN_FILENO, TCSANOW, &quiet);
    }
    std::string pin;
    std::getline(std::cin, pin);
    if (tty) tcsetattr(STDIN_FILENO, TCSANOW, &old);
    std::fprintf(stderr, "\n");
    return pin;
}

int main(int argc, char** argv) {
    std::string home = getenv("HOME") ? getenv("HOME") : ".";
    // Keys made before the rename stay where they were.
    std::string data = home + "/.torii-companion-sim";
    if (access(data.c_str(), F_OK) != 0 && access((home + "/.tab5-signer-sim").c_str(), F_OK) == 0)
        data = home + "/.tab5-signer-sim";
    std::string cmd, import_nsec;
    std::vector<std::string> relays;
    bool approve_all = false;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--data" && i + 1 < argc) data = argv[++i];
        else if (a == "--relay" && i + 1 < argc) relays.push_back(argv[++i]);
        else if (a == "--import" && i + 1 < argc) import_nsec = argv[++i];
        else if (a == "--approve-all-for-tests") approve_all = true;
        else cmd = a;
    }
    if (relays.empty()) relays = {"wss://relay.nsec.app", "wss://nos.lol"};

    FileStorage st(data);
    FileDeviceSecret dev(data + "/device.key");
    Vault vault(st, dev, 200000);
    std::string err;

    if (cmd == "init") {
        if (vault.exists()) {
            std::fprintf(stderr, "A key already exists in %s\n", data.c_str());
            return 1;
        }
        std::string pin = read_pin("Choose a 6-12 digit PIN: ");
        if (!getenv("T5_PIN") && read_pin("Repeat PIN: ") != pin) {
            std::fprintf(stderr, "PINs do not match\n");
            return 1;
        }
        if (!vault.create(pin, import_nsec, err)) {
            std::fprintf(stderr, "%s\n", err.c_str());
            return 1;
        }
        std::fprintf(stderr, "Key saved, encrypted with your PIN.\n");
        return 0;
    }
    if (cmd != "run") {
        std::fprintf(stderr, "usage: t5cli [--data DIR] init [--import nsec] | run [--relay URL]...\n");
        return 2;
    }

    VaultSecrets secrets;
    int left;
    if (!vault.unlock(read_pin("PIN: "), secrets, left, err)) {
        std::fprintf(stderr, "%s (%d tries left)\n", err.c_str(), left);
        return 1;
    }
    RelayPool pool;
    SignerConfig cfg;
    cfg.relays = relays;
    Signer signer(st, pool, cfg);
    signer.on_change = [&] {
        for (auto& r : signer.pending()) {
            if (approve_all) {
                // Test mode: allow everyday requests, deny sensitive ones.
                signer.decide(r.local_id, r.can_always ? Decision::Allow : Decision::Deny);
                continue;
            }
            std::printf("\n[%u] %s wants to: %s\n", r.local_id, r.client_name.c_str(), r.summary().c_str());
            if (r.method == "sign_event" && !r.unsigned_event.content.empty())
                std::printf("     \"%.120s\"\n", r.unsigned_event.content.c_str());
            std::printf("     y %u = allow, %sn %u = deny\n", r.local_id,
                        r.can_always ? ("a " + std::to_string(r.local_id) + " = always, ").c_str() : "",
                        r.local_id);
            std::fflush(stdout);
        }
    };
    signer.on_activity = [](const std::string& m, const std::string& who, bool ok) {
        std::printf("%s %s for %s\n", ok ? "done:" : "failed:", m.c_str(), who.c_str());
        std::fflush(stdout);
    };
    signer.unlock(secrets);
    std::printf("Unlocked as %s\n", npub_encode(signer.user_pubkey()).c_str());
    std::printf("BUNKER %s\n", signer.bunker_uri().c_str());
    std::fflush(stdout);

    std::atomic<bool> quit{false};
    std::thread ticker([&] {
        while (!quit) {
            signer.tick();
            platform_sleep_ms(500);
        }
    });
    std::string line;
    while (!quit && std::getline(std::cin, line)) {
        if (line == "q") break;
        if (line.rfind("nostrconnect://", 0) == 0) {
            if (signer.connect_nostrconnect(line, err))
                std::printf("Connected.\n");
            else
                std::printf("Could not connect: %s\n", err.c_str());
        } else if (line == "apps") {
            for (auto& c : signer.clients())
                std::printf("- %s (%u signed, %zu kinds always allowed)\n", c.name.c_str(), c.signed_count,
                            c.always_kinds.size());
        } else if (line.size() > 2 && (line[0] == 'y' || line[0] == 'a' || line[0] == 'n') && line[1] == ' ') {
            uint32_t id = uint32_t(std::atoi(line.c_str() + 2));
            signer.decide(id, line[0] == 'y' ? Decision::Allow : line[0] == 'a' ? Decision::AllowAlways : Decision::Deny);
        } else if (line == "bunker") {
            std::printf("BUNKER %s\n", signer.bunker_uri().c_str());
        }
        std::fflush(stdout);
    }
    if (approve_all) {
        // stdin closed in test mode: keep serving until killed.
        while (true) platform_sleep_ms(1000);
    }
    quit = true;
    ticker.join();
    signer.lock();
    pool.stop();
    return 0;
}
