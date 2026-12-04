// ============================================================
//  event_bus.h — Lightweight internal publish/subscribe event bus
//
//  Zero heap allocations, zero Arduino dependencies (host-testable).
//  Used to decouple RadioScheduler, UI sections, Intelligence Engine,
//  and BlackBox telemetry without circular header chains.
// ============================================================
#pragma once
#include <stdint.h>
#include <stddef.h>

enum EvType : uint8_t {
  EV_ANY = 0,
  EV_RADIO_GRANT_CHANGED = 1,   // a = prevActiveMask, b = newActiveMask
  EV_SECTION_CHANGED     = 2,   // a = sectionIndex (-1 main menu), b = entered (1/0)
  EV_BLE_SUMMARY         = 3,   // a = devCount, b = trackerCount
  EV_WIFI_SCAN_DONE      = 4,   // a = apCount, b = 0
  EV_SUB_BURST           = 5,   // a = peakDbm, b = bandIdx
  EV_INTEL_ALERT         = 6,   // a = alertKind, b = severity
  EV_OTA_STATE           = 7,   // a = active (1/0), b = ok (1/0)
};

struct BusEvent {
  EvType      type = EV_ANY;
  uint32_t    tsMs = 0;
  int32_t     a    = 0;
  int32_t     b    = 0;
  const void* ptr  = nullptr;
};

typedef void (*EventBusFn)(const BusEvent& ev, void* ctx);

class EventBus {
public:
  static constexpr int MAX_SUBS = 24;

  struct Sub {
    bool       used = false;
    EvType     filter = EV_ANY;
    EventBusFn fn = nullptr;
    void*      ctx = nullptr;
  };

  EventBus() = default;

  int subscribe(EvType filter, EventBusFn fn, void* ctx = nullptr) {
    if (!fn) return -1;
    for (int i = 0; i < MAX_SUBS; i++) {
      if (!m_subs[i].used) {
        m_subs[i].used = true;
        m_subs[i].filter = filter;
        m_subs[i].fn = fn;
        m_subs[i].ctx = ctx;
        return i;
      }
    }
    return -1;
  }

  void unsubscribe(int handle) {
    if (handle >= 0 && handle < MAX_SUBS) {
      m_subs[handle] = Sub{};
    }
  }

  void clear() {
    for (int i = 0; i < MAX_SUBS; i++) m_subs[i] = Sub{};
  }

  int subscriberCount() const {
    int n = 0;
    for (int i = 0; i < MAX_SUBS; i++) if (m_subs[i].used) n++;
    return n;
  }

  void publish(const BusEvent& ev) const {
    for (int i = 0; i < MAX_SUBS; i++) {
      const Sub& s = m_subs[i];
      if (!s.used || !s.fn) continue;
      if (s.filter == EV_ANY || s.filter == ev.type) {
        s.fn(ev, s.ctx);
      }
    }
  }

private:
  Sub m_subs[MAX_SUBS];
};

inline EventBus& eventBus() {
  static EventBus g_bus;
  return g_bus;
}
