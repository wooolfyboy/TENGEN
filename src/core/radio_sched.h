// ============================================================
//  radio_sched.h — Declarative Radio Time-Division Scheduler
//
//  Replaces ad-hoc radio toggles across UI sections, Web/SSE,
//  BlackBox Watch, Intelligence Engine, Locator, Repeater, and OTA.
//  Host-compilable (zero Arduino dependencies in core logic).
// ============================================================
#pragma once
#include <stdint.h>

enum RadioBit : uint16_t {
  R_NONE      = 0,
  R_BLE       = 1u << 0,
  R_WIFI_SCAN = 1u << 1,
  R_WIFI_PROM = 1u << 2,
  R_WIFI_AP   = 1u << 3,
  R_ESPNOW    = 1u << 4,
  R_SUBGHZ    = 1u << 5,
  R_NRF24     = 1u << 6,
  R_MIC       = 1u << 7,
  R_IR        = 1u << 8,
  R_NFC       = 1u << 9,
  R_ALL_24G   = R_BLE | R_WIFI_SCAN | R_WIFI_PROM | R_WIFI_AP | R_ESPNOW,
  R_PERIPH    = R_SUBGHZ | R_NRF24 | R_MIC | R_IR | R_NFC,
};

enum RadioConsumerId : uint8_t {
  RC_UI = 0,
  RC_WEB_SSE,
  RC_BLACKBOX,
  RC_INTEL,
  RC_LOCATOR,
  RC_REPEATER,
  RC_OTA,
  RC_COUNT
};

enum RadioPriority : uint8_t {
  RP_BG        = 0,
  RP_NORMAL    = 1,
  RP_REALTIME  = 2,
  RP_EXCLUSIVE = 3
};

struct RadioLease {
  uint16_t wantMask = R_NONE;
  uint8_t  priority = RP_BG;
  uint16_t dutyMs   = 0;       // 0 = 100% continuous; >0 = active window within periodMs
  uint16_t periodMs = 0;       // 0 = DEFAULT_DUTY_PERIOD_MS
  bool     active   = false;
  uint32_t startMs  = 0;
};

struct RadioGrant {
  uint16_t activeMask     = R_NONE;
  uint16_t leasedMask     = R_NONE;
  bool     bleLowDuty     = false;
  bool     wifiHopSlot    = false;
  bool     exclusive      = false;
  uint8_t  exclusiveOwner = RC_COUNT;
};

class RadioScheduler {
public:
  static constexpr uint32_t WIFI_HOP_PERIOD_MS    = 1500;
  static constexpr uint32_t WIFI_HOP_SLOT_MS      = 90;
  static constexpr uint32_t TDM_SLOT_MS           = 3500;
  static constexpr uint32_t DEFAULT_DUTY_PERIOD_MS = 15000;

  RadioScheduler() = default;

  void reset();
  void lease(RadioConsumerId id, uint16_t wantMask, uint8_t priority = RP_NORMAL,
             uint16_t dutyMs = 0, uint16_t periodMs = 0, uint32_t nowMs = 0);
  void release(RadioConsumerId id);

  bool hasLease(RadioConsumerId id) const;
  RadioLease leaseOf(RadioConsumerId id) const;

  RadioGrant tick(uint32_t nowMs);
  RadioGrant grant() const { return m_grant; }
  bool hasGrant(uint16_t bit) const { return (m_grant.activeMask & bit) != 0; }

  // Returns true once at the start of each 90 ms Wi-Fi scan hop slot under AP+Scan TDM.
  bool consumeWifiHopEdge();

private:
  RadioLease m_leases[RC_COUNT];
  RadioGrant m_grant;
  uint32_t   m_lastHopCycle = UINT32_MAX;
  bool       m_hopEdgePending = false;
  bool       m_prevHopSlot = false;
};

// Shared scheduler instance & firmware helpers
RadioScheduler& radioSched();
void            radioSchedBegin();
void            radioLease(RadioConsumerId id, uint16_t wantMask, uint8_t priority = RP_NORMAL,
                           uint16_t dutyMs = 0, uint16_t periodMs = 0);
void            radioRelease(RadioConsumerId id);
RadioGrant      radioSchedTick(uint32_t nowMs);
RadioGrant      radioGrant();
bool            radioHasGrant(uint16_t bit);
