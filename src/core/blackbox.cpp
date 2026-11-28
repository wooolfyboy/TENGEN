// ============================================================
//  blackbox.cpp — TENGEN Black Box (PSRAM ring + LittleFS segments)
//                 and autonomous Watch ("Дозор") stealth recorder.
// ============================================================
#include "core/blackbox.h"
#include <LittleFS.h>
#include <WiFi.h>
#include <math.h>
#include <string.h>
#include "core/psram.h"
#include "core/timeutil.h"
#include "core/battery.h"
#include "core/display.h"
#include "core/theme.h"
#include "core/ui.h"
#include "core/lang.h"
#include "core/leds.h"
#include "core/settings.h"
#include "core/power.h"
#include "core/menu.h"
#include "core/crumb.h"
#include "core/jsonutil.h"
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

// ---------- Storage constants ----------
static const int      BB_RAM_FRAMES    = 4096;        // 128 KB in PSRAM (17..34 h)
static const int      BB_RAM_EVENTS    = 1024;        // 48 KB in PSRAM
static const int      BB_F_SEGS        = 8;           // /bb/f0..f7.bin
static const uint32_t BB_F_SEG_MAX     = 200000;      // 200 KB/seg -> 1.6 MB max
static const int      BB_E_SEGS        = 4;           // /bb/e0..e3.bin
static const uint32_t BB_E_SEG_MAX     = 96000;       // 96 KB/seg  -> 384 KB max
static const uint32_t BB_FS_CAP        = BB_F_SEGS * BB_F_SEG_MAX + BB_E_SEGS * BB_E_SEG_MAX;
static const uint32_t BB_FLUSH_MS      = 300000UL;    // flush every 5 minutes
static const uint32_t BB_META_MAGIC    = 0x54474231;  // "TGB1"

struct __attribute__((packed)) BBMeta {
  uint32_t magic;
  uint8_t  fSeg;
  uint8_t  eSeg;
  uint16_t pad;
  uint32_t totalFrames;
  uint32_t totalEvents;
};

// ---------- PSRAM ring buffers ----------
static BBFrame* s_frames     = nullptr;
static BBEvent* s_events     = nullptr;
static uint32_t s_fHead      = 0;   // monotonic write counter (index = seq % BB_RAM_FRAMES)
static uint32_t s_fCount     = 0;   // valid items in RAM (<= BB_RAM_FRAMES)
static uint32_t s_fFlushed   = 0;   // monotonic counter already written to LittleFS
static uint32_t s_eHead      = 0;
static uint32_t s_eCount     = 0;
static uint32_t s_eFlushed   = 0;

static bool     s_fsOk       = false;
static uint8_t  s_fSeg       = 0;
static uint8_t  s_eSeg       = 0;
static uint32_t s_totFrames  = 0;
static uint32_t s_totEvents  = 0;
static uint32_t s_fsUsed     = 0;
static uint32_t s_lastFlush  = 0;
static uint32_t s_lastSample = 0;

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

// Watch UI state
enum { W_SCR_STATUS = 0, W_SCR_EVENTS, W_SCR_ARCHIVE, W_SCR_NUM };
static int      s_wScr         = W_SCR_STATUS;
static int      s_evScroll     = 0;
static bool     s_clearConfirm = false;
static uint32_t s_clearConfMs  = 0;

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

static void segPath(char* out, size_t n, char kind, uint8_t idx) {
  snprintf(out, n, "/bb/%c%u.bin", kind, (unsigned)idx);
}

static void recalcFsUsed() {
  if (!s_fsOk) { s_fsUsed = 0; return; }
  uint32_t sum = 0;
  char p[24];
  for (uint8_t i = 0; i < BB_F_SEGS; i++) {
    segPath(p, sizeof p, 'f', i);
    if (LittleFS.exists(p)) { File f = LittleFS.open(p, "r"); if (f) { sum += f.size(); f.close(); } }
  }
  for (uint8_t i = 0; i < BB_E_SEGS; i++) {
    segPath(p, sizeof p, 'e', i);
    if (LittleFS.exists(p)) { File f = LittleFS.open(p, "r"); if (f) { sum += f.size(); f.close(); } }
  }
  s_fsUsed = sum;
}

static void saveMeta() {
  if (!s_fsOk) return;
  BBMeta m = { BB_META_MAGIC, s_fSeg, s_eSeg, 0, s_totFrames, s_totEvents };
  File f = LittleFS.open("/bb/meta.bin", "w");
  if (f) { f.write((const uint8_t*)&m, sizeof(m)); f.close(); }
}

static void pushFrameRam(const BBFrame& fr) {
  if (!s_frames) return;
  s_frames[s_fHead % BB_RAM_FRAMES] = fr;
  s_fHead++;
  if (s_fCount < BB_RAM_FRAMES) s_fCount++;
}

static void pushEventRam(const BBEvent& ev) {
  if (!s_events) return;
  s_events[s_eHead % BB_RAM_EVENTS] = ev;
  s_eHead++;
  if (s_eCount < BB_RAM_EVENTS) s_eCount++;
}

static void loadExistingFromFs() {
  if (!s_fsOk) return;
  if (!LittleFS.exists("/bb")) LittleFS.mkdir("/bb");

  BBMeta m = {};
  if (LittleFS.exists("/bb/meta.bin")) {
    File f = LittleFS.open("/bb/meta.bin", "r");
    if (f && f.read((uint8_t*)&m, sizeof(m)) == sizeof(m) && m.magic == BB_META_MAGIC) {
      s_fSeg      = m.fSeg % BB_F_SEGS;
      s_eSeg      = m.eSeg % BB_E_SEGS;
      s_totFrames = m.totalFrames;
      s_totEvents = m.totalEvents;
    }
    if (f) f.close();
  }

  // Load segments in chronological order: (cur+1) .. cur
  char p[24];
  BBFrame fr;
  for (int step = 1; step <= BB_F_SEGS; step++) {
    uint8_t seg = (s_fSeg + step) % BB_F_SEGS;
    segPath(p, sizeof p, 'f', seg);
    if (!LittleFS.exists(p)) continue;
    File f = LittleFS.open(p, "r");
    if (!f) continue;
    while (f.read((uint8_t*)&fr, sizeof(fr)) == sizeof(fr)) pushFrameRam(fr);
    f.close();
  }
  s_fFlushed = s_fHead;

  BBEvent ev;
  for (int step = 1; step <= BB_E_SEGS; step++) {
    uint8_t seg = (s_eSeg + step) % BB_E_SEGS;
    segPath(p, sizeof p, 'e', seg);
    if (!LittleFS.exists(p)) continue;
    File f = LittleFS.open(p, "r");
    if (!f) continue;
    while (f.read((uint8_t*)&ev, sizeof(ev)) == sizeof(ev)) pushEventRam(ev);
    f.close();
  }
  s_eFlushed = s_eHead;
  recalcFsUsed();
}

void bbBegin() {
  if (!s_frames) s_frames = psAlloc<BBFrame>(BB_RAM_FRAMES);
  if (!s_events) s_events = psAlloc<BBEvent>(BB_RAM_EVENTS);
  s_fsOk = LittleFS.begin(true);
  if (s_fsOk) loadExistingFromFs();
  s_lastFlush  = millis();
  s_lastSample = millis();
}

void bbFlush() {
  if (!s_fsOk || !s_frames || !s_events) return;
  uint32_t dF = s_fHead - s_fFlushed;
  uint32_t dE = s_eHead - s_eFlushed;
  if (!dF && !dE) return;

  crumb("bb flush");
  char p[24];

  if (dF > 0) {
    if (dF > BB_RAM_FRAMES) { s_fFlushed = s_fHead - BB_RAM_FRAMES; dF = BB_RAM_FRAMES; }
    segPath(p, sizeof p, 'f', s_fSeg);
    File f = LittleFS.open(p, "a");
    if (f) {
      if (f.size() + dF * sizeof(BBFrame) > BB_F_SEG_MAX) {
        f.close();
        s_fSeg = (s_fSeg + 1) % BB_F_SEGS;
        segPath(p, sizeof p, 'f', s_fSeg);
        f = LittleFS.open(p, "w");
      }
      if (f) {
        for (uint32_t seq = s_fFlushed; seq < s_fHead; seq++) {
          f.write((const uint8_t*)&s_frames[seq % BB_RAM_FRAMES], sizeof(BBFrame));
        }
        f.close();
        s_fFlushed = s_fHead;
      }
    }
  }

  if (dE > 0) {
    if (dE > BB_RAM_EVENTS) { s_eFlushed = s_eHead - BB_RAM_EVENTS; dE = BB_RAM_EVENTS; }
    segPath(p, sizeof p, 'e', s_eSeg);
    File f = LittleFS.open(p, "a");
    if (f) {
      if (f.size() + dE * sizeof(BBEvent) > BB_E_SEG_MAX) {
        f.close();
        s_eSeg = (s_eSeg + 1) % BB_E_SEGS;
        segPath(p, sizeof p, 'e', s_eSeg);
        f = LittleFS.open(p, "w");
      }
      if (f) {
        for (uint32_t seq = s_eFlushed; seq < s_eHead; seq++) {
          f.write((const uint8_t*)&s_events[seq % BB_RAM_EVENTS], sizeof(BBEvent));
        }
        f.close();
        s_eFlushed = s_eHead;
      }
    }
  }

  saveMeta();
  recalcFsUsed();
  s_lastFlush = millis();
}

void bbClear() {
  s_fHead = s_fCount = s_fFlushed = 0;
  s_eHead = s_eCount = s_eFlushed = 0;
  s_totFrames = s_totEvents = 0;
  s_fSeg = s_eSeg = 0;
  s_evScroll = 0;
  if (s_fsOk) {
    char p[24];
    for (uint8_t i = 0; i < BB_F_SEGS; i++) { segPath(p, sizeof p, 'f', i); LittleFS.remove(p); }
    for (uint8_t i = 0; i < BB_E_SEGS; i++) { segPath(p, sizeof p, 'e', i); LittleFS.remove(p); }
    LittleFS.remove("/bb/meta.bin");
    recalcFsUsed();
  }
}

void bbLogEvent(BBEventKind kind, uint8_t sev, int8_t rssi, uint32_t meta, const char* label) {
  if (!s_events) return;
  BBEvent ev = {};
  uint8_t fl = s_watchOn ? BBF_WATCH : 0;
  ev.ts    = currentTs(fl);
  ev.kind  = (uint8_t)kind;
  ev.flags = fl;
  ev.rssi  = rssi;
  ev.sev   = sev;
  ev.meta  = meta;
  if (label && label[0]) strlcpy(ev.label, label, sizeof(ev.label));
  pushEventRam(ev);
  s_totEvents++;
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

  pushFrameRam(fr);
  s_totFrames++;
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
static uint16_t watchIntervalSec() { return batUsb() ? 15 : 30; }

static void watchStopRadios() {
  if (s_watchSubOk) { subWebStop(); s_watchSubOk = false; }
  wifiRadioOff();
  bleRadioOff();
  s_watchPhase = WS_IDLE;
}

static void watchSetArmed(bool on, uint32_t now) {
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
    bbLogEvent(BBE_WATCH_START, 0, -127, watchIntervalSec(), batUsb() ? "Watch USB 15s" : "Watch BAT 30s");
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
        bleLowDuty(false);
        bleRadioOn();
        if (!s_watchSubOk) s_watchSubOk = subWebUse(G_MONITOR, 1);  // 433.92 MHz burst monitor
      }
      break;

    case WS_BLE:
      // 3.5 s BLE scan window
      if (msSince(now, s_phaseStartMs) >= 3500UL) {
        bleRadioOff();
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
          WiFi.scanDelete();
        }
        wifiRadioOff();
        uint16_t subDelta = (uint16_t)min((uint32_t)65535, g_events - s_watchSubBase);
        recordSnapshot(now, s_watchWifiOk, (uint8_t)s_watchWifiN, 0, s_watchSubOk, subDelta);
        // On battery, sleep CC1101 between cycles; on USB keep it listening continuously
        if (!batUsb() && s_watchSubOk) { subWebStop(); s_watchSubOk = false; }
        s_watchPhase  = WS_IDLE;
        s_nextCycleMs = now + (uint32_t)watchIntervalSec() * 1000UL;
      }
      break;
    }
  }
}

void bbTick(uint32_t now) {
  if (!s_frames || !s_events) return;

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

  // Batched wear-safe flush to LittleFS (every 5 min or 64 frames / 32 events)
  uint32_t dF = s_fHead - s_fFlushed;
  uint32_t dE = s_eHead - s_eFlushed;
  bool safeToFlush = (!s_watchOn || s_watchPhase == WS_IDLE);
  if (safeToFlush && ((dF >= 64 || dE >= 32) || ((dF > 0 || dE > 0) && msSince(now, s_lastFlush) >= BB_FLUSH_MS))) {
    bbFlush();
  }
}

// ---------- Read helpers ----------
bool bbWatchActive() { return s_watchOn; }

void bbGetStats(BBStats& out) {
  out.fsOk         = s_fsOk;
  out.watchOn      = s_watchOn;
  out.stealth      = s_stealth;
  out.totalFrames  = s_totFrames;
  out.totalEvents  = s_totEvents;
  out.ramFrames    = s_fCount;
  out.ramEvents    = s_eCount;
  out.fsUsedBytes  = s_fsUsed;
  out.fsCapBytes   = BB_FS_CAP;
  out.dirtyFrames  = s_fHead - s_fFlushed;
  out.dirtyEvents  = s_eHead - s_eFlushed;
  out.lastFlushMs  = s_lastFlush;
  out.watchStartMs = s_watchStartMs;
  out.intervalSec  = watchIntervalSec();
}

int bbCopyRecentFrames(BBFrame* out, int maxN) {
  if (!s_frames || !s_fCount || maxN <= 0) return 0;
  int n = min((int)s_fCount, maxN);
  uint32_t startSeq = s_fHead - n;
  for (int i = 0; i < n; i++) out[i] = s_frames[(startSeq + i) % BB_RAM_FRAMES];
  return n;
}

int bbCopyRecentEvents(BBEvent* out, int maxN) {
  if (!s_events || !s_eCount || maxN <= 0) return 0;
  int n = min((int)s_eCount, maxN);
  for (int i = 0; i < n; i++) out[i] = s_events[(s_eHead - 1 - i) % BB_RAM_EVENTS];
  return n;
}

// ---------- JSON API (/api/bb/*) ----------
void bbInfoJson(String& o) {
  BBStats st; bbGetStats(st);
  o.reserve(256);
  o = "{\"ok\":true,\"fs\":"; o += st.fsOk ? "true" : "false";
  o += ",\"watch\":"; o += st.watchOn ? "true" : "false";
  o += ",\"intv\":"; o += st.intervalSec;
  o += ",\"frames\":"; o += st.ramFrames;
  o += ",\"events\":"; o += st.ramEvents;
  o += ",\"totF\":"; o += st.totalFrames;
  o += ",\"totE\":"; o += st.totalEvents;
  o += ",\"used\":"; o += st.fsUsedBytes;
  o += ",\"cap\":"; o += st.fsCapBytes;
  o += ",\"dirty\":"; o += (st.dirtyFrames + st.dirtyEvents);
  o += ",\"now\":"; o += (uint32_t)(astroTimeKnown() ? astroUnixNow() : (millis() / 1000UL));
  o += ",\"timeOk\":"; o += astroTimeKnown() ? "true" : "false";
  o += '}';
}

void bbFramesJson(String& o, uint32_t sinceTs, int limit) {
  if (limit <= 0 || limit > 400) limit = 240;
  o.reserve(limit * 44 + 64);
  o = "{\"t\":"; o += (uint32_t)(astroTimeKnown() ? astroUnixNow() : (millis() / 1000UL));
  o += ",\"tok\":"; o += astroTimeKnown() ? "true" : "false";
  o += ",\"f\":[";
  if (s_frames && s_fCount > 0) {
    uint32_t startSeq = s_fHead - s_fCount;
    // Collect matching indices first so we can downsample or slice last `limit`
    uint32_t firstMatch = s_fHead;
    for (uint32_t seq = startSeq; seq < s_fHead; seq++) {
      const BBFrame& fr = s_frames[seq % BB_RAM_FRAMES];
      if (!sinceTs || fr.ts >= sinceTs) { firstMatch = seq; break; }
    }
    uint32_t avail = (firstMatch < s_fHead) ? (s_fHead - firstMatch) : 0;
    uint32_t step = (avail > (uint32_t)limit) ? ((avail + limit - 1) / limit) : 1;
    bool first = true;
    for (uint32_t seq = firstMatch; seq < s_fHead; seq += step) {
      const BBFrame& fr = s_frames[seq % BB_RAM_FRAMES];
      if (!first) o += ',';
      first = false;
      // Compact array: [ts, flags, threat, bleTotal, bleTrackers, bleKnown, blePeakRssi, wifiNets, wifiPps, subBursts, subFloor, audioDb, batSoc]
      o += '[';
      o += fr.ts; o += ','; o += fr.flags; o += ','; o += fr.threat; o += ',';
      o += fr.bleTotal; o += ','; o += fr.bleTrackers; o += ','; o += fr.bleKnown; o += ',';
      o += (int)fr.blePeakRssi; o += ','; o += fr.wifiNets; o += ','; o += fr.wifiPps; o += ',';
      o += fr.subBursts; o += ','; o += (int)fr.subFloor; o += ','; o += (int)fr.audioDb; o += ',';
      o += fr.batSoc;
      o += ']';
    }
  }
  o += "]}";
}

void bbEventsJson(String& o, uint32_t sinceTs, int limit) {
  if (limit <= 0 || limit > 200) limit = 100;
  o.reserve(limit * 64 + 32);
  o = "{\"e\":[";
  if (s_events && s_eCount > 0) {
    int outN = 0;
    for (uint32_t i = 0; i < s_eCount && outN < limit; i++) {
      const BBEvent& ev = s_events[(s_eHead - 1 - i) % BB_RAM_EVENTS];
      if (sinceTs && ev.ts < sinceTs) break;
      if (outN > 0) o += ',';
      outN++;
      o += "{\"t\":"; o += ev.ts;
      o += ",\"k\":"; o += ev.kind;
      o += ",\"f\":"; o += ev.flags;
      o += ",\"r\":"; o += (int)ev.rssi;
      o += ",\"s\":"; o += ev.sev;
      o += ",\"m\":"; o += ev.meta;
      o += ",\"l\":"; jsonStr(o, ev.label);
      o += '}';
    }
  }
  o += "]}";
}

// ============================================================
//  Watch ("Дозор") Section UI on T-Embed (320x170)
// ============================================================
static void iconWatch(int x, int y, uint16_t c, uint16_t bg) {
  // Tactical Black Box + Heavenly Eye reticle
  spr.drawRoundRect(x - 13, y - 9, 26, 18, 3, c);
  spr.drawCircle(x, y, 5, c);
  spr.fillCircle(x, y, 2, c);
  spr.drawFastHLine(x - 10, y, 4, c);
  spr.drawFastHLine(x + 7, y, 4, c);
  spr.drawPixel(x - 10, y - 6, c);
  (void)bg;
}

static void watchSubtitle(char* out, size_t n) {
  if (s_watchOn) snprintf(out, n, L("ARMED:%us", "ДОЗОР:%uс"), (unsigned)watchIntervalSec());
  else if (s_fCount) snprintf(out, n, L("%lu LOGS", "%lu ЗАП"), (unsigned long)s_fCount);
  else snprintf(out, n, L("STANDBY", "ОЖИДАНИЕ"));
}

static void watchEnter() {
  s_watchTouchMs = millis();
  s_clearConfirm = false;
}

static void watchLeave() {
  if (s_watchOn) watchSetArmed(false, millis());
  else bbFlush();
}

static void watchScreenInfo(int i, SubItem& it) {
  BBStats st; bbGetStats(st);
  if (i == 0) {
    it.name = L("Stealth Watch", "Тихий дозор");
    it.desc = L("Autonomous RF recorder", "автономная запись эфира");
    snprintf(it.value, sizeof it.value, "%s", st.watchOn ? L("ARMED", "АКТИВ") : L("IDLE", "ВЫКЛ"));
  } else if (i == 1) {
    it.name = L("Event Feed", "Журнал событий");
    it.desc = L("Trackers, bursts, IR/NFC", "трекеры, 433, ИК/NFC");
    snprintf(it.value, sizeof it.value, "%lu", (unsigned long)st.ramEvents);
  } else {
    it.name = L("Archive", "Память архива");
    it.desc = L("LittleFS ring buffer", "кольцо LittleFS (2 МБ)");
    snprintf(it.value, sizeof it.value, "%luK", (unsigned long)(st.fsUsedBytes / 1024));
  }
}

static int  watchScreenNow() { return s_wScr; }
static void watchOpen(int i) { s_wScr = constrain(i, 0, W_SCR_NUM - 1); s_watchTouchMs = millis(); s_clearConfirm = false; }
static void watchClose()     { if (s_watchOn) watchSetArmed(false, millis()); }

static void watchClick() {
  uint32_t now = millis();
  s_watchTouchMs = now;
  if (s_wScr == W_SCR_STATUS) {
    watchSetArmed(!s_watchOn, now);
  } else if (s_wScr == W_SCR_ARCHIVE) {
    if (!s_clearConfirm) {
      s_clearConfirm = true;
      s_clearConfMs  = now;
    } else {
      bbClear();
      s_clearConfirm = false;
    }
  } else if (s_wScr == W_SCR_EVENTS) {
    s_evScroll = 0;
  }
}

static void watchRotate(int dir) {
  s_watchTouchMs = millis();
  if (s_wScr == W_SCR_EVENTS) {
    int maxSc = max(0, (int)s_eCount - 5);
    s_evScroll = constrain(s_evScroll + dir, 0, maxSc);
  } else if (s_wScr == W_SCR_ARCHIVE) {
    s_clearConfirm = false;
  }
}

static void watchTick(uint32_t now) {
  if (s_clearConfirm && msSince(now, s_clearConfMs) > 4000UL) s_clearConfirm = false;
}

static const char* evKindTag(uint8_t k) {
  switch (k) {
    case BBE_TRACKER:      return "TRK";
    case BBE_KNOWN_IN:     return "IN ";
    case BBE_KNOWN_OUT:    return "OUT";
    case BBE_NEAR_CONTACT: return "PROX";
    case BBE_SUB_BURST:    return "433";
    case BBE_IR_CMD:       return "IR ";
    case BBE_NFC_TAG:      return "NFC";
    case BBE_THREAT_PEAK:  return "PEAK";
    case BBE_WATCH_START:  return "ARM";
    case BBE_WATCH_STOP:   return "END";
    default:               return "EVT";
  }
}

static void fmtEvTime(uint32_t ts, uint8_t flags, char* out, size_t n) {
  if (flags & BBF_TIME_OK) {
    uint32_t loc = (uint32_t)((int64_t)ts + astroTzOffset());
    snprintf(out, n, "%02lu:%02lu", (unsigned long)((loc / 3600) % 24), (unsigned long)((loc / 60) % 60));
  } else {
    snprintf(out, n, "+%02lu:%02lu", (unsigned long)((ts / 60) % 60), (unsigned long)(ts % 60));
  }
}

static void drawWatchStatus(uint32_t now) {
  BBStats st; bbGetStats(st);
  char right[24];
  snprintf(right, sizeof right, "%s %us", batUsb() ? "USB" : "BAT", (unsigned)st.intervalSec);
  uiHeader(L("BLACK BOX · WATCH", "ЧЁРНЫЙ ЯЩИК · ДОЗОР"), right, st.watchOn);

  uint16_t acc = C_ACC(), hot = C_HOT(), dim = UI_DIM(), line = UI_LINE();

  // Top status banner
  hudPanel(8, 26, 304, 34, 6, st.watchOn ? C_SELBG() : line, st.watchOn, C_BG());
  hudPanel(8, 26, 304, 34, 6, st.watchOn ? acc : line, false, C_BG());

  spr.setTextDatum(ML_DATUM);
  spr.setTextColor(st.watchOn ? C_SELFG() : UI_LABEL());
  txt(st.watchOn ? L("ARMED · STEALTH", "ДОЗОР · СТЕЛС") : L("STANDBY", "ОЖИДАНИЕ"), 18, 43, 2);

  char rstat[32];
  if (st.watchOn) {
    uint32_t el = (now - st.watchStartMs) / 1000UL;
    snprintf(rstat, sizeof rstat, "%02lu:%02lu:%02lu", (unsigned long)(el / 3600), (unsigned long)((el / 60) % 60), (unsigned long)(el % 60));
  } else {
    snprintf(rstat, sizeof rstat, "%luF / %luE", (unsigned long)st.ramFrames, (unsigned long)st.ramEvents);
  }
  spr.setTextDatum(MR_DATUM);
  spr.setTextColor(st.watchOn ? C_SELACC() : acc);
  txt(rstat, 302, 43, 2);

  // 2h Activity sparkline
  int gx = 8, gy = 66, gw = 304, gh = 62;
  uiFrame(gx, gy, gw, gh, line);
  spr.setTextDatum(TL_DATUM);
  spr.setTextColor(dim);
  txt(L("ACTIVITY TIMELINE", "АКТИВНОСТЬ ЭФИРА"), gx + 6, gy + 4, 1);

  BBFrame buf[64];
  int n = bbCopyRecentFrames(buf, 64);
  if (n > 1) {
    int bx0 = gx + 6, bw = gw - 12, by0 = gy + 16, bh = gh - 22;
    int px = -1, py = -1;
    for (int i = 0; i < n; i++) {
      int x = bx0 + i * bw / (n - 1);
      int y = by0 + bh - (int)buf[i].threat * bh / 100;
      uint16_t col = buf[i].threat >= 70 ? C_ALERT() : (buf[i].threat >= 40 ? hot : acc);
      if (px >= 0) spr.drawLine(px, py, x, y, col);
      spr.drawFastVLine(x, y, by0 + bh - y, scale565(col, 25));
      px = x; py = y;
    }
    char lastInfo[28];
    snprintf(lastInfo, sizeof lastInfo, "BLE:%u  TH:%u%%", (unsigned)buf[n - 1].bleTotal, (unsigned)buf[n - 1].threat);
    spr.setTextDatum(TR_DATUM);
    spr.setTextColor(acc);
    txt(lastInfo, gx + gw - 6, gy + 4, 1);
  } else {
    spr.setTextDatum(MC_DATUM);
    spr.setTextColor(dim);
    txt(L("WAITING FOR FIRST SNAPSHOT...", "ОЖИДАНИЕ ПЕРВОГО СРЕЗА..."), gx + gw / 2, gy + gh / 2 + 4, 1);
  }

  // LittleFS usage bar
  int pct = st.fsCapBytes ? (int)min(100UL, st.fsUsedBytes * 100UL / st.fsCapBytes) : 0;
  spr.drawRect(8, 134, 210, 8, line);
  if (pct > 0) spr.fillRect(10, 136, max(2, 206 * pct / 100), 4, acc);
  char fbuf[32];
  snprintf(fbuf, sizeof fbuf, "%luK/%luK", (unsigned long)(st.fsUsedBytes / 1024), (unsigned long)(st.fsCapBytes / 1024));
  spr.setTextDatum(MR_DATUM);
  spr.setTextColor(dim);
  txt(fbuf, 312, 138, 1);

  uiFooter(st.watchOn ? L("CLICK: STOP WATCH", "НАЖАТЬ: СТОП") : L("CLICK: ARM WATCH", "НАЖАТЬ: СТАРТ ДОЗОРА"),
           L("BACK: MENU", "НАЗАД: МЕНЮ"));
}

static void drawWatchEvents() {
  char r[20];
  snprintf(r, sizeof r, "%lu", (unsigned long)s_eCount);
  uiHeader(L("BLACK BOX · EVENTS", "ЧЁРНЫЙ ЯЩИК · СОБЫТИЯ"), r, false);

  if (s_eCount == 0) {
    uiEmpty(L("NO EVENTS YET", "СОБЫТИЙ ПОКА НЕТ"), L("Arm Watch or browse sections", "Включи Дозор или разделы"));
    uiFooter(L("BACK: MENU", "НАЗАД: МЕНЮ"));
    return;
  }

  BBEvent evs[32];
  int total = bbCopyRecentEvents(evs, 32);
  int start = constrain(s_evScroll, 0, max(0, total - 1));
  int y = 26;
  for (int i = start; i < total && y < 146; i++) {
    const BBEvent& e = evs[i];
    uint16_t col = e.sev >= 2 ? C_ALERT() : (e.sev == 1 ? C_HOT() : C_ACC());
    char tb[10], fit[32];
    fmtEvTime(e.ts, e.flags, tb, sizeof tb);

    spr.setTextDatum(TL_DATUM);
    spr.setTextColor(UI_DIM());
    txt(tb, 8, y + 3, 1);

    spr.fillRect(46, y + 2, 30, 13, scale565(col, 25));
    spr.setTextDatum(MC_DATUM);
    spr.setTextColor(col);
    txt(evKindTag(e.kind), 61, y + 8, 1);

    fitText(e.label[0] ? e.label : "-", fit, sizeof fit, 195, 1);
    spr.setTextDatum(TL_DATUM);
    spr.setTextColor(UI_LABEL());
    txt(fit, 82, y + 3, 1);

    if (e.rssi > -127) {
      char rb[12];
      snprintf(rb, sizeof rb, "%d", (int)e.rssi);
      spr.setTextDatum(TR_DATUM);
      spr.setTextColor(col);
      txt(rb, 312, y + 3, 1);
    }
    spr.drawFastHLine(8, y + 20, 304, UI_LINE());
    y += 23;
  }

  uiFooter(L("WHEEL: SCROLL", "КОЛЕСО: ЛИСТАТЬ"), L("CLICK: TOP", "НАЖАТЬ: ВВЕРХ"));
}

static void drawWatchArchive() {
  BBStats st; bbGetStats(st);
  uiHeader(L("BLACK BOX · ARCHIVE", "ЧЁРНЫЙ ЯЩИК · АРХИВ"), st.fsOk ? "LittleFS" : "NO FS", !st.fsOk);

  char v1[24], v2[24], v3[24], v4[24];
  snprintf(v1, sizeof v1, "%lu", (unsigned long)st.ramFrames);
  snprintf(v2, sizeof v2, "%lu", (unsigned long)st.ramEvents);
  snprintf(v3, sizeof v3, "%lu KB", (unsigned long)(st.fsUsedBytes / 1024));
  snprintf(v4, sizeof v4, "%lu", (unsigned long)(st.dirtyFrames + st.dirtyEvents));

  uiReadout(12,  28, L("FRAMES", "СРЕЗЫ"),     v1, C_ACC(), 3);
  uiReadout(166, 28, L("EVENTS", "СОБЫТИЯ"),   v2, C_HOT(), 3);
  uiReadout(12,  82, L("FLASH USED", "ФЛЕШ"),  v3, UI_LABEL(), 2);
  uiReadout(166, 82, L("PENDING", "В БУФЕРЕ"), v4, UI_DIM(), 2);

  if (s_clearConfirm) {
    hudPanel(8, 122, 304, 24, 5, C_ALERT(), true, C_BG());
    spr.setTextDatum(MC_DATUM);
    spr.setTextColor(TFT_WHITE);
    txt(L("CLICK AGAIN TO WIPE ARCHIVE", "НАЖМИ ЕЩЁ РАЗ ДЛЯ ОЧИСТКИ"), 160, 134, 1);
  }

  uiFooter(s_clearConfirm ? L("CLICK: CONFIRM WIPE", "НАЖАТЬ: СТЕРЕТЬ") : L("CLICK: CLEAR ARCHIVE", "НАЖАТЬ: ОЧИСТИТЬ"),
           L("BACK: MENU", "НАЗАД: МЕНЮ"));
}

static void watchDraw(uint32_t now) {
  spr.fillSprite(C_BG());
  if (s_wScr == W_SCR_STATUS)       drawWatchStatus(now);
  else if (s_wScr == W_SCR_EVENTS)  drawWatchEvents();
  else                              drawWatchArchive();
  present();
}

const Section watchSection = {
  LP("WATCH", "ДОЗОР"), 255, 165, 50, iconWatch, watchSubtitle,
  watchEnter, watchLeave,
  W_SCR_NUM, watchScreenInfo, watchScreenNow, watchOpen, watchClose,
  watchClick, watchRotate, nullptr, watchTick, watchDraw,
};
