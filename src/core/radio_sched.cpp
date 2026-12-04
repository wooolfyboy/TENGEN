// ============================================================
//  radio_sched.cpp — Radio Time-Division Scheduler implementation
// ============================================================
#include "core/radio_sched.h"
#include "core/event_bus.h"

#ifdef ARDUINO
#include <Arduino.h>
#include "ble/ble.h"
#include "subghz/subghz.h"
#include "subghz/nrf24_scan.h"
#endif

static uint32_t curMillisOrZero() {
#ifdef ARDUINO
  return millis();
#else
  return 0;
#endif
}

void RadioScheduler::reset() {
  for (int i = 0; i < RC_COUNT; i++) m_leases[i] = RadioLease{};
  m_grant = RadioGrant{};
  m_lastHopCycle = UINT32_MAX;
  m_hopEdgePending = false;
  m_prevHopSlot = false;
}

void RadioScheduler::lease(RadioConsumerId id, uint16_t wantMask, uint8_t priority,
                           uint16_t dutyMs, uint16_t periodMs, uint32_t nowMs) {
  if (id >= RC_COUNT) return;
  if (wantMask == R_NONE) {
    release(id);
    return;
  }
  RadioLease& l = m_leases[id];
  const bool samePeriod = l.active && l.dutyMs == dutyMs && l.periodMs == periodMs;
  l.wantMask = wantMask;
  l.priority = priority;
  l.dutyMs   = dutyMs;
  l.periodMs = periodMs;
  if (!samePeriod) l.startMs = nowMs;
  l.active   = true;
}

void RadioScheduler::release(RadioConsumerId id) {
  if (id >= RC_COUNT) return;
  m_leases[id] = RadioLease{};
}

bool RadioScheduler::hasLease(RadioConsumerId id) const {
  if (id >= RC_COUNT) return false;
  return m_leases[id].active && m_leases[id].wantMask != R_NONE;
}

RadioLease RadioScheduler::leaseOf(RadioConsumerId id) const {
  if (id >= RC_COUNT) return RadioLease{};
  return m_leases[id];
}

bool RadioScheduler::consumeWifiHopEdge() {
  if (!m_hopEdgePending) return false;
  m_hopEdgePending = false;
  return true;
}

RadioGrant RadioScheduler::tick(uint32_t nowMs) {
  const uint16_t prevActive = m_grant.activeMask;
  RadioGrant g{};

  // Compute total leased mask (even if temporarily preempted or off-duty)
  for (int i = 0; i < RC_COUNT; i++) {
    if (m_leases[i].active) g.leasedMask |= m_leases[i].wantMask;
  }

  // 1. Check exclusive locks (RP_EXCLUSIVE = 3). RC_OTA supersedes RC_REPEATER.
  int exIdx = -1;
  if (m_leases[RC_OTA].active && m_leases[RC_OTA].priority >= RP_EXCLUSIVE) {
    exIdx = RC_OTA;
  } else {
    for (int i = 0; i < RC_COUNT; i++) {
      if (m_leases[i].active && m_leases[i].priority >= RP_EXCLUSIVE) {
        exIdx = i;
        break;
      }
    }
  }

  if (exIdx >= 0) {
    g.exclusive = true;
    g.exclusiveOwner = (uint8_t)exIdx;
    g.activeMask = m_leases[exIdx].wantMask;
    g.bleLowDuty = false;
    g.wifiHopSlot = false;
    m_prevHopSlot = false;
    m_hopEdgePending = false;
    m_grant = g;
    if (g.activeMask != prevActive) {
      eventBus().publish(BusEvent{ EV_RADIO_GRANT_CHANGED, nowMs, (int32_t)prevActive, (int32_t)g.activeMask, nullptr });
    }
    return m_grant;
  }

  // 2. Gather duty-active leases and resolve non-conflicting peripherals + 2.4 GHz priorities
  int prioBle = -1, prioScan = -1, prioProm = -1, prioAp = -1, prioEspNow = -1;
  auto bump = [](int& dst, int prio) { if (prio > dst) dst = prio; };

  for (int i = 0; i < RC_COUNT; i++) {
    const RadioLease& l = m_leases[i];
    if (!l.active || l.wantMask == R_NONE) continue;
    if (l.dutyMs > 0) {
      uint32_t per = l.periodMs ? (uint32_t)l.periodMs : DEFAULT_DUTY_PERIOD_MS;
      if (l.dutyMs < per) {
        uint32_t phase = (uint32_t)(nowMs - l.startMs) % per;
        if (phase >= (uint32_t)l.dutyMs) continue;
      }
    }

    // Peripherals (Sub-GHz, nRF24, Mic, IR, NFC) run concurrently with 2.4 GHz
    g.activeMask |= (l.wantMask & R_PERIPH);

    int pr = (int)l.priority;
    if (l.wantMask & R_BLE)       bump(prioBle, pr);
    if (l.wantMask & R_WIFI_SCAN) bump(prioScan, pr);
    if (l.wantMask & R_WIFI_PROM) bump(prioProm, pr);
    if (l.wantMask & R_WIFI_AP)   bump(prioAp, pr);
    if (l.wantMask & R_ESPNOW)    bump(prioEspNow, pr);
  }

  // 3. Deterministic 2.4 GHz radio arbitration
  const int maxOtherThanProm = (prioBle > prioScan ? (prioBle > prioEspNow ? prioBle : prioEspNow)
                                                   : (prioScan > prioEspNow ? prioScan : prioEspNow));
  bool hopSlotNow = false;

  if (prioProm >= 0 && prioProm >= maxOtherThanProm) {
    // Promiscuous capture takes exclusive control over scan/BLE; AP can coexist if requested >= RP_NORMAL
    g.activeMask |= R_WIFI_PROM;
    if (prioAp >= prioProm) g.activeMask |= R_WIFI_AP;
  } else if (prioEspNow >= 0) {
    // ESP-NOW requires locked Ch 6 and no channel-hopping scan; BLE uses Locator boost window
    g.activeMask |= R_ESPNOW;
    if (prioBle >= 0) {
      g.activeMask |= R_BLE;
      g.bleLowDuty = (prioAp >= 0);
    }
    if (prioAp >= 0) g.activeMask |= R_WIFI_AP;
  } else if (prioAp >= 0) {
    // Web SoftAP stays anchored; BLE coexists in low-duty mode; Wi-Fi scan runs in 90 ms single-channel hops
    g.activeMask |= R_WIFI_AP;
    if (prioBle >= 0) {
      g.activeMask |= R_BLE;
      g.bleLowDuty = true;
    }
    if (prioScan >= 0) {
      const uint32_t cycle = nowMs / WIFI_HOP_PERIOD_MS;
      const uint32_t phase = nowMs % WIFI_HOP_PERIOD_MS;
      if (phase < WIFI_HOP_SLOT_MS) {
        hopSlotNow = true;
        g.activeMask |= R_WIFI_SCAN;
        g.wifiHopSlot = true;
        if (cycle != m_lastHopCycle || !m_prevHopSlot) {
          m_lastHopCycle = cycle;
          m_hopEdgePending = true;
        }
      }
    }
  } else {
    // STA/BLE only (no AP, no ESP-NOW, no PROM)
    if (prioBle >= 0 && prioScan < 0) {
      g.activeMask |= R_BLE;
    } else if (prioScan >= 0 && prioBle < 0) {
      g.activeMask |= R_WIFI_SCAN;
    } else if (prioBle >= 0 && prioScan >= 0) {
      if (prioBle > prioScan) {
        g.activeMask |= R_BLE;
      } else if (prioScan > prioBle) {
        g.activeMask |= R_WIFI_SCAN;
      } else {
        // Equal-priority BLE + Wi-Fi scan: clean 3.5 s time-division wheel
        if (((nowMs / TDM_SLOT_MS) & 1U) == 0U) g.activeMask |= R_BLE;
        else                                     g.activeMask |= R_WIFI_SCAN;
      }
    }
  }

  if (!hopSlotNow) m_hopEdgePending = false;
  m_prevHopSlot = hopSlotNow;

  m_grant = g;
  if (g.activeMask != prevActive) {
    eventBus().publish(BusEvent{ EV_RADIO_GRANT_CHANGED, nowMs, (int32_t)prevActive, (int32_t)g.activeMask, nullptr });
  }
  return m_grant;
}

RadioScheduler& radioSched() {
  static RadioScheduler g_sched;
  return g_sched;
}

void radioSchedBegin() {
  radioSched().reset();
}

void radioLease(RadioConsumerId id, uint16_t wantMask, uint8_t priority, uint16_t dutyMs, uint16_t periodMs) {
  radioSched().lease(id, wantMask, priority, dutyMs, periodMs, curMillisOrZero());
}

void radioRelease(RadioConsumerId id) {
  radioSched().release(id);
}

#ifdef ARDUINO
static void radioSchedApply(const RadioGrant& g) {
  // Apply BLE scan power/duty state cleanly
  if (g.activeMask & R_BLE) {
    if (!(g.activeMask & R_ESPNOW)) bleLowDuty(g.bleLowDuty);
    bleRadioOn();
  } else {
    bleRadioOff();
  }

  // Ensure CC1101 / nRF24 sleep if their leases were released or preempted (e.g. OTA)
  if (!(g.activeMask & R_SUBGHZ)) {
    subSleepIfUnleased();
  }
  if (!(g.activeMask & R_NRF24)) {
    nrf24SleepIfUnleased();
  }
}
#endif

RadioGrant radioSchedTick(uint32_t nowMs) {
  RadioGrant g = radioSched().tick(nowMs);
#ifdef ARDUINO
  radioSchedApply(g);
#endif
  return g;
}

RadioGrant radioGrant() {
  return radioSched().grant();
}

bool radioHasGrant(uint16_t bit) {
  return radioSched().hasGrant(bit);
}
