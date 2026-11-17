// Talk to your clanker (an AI agent) by text or voice.
//
// Works with any OpenAI-compatible server: a local Ollama or llama.cpp box,
// a self-hosted gateway, or a hosted API. Three endpoints are used:
//   POST {url}/chat/completions        text in, text out
//   POST {url}/audio/transcriptions    voice in (WAV), text out (Whisper)
//   POST {url}/audio/speech            text in, voice out (WAV), e.g. Piper
//
// Sign-in, one of:
//   nostr  each request carries a NIP-98 event signed by this device's key,
//          so a gateway can allow only your npub. No secret is stored.
//   key    a Bearer API key, stored encrypted.
//   none   for a server on your own network.
//
// Settings are encrypted with a key from your nsec. The conversation is kept
// in memory only and is gone when the device locks.
#pragma once
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "t5/bytes.h"
#include "t5/net.h"
#include "t5/signer.h"
#include "t5/storage.h"

namespace t5 {

struct ClankerSettings {
    std::string url;             // e.g. https://ai.example.com/v1 or http://192.168.1.20:11434/v1
    std::string auth = "nostr";  // nostr | key | none
    std::string api_key;
    std::string model;  // chat model; empty = let the server choose
    std::string stt_model = "whisper-1";
    std::string tts_model = "tts-1";
    std::string voice = "alloy";
    bool speak = true;  // read replies aloud
    std::string system =
        "You are a helpful companion on a small handheld device. Answer in a few short sentences, "
        "in plain text without markdown.";
};

struct ClankerMsg {
    bool mine = false;
    std::string text;
    int64_t at = 0;
};

// 16-bit PCM WAV. Decode accepts mono or stereo (mixed down) and returns mono.
Bytes wav_encode(const std::vector<int16_t>& pcm, int rate);
bool wav_decode(const std::string& wav, std::vector<int16_t>& pcm, int& rate);

// NIP-98 HTTP auth header value: "Nostr <base64 kind 27235 event>".
bool nip98_header(Signer& s, const std::string& url, const std::string& method, const std::string& body,
                  std::string& out);

class Clanker {
   public:
    Clanker(Storage& st, Signer& signer);
    ~Clanker();

    bool open(std::string& err);  // after unlock
    void close();                 // on lock: forgets keys and the conversation
    bool is_open() const;

    ClankerSettings settings() const;
    bool save_settings(const ClankerSettings& s, std::string& err);
    bool configured() const;

    std::vector<ClankerMsg> history() const;
    void clear();

    // Blocking network calls; run them off the UI thread.
    // ask() adds both sides to the history.
    bool ask(const std::string& text, std::string& reply, std::string& err);
    bool transcribe(const std::vector<int16_t>& pcm, int rate, std::string& text, std::string& err);
    bool speak(const std::string& text, std::vector<int16_t>& pcm, int& rate, std::string& err);
    // Lists model names, to check the connection.
    bool test(std::string& summary, std::string& err);

    static const size_t kMaxTurns = 20;  // messages sent as context

   private:
    bool call(const std::string& method, const std::string& path, const std::string& body,
              const std::string& content_type, const std::string& accept, size_t max_reply, int timeout_ms,
              HttpResponse& out, std::string& err);
    bool store(const std::string& plain);
    bool load(std::string& out);

    Storage& st_;
    Signer& signer_;
    mutable std::recursive_mutex mu_;
    bool open_ = false;
    Key32 key_{};
    ClankerSettings cfg_;
    std::vector<ClankerMsg> hist_;
};

}  // namespace t5
