// ============================================================
//  blackbox.cpp — TENGEN Black Box event detectors and
//  autonomous Watch ("Дозор") stealth scan cycle.
//  Storage -> blackbox_storage.cpp | Watch UI -> blackbox_screens.cpp.
// ============================================================
#include "core/blackbox.h"
#include "core/blackbox_internal.h"
#include <WiFi.h>
#include <esp_sleep.h>
#include <driver/gpio.h>
#include <math.h>
#include <string.h>
#include "core/board.h"
#include "core/crumb.h"
#include "core/timeutil.h"
#include "core/battery.h"
#include "core/leds.h"
#include "core/settings.h"
#include "core/power.h"
#include "core/menu.h"
#include "core/radio_sched.h"
#include "ble/ble.h"
#include "ble/devtypes.h"
#include "wifi/wifi.h"
#include "wifi/wifi_model.h"
#include "subghz/subghz.h"
#include "subghz/subghz_model.h"
#include "audio/audio_model.h"
#include "probe/ir.h"
#include "probe/nfc.h"
#include "gallery/astro.h"
#include "web/web.h"
#include "intel/intel.h"

// ---------- Event deduplication & presence tracking ----------
struct TrackedEnt {
  uint32_t id;
  uint32_t lastSeen;
  uint32_t lastLog;
  bool     present;
  char     label[24];
};
static const int MAX_KNOWN_TRK = 24;
static TrackedEnt s_known[MAX_KNOWN_TRK];
static int        s_knownN = 0;

struct CoolItem { uint32_t id; uint32_t t; };
static const int MAX_COOL = 16;
static CoolItem s_trkCool[MAX_COOL];
static CoolItem s_nearCool[MAX_COOL];

static uint32_t s_lastSample    = 0;
static uint32_t s_lastSubEvents = 0;
static uint32_t s_lastSubLogMs  = 0;
static uint32_t s_lastIrGen     = 0;
static uint32_t s_lastNfcGen    = 0;
static uint32_t s_lastPeakLogMs = 0;

// ---------- Autonomous Watch ("Дозор") state ----------
enum { WS_IDLE = 0, WS_BLE, WS_WIFI, WS_SUB };
static bool     s_watchOn      = false;
static bool     s_stealth      = false;
static uint32_t s_watchStartMs = 0;
static uint32_t s_watchTouchMs = 0;
static int      s_watchPhase   = WS_IDLE;
static uint32_t s_phaseStartMs = 0;
static uint32_t s_nextCycleMs  = 0;
static int      s_watchWifiN   = 0;
static bool     s_watchWifiOk  = false;
static bool     s_watchSubOk   = false;
static uint32_t s_watchSubBase = 0;

// ---------- Helpers ----------
static uint32_t currentTs(uint8_t& flagsOut) {
  if (astroTimeKnown()) {
    flagsOut |= BBF_TIME_OK;
    return (uint32_t)astroUnixNow();
  }
  return millis() / 1000UL;
}

static bool coolCheck(CoolItem* arr, int n, uint32_t id, uint32_t now, uint32_t cdMs) {
  int empty = -1, oldest = 0;
  for (int i = 0; i < n; i++) {
    if (arr[i].id == id && arr[i].t != 0) {
      if (msSince(now, arr[i].t) < cdMs) return false;
      arr[i].t = now ? now : 1;
      return true;
    }
    if (arr[i].t == 0 && empty < 0) empty = i;
    if (arr[i].t < arr[oldest].t) oldest = i;
  }
  int slot = empty >= 0 ? empty : oldest;
  arr[slot].id = id;
  arr[slot].t  = now ? now : 1;
  return true;
}

void bbLogEvent(BBEventKind kind, uint8_t sev, int8_t rssi, uint32_t meta, const char* label) {
  if (!bbStorageReady()) return;
  BBEvent ev = {};
  uint8_t fl = s_watchOn ? BBF_WATCH : 0;
  ev.ts    = currentTs(fl);
  ev.kind  = (uint8_t)kind;
  ev.flags = fl;
  ev.rssi  = rssi;
  ev.sev   = sev;
  ev.meta  = meta;
  if (label && label[0]) strlcpy(ev.label, label, sizeof(ev.label));
  bbStoragePushEvent(ev);
}

// ---------- BLE snapshot & event detector ----------
struct BleSnapCtx {
  uint32_t now;
  uint16_t total;
  uint8_t  trackers;
  uint8_t  known;
  int8_t   peakRssi;
};

static void bleSnapCb(uint32_t id, float rssiF, uint8_t rawType, const char* typeStr,
                      const char* vendor, const char* name, const char* label, int8_t txPwr, void* ctx) {
  (void)typeStr; (void)txPwr;
  BleSnapCtx* c = (BleSnapCtx*)ctx;
  int rssi = (int)lroundf(rssiF);
  c->total++;
  if (rssi > c->peakRssi) c->peakRssi = (int8_t)constrain(rssi, -127, 0);

  // Known (labeled) device presence tracking
  if (label && label[0]) {
    c->known++;
    int idx = -1;
    for (int i = 0; i < s_knownN; i++) if (s_known[i].id == id) { idx = i; break; }
    if (idx < 0 && s_knownN < MAX_KNOWN_TRK) {
      idx = s_knownN++;
      s_known[idx] = {};
      s_known[idx].id = id;
    }
    if (idx >= 0) {
      strlcpy(s_known[idx].label, label, sizeof(s_known[idx].label));
      s_known[idx].lastSeen = c->now;
      if (!s_known[idx].present) {
        s_known[idx].present = true;
        if (s_known[idx].lastLog == 0 || msSince(c->now, s_known[idx].lastLog) > 60000UL) {
          s_known[idx].lastLog = c->now;
          bbLogEvent(BBE_KNOWN_IN, 0, (int8_t)constrain(rssi, -127, 0), id, label);
        }
      }
    }
  }

  // Tracker spotted (5 min cooldown per entity)
  if (rawType == T_TRACKER) {
    c->trackers++;
    if (coolCheck(s_trkCool, MAX_COOL, id, c->now, 300000UL)) {
      char lbl[36];
      if (label && label[0]) strlcpy(lbl, label, sizeof lbl);
      else if (name && name[0]) strlcpy(lbl, name, sizeof lbl);
      else if (vendor && vendor[0]) snprintf(lbl, sizeof lbl, "%s tracker", vendor);
      else strlcpy(lbl, "BLE Tracker", sizeof lbl);
      bbLogEvent(BBE_TRACKER, 2, (int8_t)constrain(rssi, -127, 0), id, lbl);
    }
  }

  // Very close unknown contact (>= -56 dBm, 3 min cooldown)
  if ((!label || !label[0]) && rssi >= -56) {
    if (coolCheck(s_nearCool, MAX_COOL, id, c->now, 180000UL)) {
      char lbl[36];
      if (name && name[0]) strlcpy(lbl, name, sizeof lbl);
      else if (vendor && vendor[0]) snprintf(lbl, sizeof lbl, "%s (%s)", vendor, typeName(rawType));
      else strlcpy(lbl, typeName(rawType), sizeof lbl);
      bbLogEvent(BBE_NEAR_CONTACT, 1, (int8_t)constrain(rssi, -127, 0), id, lbl);
    }
  }
}

static void checkKnownDepartures(uint32_t now) {
  for (int i = 0; i < s_knownN; i++) {
    if (s_known[i].present && msSince(now, s_known[i].lastSeen) > 60000UL) {
      s_known[i].present = false;
      s_known[i].lastLog = now;
      bbLogEvent(BBE_KNOWN_OUT, 0, -127, s_known[i].id, s_known[i].label);
    }
  }
}

static void recordSnapshot(uint32_t now, bool wifiValid, uint8_t wifiN, uint16_t wifiPps, bool subValid, uint16_t subDelta) {
  BleSnapCtx b = { now, 0, 0, 0, -127 };
  bleForEachEnt(bleSnapCb, &b);
  checkKnownDepartures(now);

  BBFrame fr = {};
  uint8_t fl = 0;
  fr.ts = currentTs(fl);
  if (s_watchOn) fl |= BBF_WATCH;
  if (batUsb())  fl |= BBF_USB;
  if (wifiValid) fl |= BBF_WIFI_ON;
  if (subValid)  fl |= BBF_SUB_ON;
  fr.flags       = fl;
  fr.bleTotal    = b.total;
  fr.bleTrackers = b.trackers;
  fr.bleKnown    = b.known;
  fr.blePeakRssi = b.peakRssi;
  fr.wifiNets    = wifiN;
  fr.wifiPps     = wifiPps;
  fr.subBursts   = subDelta;
  fr.subFloor    = subValid ? (int8_t)constrain((int)lroundf(g_floor), -127, 0) : -127;
  fr.audioDb     = g_micOk ? (int8_t)constrain((int)lroundf(g_au.level), -100, 0) : -100;
  fr.batSoc      = g_bat.ok ? (uint8_t)constrain(g_bat.soc, 0, 100) : 0;

  // Compute composite 0..100 RF activity/threat score
  int score = 0;
  score += min((int)b.total * 2, 30);
  score += min((int)b.trackers * 22, 44);
  if (b.peakRssi > -62) score += min((b.peakRssi + 62) * 2, 20);
  if (wifiValid) score += min((int)wifiN / 2, 15);
  if (subDelta > 0) score += min((int)subDelta * 12, 25);
  fr.threat = (uint8_t)constrain(score, 0, 100);

  bbStoragePushFrame(fr);
  s_lastSample = now;

  if (fr.threat >= 75 && msSince(now, s_lastPeakLogMs) > 180000UL) {
    s_lastPeakLogMs = now;
    char lbl[36];
    snprintf(lbl, sizeof lbl, "RF Threat %u%% (BLE:%u)", (unsigned)fr.threat, (unsigned)fr.bleTotal);
    bbLogEvent(BBE_THREAT_PEAK, 2, fr.blePeakRssi, fr.threat, lbl);
  }
}

// ---------- Passive event hooks (IR, NFC, Sub-GHz) ----------
static void pollPassiveEvents(uint32_t now) {
  if (g_ir.gen != s_lastIrGen) {
    s_lastIrGen = g_ir.gen;
    if (g_ir.have && !g_ir.last.rep) {
      char lbl[36];
      snprintf(lbl, sizeof lbl, "%s %s", g_ir.last.proto, g_ir.last.brand ? g_ir.last.brand : "");
      bbLogEvent(BBE_IR_CMD, 0, -127, g_ir.last.cmd, lbl);
    }
  }
  if (g_nfc.gen != s_lastNfcGen) {
    s_lastNfcGen = g_nfc.gen;
    if (g_nfc.have) {
      bbLogEvent(BBE_NFC_TAG, 0, -127, g_nfc.taps, g_nfc.last.fam[0] ? g_nfc.last.fam : "NFC Card");
    }
  }
  if (g_events > s_lastSubEvents) {
    uint32_t diff = g_events - s_lastSubEvents;
    s_lastSubEvents = g_events;
    if (msSince(now, s_lastSubLogMs) > 10000UL && g_evN > 0) {
      s_lastSubLogMs = now;
      const Burst& b = g_ev[0];
      char lbl[36];
      snprintf(lbl, sizeof lbl, "%s burst (%ums)", BANDS[g_band % N_BANDS].name, (unsigned)b.durMs);
      bbLogEvent(BBE_SUB_BURST, 1, b.peak, (uint32_t)(BANDS[g_band % N_BANDS].mon * 1000.0f), lbl);
    }
    (void)diff;
  }
}

// ---------- Autonomous Watch cycle ----------
bool     bbWatchActive()          { return s_watchOn; }
bool     bbWatchStealth()         { return s_stealth; }
uint32_t bbWatchStartMs()         { return s_watchStartMs; }
uint16_t bbWatchIntervalSec()     { return batUsb() ? 15 : 30; }
void     bbWatchTouch(uint32_t now) { s_watchTouchMs = now; }
void     bbWatchResetSample(uint32_t now) { s_lastSample = now; }

static void watchStopRadios() {
  radioRelease(RC_BLACKBOX);
  radioSchedTick(millis());
  if (s_watchSubOk) { subWebStop(); s_watchSubOk = false; }
  wifiRadioOff();
  s_watchPhase = WS_IDLE;
}

// Battery-only light sleep during Stealth Watch idle gaps (1.5 s WDT-safe slices).
// Wakes immediately on side button or wheel press; never runs on USB so Serial/PC link stays live.
static void watchLightSleep(uint32_t now) {
  int32_t rem = (int32_t)(s_nextCycleMs - now);
  if (rem < 150) return;
  uint32_t slpMs = (uint32_t)min(rem, (int32_t)1500);
  if (digitalRead(PIN_USER_KEY) == LOW || digitalRead(PIN_ENC_KEY) == LOW) return;

  crumbFeed();
  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
  gpio_wakeup_enable((gpio_num_t)PIN_USER_KEY, GPIO_INTR_LOW_LEVEL);
  gpio_wakeup_enable((gpio_num_t)PIN_ENC_KEY,  GPIO_INTR_LOW_LEVEL);
  esp_sleep_enable_gpio_wakeup();
  esp_sleep_enable_timer_wakeup((uint64_t)slpMs * 1000ULL);

  esp_light_sleep_start();

  esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
  gpio_wakeup_disable((gpio_num_t)PIN_USER_KEY);
  gpio_wakeup_disable((gpio_num_t)PIN_ENC_KEY);
  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
  crumbFeed();

  if (cause == ESP_SLEEP_WAKEUP_GPIO) {
    powerTouch();
    s_stealth = false;
    s_watchTouchMs = millis();
  }
}

void bbWatchSetArmed(bool on, uint32_t now) {
  if (s_watchOn == on) return;
  s_watchOn = on;
  s_watchTouchMs = now;
  if (on) {
    s_watchStartMs = now;
    s_watchPhase   = WS_IDLE;
    s_nextCycleMs  = now + 300;
    s_watchSubBase = g_events;
    s_stealth      = false;
    ledsOff();
    bbLogEvent(BBE_WATCH_START, 0, -127, bbWatchIntervalSec(), batUsb() ? "Watch USB 15s" : "Watch BAT 30s");
  } else {
    watchStopRadios();
    s_stealth = false;
    if (g_screenOff) { g_screenOff = false; applyBrightness(); }
    bbLogEvent(BBE_WATCH_STOP, 0, -127, (now - s_watchStartMs) / 1000UL, "Watch stopped");
    bbFlush();
  }
}

static void watchCycleTick(uint32_t now) {
  if (!s_watchOn) return;

  // Enter stealth (screen off + LEDs off) after 6 s without touch
  if (!s_stealth && !g_screenOff && msSince(now, s_watchTouchMs) > 6000UL) {
    s_stealth = true;
    g_screenOff = true;
    analogWrite(TFT_BL, 0);
    ledsOff();
  } else if (s_stealth && !g_screenOff) {
    // User woke screen via powerTouch()
    s_stealth = false;
    s_watchTouchMs = now;
  }

  // Keep Sub-GHz ticking when active
  if (s_watchSubOk) subWebTick(now);

  switch (s_watchPhase) {
    case WS_IDLE:
      if ((int32_t)(now - s_nextCycleMs) >= 0) {
        s_watchPhase   = WS_BLE;
        s_phaseStartMs = now;
        s_watchWifiOk  = false;
        s_watchWifiN   = 0;
        s_watchSubBase = g_events;
        radioLease(RC_BLACKBOX, R_BLE | R_SUBGHZ, RP_NORMAL);
        radioSchedTick(now);
        if (!s_watchSubOk) s_watchSubOk = subWebUse(G_MONITOR, 1);  // 433.92 MHz burst monitor
      } else if (s_stealth && !batUsb() && !s_watchSubOk) {
        watchLightSleep(now);
      }
      break;

    case WS_BLE:
      // 3.5 s BLE scan window
      if (msSince(now, s_phaseStartMs) >= 3500UL) {
        radioLease(RC_BLACKBOX, R_WIFI_SCAN | R_SUBGHZ, RP_NORMAL);
        radioSchedTick(now);
        WiFi.mode(WIFI_STA);
        WiFi.disconnect(true, false);
        WiFi.scanNetworks(true, true);   // async passive/active quick scan
        s_watchPhase   = WS_WIFI;
        s_phaseStartMs = now;
      }
      break;

    case WS_WIFI: {
      int n = WiFi.scanComplete();
      if (n >= 0 || msSince(now, s_phaseStartMs) >= 3500UL) {
        if (n >= 0) {
          s_watchWifiN  = min(n, 255);
          s_watchWifiOk = true;
          IntelWifiAp iw[32];
          int iwN = 0;
          for (int i = 0; i < n && iwN < 32; i++) {
            wifi_ap_record_t* r = (wifi_ap_record_t*)WiFi.getScanInfoByIndex(i);
            if (!r) continue;
            IntelWifiAp& a = iw[iwN++];
            memset(&a, 0, sizeof(a));
            memcpy(a.bssid, r->bssid, 6);
            strlcpy(a.ssid, (const char*)r->ssid, sizeof(a.ssid));
            a.rssi = r->rssi;
            a.enc = (uint8_t)r->authmode;
            const char* v = ouiName(r->bssid);
            a.hotspot = (v && (!strncmp(v, "Apple", 5) || !strncmp(v, "Samsung", 7) || !strncmp(v, "Xiaomi", 6))) ||
                        strstr(a.ssid, "iPhone") || strstr(a.ssid, "Android");
          }
          if (iwN > 0) intelFeedWifi(iw, iwN);
          WiFi.scanDelete();
        }
        wifiRadioOff();
        uint16_t subDelta = (uint16_t)min((uint32_t)65535, g_events - s_watchSubBase);
        recordSnapshot(now, s_watchWifiOk, (uint8_t)s_watchWifiN, 0, s_watchSubOk, subDelta);
        // On battery, sleep CC1101 between cycles; on USB keep it listening continuously
        radioLease(RC_BLACKBOX, batUsb() ? R_SUBGHZ : R_NONE, RP_BG);
        radioSchedTick(now);
        if (!batUsb() && s_watchSubOk) { subWebStop(); s_watchSubOk = false; }
        s_watchPhase  = WS_IDLE;
        s_nextCycleMs = now + (uint32_t)bbWatchIntervalSec() * 1000UL;
      }
      break;
    }
  }
}

void bbTick(uint32_t now) {
  if (!bbStorageReady()) return;

  pollPassiveEvents(now);

  if (s_watchOn) {
    watchCycleTick(now);
  } else {
    // Passive auto-log when any radio/web section is actively running
    bool anyActive = bleRadioActive() || g_wEverScanned || navActive(&webSection) ||
                     navActive(&subghzSection) || navActive(&wifiSection) || navActive(&bleSection);
    uint32_t period = batUsb() ? 15000UL : 30000UL;
    if (anyActive && msSince(now, s_lastSample) >= period) {
      bool wifiValid = !g_aps.empty();
      uint8_t wifiN  = (uint8_t)min((size_t)255, g_aps.size());
      uint16_t pps   = 0;
      for (int ch = 1; ch <= CH_MAX; ch++) pps += (uint16_t)(g_ppsMgmt[ch] + g_ppsData[ch]);
      bool subValid  = navActive(&subghzSection) || g_ccOk;
      static uint32_t s_prevAutoSub = 0;
      uint16_t subD  = (uint16_t)min((uint32_t)65535, g_events - s_prevAutoSub);
      s_prevAutoSub  = g_events;
      recordSnapshot(now, wifiValid, wifiN, pps, subValid, subD);
    }
  }

  bbStorageMaybeFlush(now, !s_watchOn || s_watchPhase == WS_IDLE);
}
