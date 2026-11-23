// Thread stacks in PSRAM, and flash access from an internal-RAM stack.
//
// The Tab5 runs many relay, message and wallet threads at once. Their 16 KB
// stacks don't fit in internal RAM, so they live in PSRAM. Flash reads and
// writes disable the cache, and a task whose stack is in PSRAM can't run then
// (ESP-IDF asserts), so every NVS and OTA call goes through on_internal_stack().
#pragma once
#include <functional>

namespace t5 {

// Starts the flash worker. Call once, early in app_main.
void flash_guard_start();

// Threads created from the calling task (and their own threads) get PSRAM stacks.
void use_psram_thread_stacks();

// Runs fn now if this task's stack is in internal RAM, otherwise on the flash
// worker, and waits for it to finish.
void on_internal_stack(const std::function<void()>& fn);

}  // namespace t5
