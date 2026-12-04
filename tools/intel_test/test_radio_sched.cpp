// ============================================================
//  test_radio_sched.cpp — Host C++17 unit tests for
//  RadioScheduler & EventBus (Epic 2.1).
// ============================================================
#include <cstdio>
#include <cstdlib>
#include "core/radio_sched.h"
#include "core/event_bus.h"

#define CHECK(cond) do { \
  if (!(cond)) { \
    std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    std::abort(); \
  } \
} while (0)

static void resetAll() {
  eventBus().clear();
  radioSchedBegin();
}

static void test_menu_navigation_preserves_bg_leases() {
  resetAll();
  // Background consumers: Intel wants BLE, BlackBox wants Sub-GHz
  radioSched().lease(RC_INTEL, R_BLE, RP_BG, 0, 0, 0);
  radioSched().lease(RC_BLACKBOX, R_SUBGHZ, RP_BG, 0, 0, 0);

  RadioGrant g = radioSched().tick(100);
  CHECK((g.activeMask & R_BLE) != 0);
  CHECK((g.activeMask & R_SUBGHZ) != 0);

  // User opens BLE section
  radioSched().lease(RC_UI, R_BLE, RP_NORMAL, 0, 0, 200);
  g = radioSched().tick(200);
  CHECK((g.activeMask & R_BLE) != 0);
  CHECK((g.activeMask & R_SUBGHZ) != 0);

  // User leaves BLE to main menu / Settings (releases RC_UI)
  radioSched().release(RC_UI);
  g = radioSched().tick(300);
  CHECK((g.activeMask & R_BLE) != 0);
  CHECK((g.activeMask & R_SUBGHZ) != 0);

  // User opens Sound (mic) section
  radioSched().lease(RC_UI, R_MIC, RP_NORMAL, 0, 0, 400);
  g = radioSched().tick(400);
  CHECK((g.activeMask & (R_BLE | R_SUBGHZ | R_MIC)) == (R_BLE | R_SUBGHZ | R_MIC));

  // User opens Gallery (no radio)
  radioSched().release(RC_UI);
  g = radioSched().tick(500);
  CHECK((g.activeMask & R_BLE) != 0);
  CHECK((g.activeMask & R_SUBGHZ) != 0);
  std::printf("OK   menu navigation preserves background Intel/BlackBox leases\n");
}

static void test_ota_exclusive_preemption_and_restore() {
  resetAll();
  radioSched().lease(RC_WEB_SSE, R_WIFI_AP | R_BLE | R_WIFI_SCAN, RP_NORMAL, 0, 0, 0);
  radioSched().lease(RC_INTEL, R_BLE, RP_BG, 0, 0, 0);
  radioSched().lease(RC_BLACKBOX, R_SUBGHZ, RP_BG, 0, 0, 0);

  RadioGrant g = radioSched().tick(10);
  CHECK((g.activeMask & (R_WIFI_AP | R_BLE | R_SUBGHZ)) == (R_WIFI_AP | R_BLE | R_SUBGHZ));
  CHECK(!g.exclusive);

  // OTA begins: exclusive lock on AP only, must suspend BLE, Scan, and Sub-GHz
  radioSched().lease(RC_OTA, R_WIFI_AP, RP_EXCLUSIVE, 0, 0, 20);
  g = radioSched().tick(20);
  CHECK(g.exclusive && g.exclusiveOwner == RC_OTA);
  CHECK(g.activeMask == R_WIFI_AP);
  CHECK((g.leasedMask & R_SUBGHZ) != 0);
  CHECK((g.activeMask & (R_BLE | R_WIFI_SCAN | R_SUBGHZ)) == 0);

  // OTA aborted/finished -> all stored lower-priority leases restore automatically
  radioSched().release(RC_OTA);
  g = radioSched().tick(30);
  CHECK(!g.exclusive);
  CHECK((g.activeMask & (R_WIFI_AP | R_BLE | R_SUBGHZ)) == (R_WIFI_AP | R_BLE | R_SUBGHZ));
  CHECK((g.activeMask & R_WIFI_SCAN) != 0);
  std::printf("OK   OTA exclusive lock suspends lower leases and restores on release\n");
}

static void test_ap_ble_wifi_scan_tdm_wheel() {
  resetAll();
  radioSched().lease(RC_WEB_SSE, R_WIFI_AP | R_BLE | R_WIFI_SCAN, RP_NORMAL, 0, 0, 0);

  // Cycle 0 [0..89 ms]: AP + low-duty BLE + 90 ms single-channel Wi-Fi scan slot
  RadioGrant g0 = radioSched().tick(0);
  CHECK((g0.activeMask & R_WIFI_AP) != 0);
  CHECK((g0.activeMask & R_BLE) != 0 && g0.bleLowDuty);
  CHECK((g0.activeMask & R_WIFI_SCAN) != 0 && g0.wifiHopSlot);
  CHECK(radioSched().consumeWifiHopEdge() == true);
  CHECK(radioSched().consumeWifiHopEdge() == false); // edge consumed once per slot

  // Within same slot at t=50 ms: still active, no duplicate edge
  RadioGrant g50 = radioSched().tick(50);
  CHECK(g50.wifiHopSlot && (g50.activeMask & R_WIFI_SCAN) != 0);
  CHECK(radioSched().consumeWifiHopEdge() == false);

  // Outside 90 ms slot (t=200 ms): AP + low-duty BLE remain on, Scan pauses
  RadioGrant g200 = radioSched().tick(200);
  CHECK((g200.activeMask & R_WIFI_AP) != 0);
  CHECK((g200.activeMask & R_BLE) != 0 && g200.bleLowDuty);
  CHECK((g200.activeMask & R_WIFI_SCAN) == 0 && !g200.wifiHopSlot);

  // Next 1500 ms cycle (t=1505 ms): opens cleanly with a new edge
  RadioGrant g1505 = radioSched().tick(1505);
  CHECK(g1505.wifiHopSlot && (g1505.activeMask & R_WIFI_SCAN) != 0);
  CHECK(radioSched().consumeWifiHopEdge() == true);
  std::printf("OK   AP + BLE(low-duty) + Wi-Fi 90 ms TDM hop wheel verified\n");
}

static void test_espnow_promiscuous_and_equal_tdm() {
  resetAll();
  // Locator ESP-NOW + BLE + background scan -> ESP-NOW suppresses Scan to keep Ch 6 locked
  radioSched().lease(RC_LOCATOR, R_ESPNOW | R_BLE, RP_REALTIME, 0, 0, 0);
  radioSched().lease(RC_WEB_SSE, R_WIFI_AP | R_WIFI_SCAN, RP_NORMAL, 0, 0, 0);
  RadioGrant g = radioSched().tick(10);
  CHECK((g.activeMask & R_ESPNOW) != 0);
  CHECK((g.activeMask & R_BLE) != 0);
  CHECK((g.activeMask & R_WIFI_AP) != 0);
  CHECK((g.activeMask & R_WIFI_SCAN) == 0);

  // Promiscuous capture suppresses BLE & Scan
  resetAll();
  radioSched().lease(RC_INTEL, R_BLE, RP_BG, 0, 0, 0);
  radioSched().lease(RC_UI, R_WIFI_PROM | R_WIFI_SCAN, RP_NORMAL, 0, 0, 0);
  g = radioSched().tick(10);
  CHECK((g.activeMask & R_WIFI_PROM) != 0);
  CHECK((g.activeMask & R_BLE) == 0);
  CHECK((g.activeMask & R_WIFI_SCAN) == 0);

  // Equal-priority BLE + Wi-Fi scan alternates every 3500 ms
  resetAll();
  radioSched().lease(RC_UI, R_WIFI_SCAN, RP_NORMAL, 0, 0, 0);
  radioSched().lease(RC_BLACKBOX, R_BLE, RP_NORMAL, 0, 0, 0);
  RadioGrant s0 = radioSched().tick(100);
  RadioGrant s1 = radioSched().tick(3600);
  CHECK((s0.activeMask & R_BLE) != 0 && (s0.activeMask & R_WIFI_SCAN) == 0);
  CHECK((s1.activeMask & R_WIFI_SCAN) != 0 && (s1.activeMask & R_BLE) == 0);
  std::printf("OK   ESP-NOW Ch6 lock, Promiscuous preemption & equal-prio 3.5s TDM verified\n");
}

static void test_duty_cycled_bg_lease() {
  resetAll();
  radioSched().lease(RC_INTEL, R_BLE, RP_BG, 3000, 15000, 1000);
  CHECK((radioSched().tick(1500).activeMask & R_BLE) != 0);
  CHECK((radioSched().tick(4000).activeMask & R_BLE) == 0);
  CHECK((radioSched().tick(15999).activeMask & R_BLE) == 0);
  CHECK((radioSched().tick(16000).activeMask & R_BLE) != 0);
  std::printf("OK   duty-cycled background BLE lease window (3s / 15s) verified\n");
}

struct BusSpy {
  int grantEvents = 0;
  int allEvents = 0;
  int32_t lastPrev = 0;
  int32_t lastNext = 0;
};

static void spyGrantCb(const BusEvent& ev, void* ctx) {
  BusSpy* s = (BusSpy*)ctx;
  s->grantEvents++;
  s->lastPrev = ev.a;
  s->lastNext = ev.b;
}

static void spyAnyCb(const BusEvent&, void* ctx) {
  ((BusSpy*)ctx)->allEvents++;
}

static void test_event_bus_pubsub() {
  resetAll();
  BusSpy spy;
  int h1 = eventBus().subscribe(EV_RADIO_GRANT_CHANGED, spyGrantCb, &spy);
  int h2 = eventBus().subscribe(EV_ANY, spyAnyCb, &spy);
  CHECK(h1 >= 0 && h2 >= 0 && eventBus().subscriberCount() == 2);

  radioSched().lease(RC_INTEL, R_BLE, RP_BG, 0, 0, 0);
  radioSched().tick(10);
  radioSched().tick(20); // no mask change -> no extra EV_RADIO_GRANT_CHANGED
  CHECK(spy.grantEvents == 1);
  CHECK(spy.lastPrev == R_NONE && spy.lastNext == R_BLE);

  eventBus().publish(BusEvent{ EV_SUB_BURST, 30, -52, 1, nullptr });
  CHECK(spy.grantEvents == 1 && spy.allEvents == 2);

  eventBus().unsubscribe(h1);
  eventBus().unsubscribe(h2);
  CHECK(eventBus().subscriberCount() == 0);
  std::printf("OK   EventBus typed pub/sub and EV_RADIO_GRANT_CHANGED transitions verified\n");
}

int main() {
  test_menu_navigation_preserves_bg_leases();
  test_ota_exclusive_preemption_and_restore();
  test_ap_ble_wifi_scan_tdm_wheel();
  test_espnow_promiscuous_and_equal_tdm();
  test_duty_cycled_bg_lease();
  test_event_bus_pubsub();
  std::printf("6 host radio scheduler test suites passed\n");
  return 0;
}
