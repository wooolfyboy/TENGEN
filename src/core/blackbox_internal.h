// ============================================================
//  blackbox_internal.h — internal hooks shared across
//  blackbox.cpp (Watch & detectors), blackbox_storage.cpp, and blackbox_screens.cpp.
// ============================================================
#pragma once
#include <stdint.h>

struct BBFrame;
struct BBEvent;

// Watch / detector state (blackbox.cpp)
void     bbWatchSetArmed(bool on, uint32_t now);
void     bbWatchTouch(uint32_t now);
uint16_t bbWatchIntervalSec();
bool     bbWatchStealth();
uint32_t bbWatchStartMs();
void     bbWatchResetSample(uint32_t now);

// Watch UI (blackbox_screens.cpp)
void     bbWatchOnClear();

// PSRAM / LittleFS storage (blackbox_storage.cpp)
bool     bbStorageReady();
void     bbStoragePushFrame(const BBFrame& fr);
void     bbStoragePushEvent(const BBEvent& ev);
void     bbStorageMaybeFlush(uint32_t now, bool safeToFlush);
