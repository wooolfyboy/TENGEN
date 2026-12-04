// ============================================================
//  blackbox.h — TENGEN Black Box (PSRAM ring + LittleFS segments)
//               and autonomous Watch ("Дозор") stealth recorder.
// ============================================================
#pragma once
#include <Arduino.h>
#include "core/section.h"

// Frame flags
static const uint8_t BBF_TIME_OK  = 1 << 0;  // ts is real Unix UTC seconds (else uptime s)
static const uint8_t BBF_WATCH    = 1 << 1;  // recorded during autonomous Watch mode
static const uint8_t BBF_USB      = 1 << 2;  // USB power connected
static const uint8_t BBF_WIFI_ON  = 1 << 3;  // Wi-Fi data valid in this frame
static const uint8_t BBF_SUB_ON   = 1 << 4;  // Sub-GHz data valid in this frame

// 32-byte telemetry snapshot
struct __attribute__((packed)) BBFrame {
  uint32_t ts;           // Unix UTC seconds (if BBF_TIME_OK) or uptime seconds
  uint8_t  flags;        // BBF_*
  uint8_t  threat;       // 0..100 overall RF activity / threat index
  uint16_t bleTotal;     // BLE devices in range
  uint8_t  bleTrackers;  // BLE trackers (AirTag / SmartTag / Tile / FindMy)
  uint8_t  bleKnown;     // Labeled / known BLE devices present
  int8_t   blePeakRssi;  // Strongest BLE RSSI (-127 if none)
  uint8_t  wifiNets;     // Visible Wi-Fi APs (0..255)
  uint16_t wifiPps;      // Wi-Fi packets/sec (0 if unavailable)
  uint16_t subBursts;    // Sub-GHz bursts delta since previous frame
  int8_t   subFloor;     // Sub-GHz noise floor dBm (-127 if off)
  int8_t   audioDb;      // Audio level dBFS (-100 if off)
  uint8_t  batSoc;       // Battery % (0..100)
  uint8_t  pad[13];      // Reserved (exact 32-byte alignment)
};
static_assert(sizeof(BBFrame) == 32, "BBFrame must be 32 bytes");

// Event kinds
enum BBEventKind : uint8_t {
  BBE_TRACKER      = 1,  // BLE tracker spotted
  BBE_KNOWN_IN     = 2,  // Labeled BLE device arrived
  BBE_KNOWN_OUT    = 3,  // Labeled BLE device departed
  BBE_NEAR_CONTACT = 4,  // Very close unknown BLE device
  BBE_SUB_BURST    = 5,  // Sub-GHz burst detected
  BBE_IR_CMD       = 6,  // IR remote button decoded
  BBE_NFC_TAG      = 7,  // NFC card/tag tapped
  BBE_THREAT_PEAK  = 8,  // High RF threat spike
  BBE_WATCH_START  = 9,  // Autonomous Watch started
  BBE_WATCH_STOP   = 10, // Autonomous Watch stopped
  BBE_INTEL_ALERT  = 11  // Contextual intelligence semantic anomaly
};

// 48-byte event record
struct __attribute__((packed)) BBEvent {
  uint32_t ts;           // Unix UTC seconds (if BBF_TIME_OK) or uptime seconds
  uint8_t  kind;         // BBEventKind
  uint8_t  flags;        // bit0: BBF_TIME_OK, bit1: BBF_WATCH
  int8_t   rssi;         // RSSI dBm (-127 if N/A)
  uint8_t  sev;          // 0=info, 1=warn, 2=alert
  uint32_t meta;         // Extra numeric info (e.g., freq kHz, dur ms, entity id)
  char     label[36];    // Null-terminated UTF-8 summary
};
static_assert(sizeof(BBEvent) == 48, "BBEvent must be 48 bytes");

struct BBStats {
  bool     fsOk;
  bool     sdActive;
  bool     watchOn;
  bool     stealth;
  uint32_t totalFrames;
  uint32_t totalEvents;
  uint32_t ramFrames;
  uint32_t ramEvents;
  uint64_t fsUsedBytes;
  uint64_t fsCapBytes;
  uint32_t dirtyFrames;
  uint32_t dirtyEvents;
  uint32_t lastFlushMs;
  uint32_t watchStartMs;
  uint16_t intervalSec;
};

// Lifecycle (called from main.cpp & power.cpp)
void bbBegin();
void bbTick(uint32_t now);
void bbFlush();                // Write dirty PSRAM records to LittleFS segments
void bbClear();                // Wipe PSRAM rings and LittleFS archive

// Direct logging helpers
void bbLogEvent(BBEventKind kind, uint8_t sev, int8_t rssi, uint32_t meta, const char* label);

// Read helpers for UI and API
void bbGetStats(BBStats& out);
int  bbCopyRecentFrames(BBFrame* out, int maxN);   // oldest..newest of last maxN
int  bbCopyRecentEvents(BBEvent* out, int maxN);   // newest..oldest of last maxN
bool bbWatchActive();

// JSON API builders (/api/bb/*)
void bbInfoJson(String& o);
void bbFramesJson(String& o, uint32_t sinceTs, int limit);
void bbEventsJson(String& o, uint32_t sinceTs, int limit);
void bbExportJson(String& o, const char* day, const char* fmt);

// Main menu section: Watch / Black Box ("Дозор")
extern const Section watchSection;
