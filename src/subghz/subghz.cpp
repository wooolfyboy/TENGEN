// ============================================================
//  subghz.cpp — Sub-GHz section on the CC1101
//
//  RECEIVE ONLY: the module is never put into transmit (STX is not used).
//  We measure signal strength (RSSI) at 315 / 433 / 868 / 915 MHz.
//
//  Screens:
//    SPECTRUM — sweep over a ±2 MHz band + waterfall
//    MONITOR  — listen on one frequency and catch bursts (key fobs, bells, sensors)
//    SENSORS  — same + packet parsing: outdoor thermometers, bells (sensors.h)
//  In MONITOR and SENSORS the CC1101 outputs demodulated OOK on GDO0, so sensors
//  are parsed in both (Radio Weather takes the outdoor temperature from here).
// ============================================================
#include "core/settings.h"
#include "core/lang.h"
#include "subghz/subghz.h"
#include "subghz/cc1101.h"
#include "subghz/nrf24_scan.h"
#include "subghz/subghz_model.h"
#include "subghz/sensors.h"
#include "link/frame.h"
#include "core/timeutil.h"
#include "core/board.h"
#include "core/display.h"
#include "core/theme.h"
#include "core/leds.h"
#include "core/menu.h"
#include "core/psram.h"
#include "core/radio_sched.h"


int  g_gMode = 0;
bool g_ccOk = false, g_ccTried = false, g_ccOn = false;

int g_band = 1;


// ---------- SPECTRUM ----------
int8_t  g_spCur[SP_N], g_spPeak[SP_N];
uint8_t (*g_wf)[SP_N] = nullptr;
int     g_wfHead = 0, g_wfCount = 0;
int     g_spIdx = 0;
int8_t  g_spRow[SP_N];

static inline int ccBandIdx() { return subBandIs24G(g_band) ? BAND_433 : g_band; }
static inline bool isNrfActive() { return g_gMode == G_SPECTRUM && subBandIs24G(g_band); }

float spFreq(int i) { const Band& b = BANDS[ccBandIdx()]; return b.lo + (b.hi - b.lo) * i / (SP_N - 1); }

static void spReset() {
  if (!g_wf) g_wf = (uint8_t(*)[SP_N])psAlloc<uint8_t>(WF_ROWS * SP_N);
  for (int i = 0; i < SP_N; i++) { g_spCur[i] = -110; g_spPeak[i] = -110; g_spRow[i] = -110; }
  g_wfHead = 0; g_wfCount = 0; g_spIdx = 0;
}

static void spTick() {
  for (int k = 0; k < 6; k++) {                // 6 points per loop pass (~8 ms max stall)
    int r = ccMeasure(spFreq(g_spIdx));
    r = constrain(r, -120, -10);
    g_spRow[g_spIdx] = r;
    g_spCur[g_spIdx] = r;
    if (r > g_spPeak[g_spIdx]) g_spPeak[g_spIdx] = r;
    if (++g_spIdx >= SP_N) {
      g_spIdx = 0;
      for (int i = 0; i < SP_N; i++) {         // waterfall row + peak decay
        if (g_wf) g_wf[g_wfHead][i] = (uint8_t)constrain(g_spRow[i] + 120, 0, 110);
        if (g_spPeak[i] > -110) g_spPeak[i]--; // peaks decay slowly
      }
      g_wfHead = (g_wfHead + 1) % WF_ROWS;
      if (g_wfCount < WF_ROWS) g_wfCount++;
    }
  }
}




// ---------- MONITOR ----------
int8_t   g_mon[MON_N];
int      g_monN = 0;
float    g_floor = -100;          // noise level (slow average)
bool     g_burst = false;
uint32_t g_burstStart = 0, g_burstLastHi = 0;
int      g_burstPeak = -120;
uint32_t g_events = 0;
Burst    g_ev[EV_N];
int      g_evN = 0;

static void monStart() {
  ccStrobe(0x36);
  ccSetBw(0x65);                               // wider (~270 kHz): key fobs and sensors drift in frequency
  ccSetFreq(BANDS[ccBandIdx()].mon);
  ccStrobe(0x34);                              // SRX
  g_monN = 0; g_burst = false;
}

static void monTick(uint32_t now) {
  int mx = -127;
  for (int k = 0; k < 8; k++) {                // several readings in a row, take the max
    int r = ccRssi();
    if (r > mx) mx = r;
    delayMicroseconds(300);
  }
  if (g_monN < MON_N) g_mon[g_monN++] = mx;
  else { memmove(g_mon, g_mon + 1, MON_N - 1); g_mon[MON_N - 1] = mx; }

  if (!g_burst) {
    g_floor = g_floor * 0.98f + mx * 0.02f;    // noise is averaged outside bursts only
    if (mx > g_floor + BURST_ON_DB) {
      g_burst = true; g_burstStart = now; g_burstLastHi = now; g_burstPeak = mx;
      strip.clear();                            // LED strip flash
      for (int i = 0; i < WS2812_N; i++) strip.setPixelColor(i, strip.Color(40, 30, 0));
      strip.show();
    }
  } else {
    if (mx > g_floor + BURST_OFF_DB) { g_burstLastHi = now; if (mx > g_burstPeak) g_burstPeak = mx; }
    if (now - g_burstLastHi > 150) {           // 150 ms of silence: the burst is over
      g_burst = false;
      g_events++;
      Burst b = { g_burstStart, (uint16_t)min<uint32_t>(g_burstLastHi - g_burstStart, 65000), (int8_t)g_burstPeak };
      if (g_evN < EV_N) g_ev[g_evN++] = b;
      else { memmove(g_ev, g_ev + 1, sizeof(Burst) * (EV_N - 1)); g_ev[EV_N - 1] = b; }
      strip.clear(); strip.show();
    }
  }
}


// ---------- whole section ----------
static void subEnter() {
  if (isNrfActive()) {
    radioLease(RC_UI, R_NRF24, RP_NORMAL);
    radioSchedTick(millis());
    nrf24Start();
    return;
  }
  radioLease(RC_UI, R_SUBGHZ, RP_NORMAL);
  radioSchedTick(millis());
  if (!g_ccTried) { g_ccTried = true; g_ccOk = ccInit(); spReset(); }
  if (!g_ccOk) return;
  ccAntenna(BANDS[ccBandIdx()].mon);
  ccStrobe(0x36);
  g_ccOn = true;
}
static void subLeave() {
  radioRelease(RC_UI);
  radioSchedTick(millis());
  subSleepIfUnleased();
  nrf24SleepIfUnleased();
  ledsOff();
}

// peak level over the last ~10 monitor readings: "strength" of the packet that just ended
static int monRecentPeak() {
  int mx = -120;
  for (int i = max(0, g_monN - 10); i < g_monN; i++) if (g_mon[i] > mx) mx = g_mon[i];
  return mx;
}

static void subStartMode() {
  if (isNrfActive()) {
    if (g_ccOk && g_ccOn) { sensRxStop(); ccSleep(); g_ccOn = false; }
    if (radioSched().hasLease(RC_UI)) {
      radioLease(RC_UI, R_NRF24, RP_NORMAL);
      radioSchedTick(millis());
    }
    nrf24Start();
    strip.clear(); strip.show();
    return;
  }
  nrf24Sleep();
  if (radioSched().hasLease(RC_UI)) {
    radioLease(RC_UI, R_SUBGHZ, RP_NORMAL);
    radioSchedTick(millis());
  }
  if (!g_ccTried) { g_ccTried = true; g_ccOk = ccInit(); spReset(); }
  if (!g_ccOk) return;
  g_ccOn = true;
  ccAntenna(BANDS[ccBandIdx()].mon);
  if (g_gMode == G_SPECTRUM) { sensRxStop(); ccSetBw(0xF5); spReset(); }
  else { sensRxStop(); monStart(); sensRxStart(); }
  strip.clear(); strip.show();
}
static void subOpenScreen(int m) { g_gMode = m; subStartMode(); }
static void subCloseScreen() { if (g_ccOk) { sensRxStop(); ccStrobe(0x36); } nrf24Sleep(); strip.clear(); strip.show(); }
static int  subScreenNow() { return g_gMode; }
static void subRotate(int dir) {
  static uint32_t last = 0;
  if (millis() - last < 120) return;          // don't skip screens on fast wheel turns
  last = millis();
  g_gMode = (g_gMode + dir + G_NUM) % G_NUM;
  subStartMode();
}
static void subClick() {
  if (g_gMode == G_SPECTRUM) g_band = (g_band + 1) % N_BANDS;
  else                       g_band = (ccBandIdx() + 1) % N_CC_BANDS;
  settingsTouch();
  subStartMode();
}

// called on every loop() pass while the section screen is open
static void subTick(uint32_t now) {
  if (isNrfActive()) { nrf24Tick(); return; }
  if (!g_ccOk || !g_ccOn) return;
  if (g_gMode == G_SPECTRUM) spTick();
  else { monTick(now); sensRxTick(now, monRecentPeak()); }
}


static void subFrame(uint32_t now) {
  if (isNrfActive()) {
    if (!g_nrfOk) drawNrf24Missing();
    else          drawNrf24Spectrum();
    return;
  }
  if (!g_ccOk) { drawCcMissing(); return; }
  if (g_gMode == G_SPECTRUM) drawSpectrum();
  else if (g_gMode == G_SENSORS) drawSensors(now);
  else drawMonitor(now);
}

static void subScreenInfo(int i, SubItem& it) {
  const char* const names[G_NUM] = { L("Spectrum", "Спектр"), L("Monitor", "Монитор"), L("Sensors", "Датчики") };
  const char* const descs[G_NUM] = { L("band + waterfall", "диапазон и водопад"), L("catch remotes", "ловить пульты"), L("thermometers, bells", "термометры, звонки") };
  it.name = names[i]; it.desc = descs[i];
  if (i == G_SPECTRUM && subBandIs24G(g_band)) {
    if (g_nrfTried && !g_nrfOk) strlcpy(it.value, L("no nRF24", "нет nRF24"), sizeof(it.value));
    else                        strlcpy(it.value, BANDS[BAND_24G].name, sizeof(it.value));
    return;
  }
  if (!g_ccOk && g_ccTried) { strlcpy(it.value, L("no chip", "нет чипа"), sizeof(it.value)); return; }
  if (i == G_SPECTRUM) strlcpy(it.value, BANDS[ccBandIdx()].name, sizeof(it.value));
  else if (i == G_SENSORS) { if (g_sensN) snprintf(it.value, sizeof(it.value), "%d", g_sensN); else strlcpy(it.value, "-", sizeof(it.value)); }
  else if (g_events)   snprintf(it.value, sizeof(it.value), "%lu", (unsigned long)g_events);
  else                 strlcpy(it.value, "-", sizeof(it.value));
}

static void subSubtitle(char* out, size_t n) {
  if (subBandIs24G(g_band)) {
    snprintf(out, n, "%s", (g_nrfTried && !g_nrfOk) ? L("no nRF24", "нет nRF24") : BANDS[BAND_24G].name);
    return;
  }
  snprintf(out, n, "%s", (g_ccTried && !g_ccOk) ? L("no chip", "нет чипа") : BANDS[g_band].name);
}

static void subTickFn(uint32_t now) { if (!navInSub()) subTick(now); }
static bool subBackFn() { return false; }

const Section subghzSection = {
  "Sub-GHz", 240, 120, 90, iconAntenna, subSubtitle,
  subEnter, subLeave,
  G_NUM, subScreenInfo, subScreenNow, subOpenScreen, subCloseScreen,
  subClick, subRotate, subBackFn, subTickFn, subFrame,
};

// ============================================================
//  for the web page: the stick enables the CC1101 while the Sub-GHz tab
//  on the phone requests data (web.cpp turns it off after a couple of seconds of silence)
// ============================================================
bool subWebUse(int mode, int band) {
  mode = constrain(mode, 0, G_NUM - 1); band = constrain(band, 0, N_BANDS - 1);
  if (mode != G_SPECTRUM && subBandIs24G(band)) band = BAND_433;
  if (mode == G_SPECTRUM && subBandIs24G(band)) {
    bool changed = !g_nrfOn || mode != g_gMode || band != g_band;
    if (g_ccOk && g_ccOn) { sensRxStop(); ccSleep(); g_ccOn = false; }
    g_gMode = G_SPECTRUM;
    g_band = BAND_24G;
    if (changed || !g_nrfTried) nrf24Start();
    return true;
  }
  nrf24Sleep();
  if (!g_ccTried) { g_ccTried = true; g_ccOk = ccInit(); spReset(); }
  if (!g_ccOk) return false;
  bool changed = !g_ccOn || mode != g_gMode || band != g_band;
  g_ccOn = true;
  if (changed) { g_gMode = mode; g_band = band; subStartMode(); }
  return true;
}
bool subWebIs24G() { return isNrfActive(); }
void subWebTick(uint32_t now) { subTick(now); }
void subSleepIfUnleased() {
  if (g_ccOn && !radioHasGrant(R_SUBGHZ)) {
    if (g_ccOk) { sensRxStop(); ccSleep(); }
    g_ccOn = false;
  }
}
void subWebStop() { subSleepIfUnleased(); nrf24SleepIfUnleased(); }

void subJson(String& o) {
  if (isNrfActive()) {
    const Nrf24Spectrum& sp = nrf24Spec();
    o.reserve(1800);
    o = "{\"ok\":"; o += g_nrfOk ? "true" : "false";
    o += ",\"mode\":0,\"band\":"; o += BAND_24G;
    o += ",\"chip\":\"nrf24\",\"lo\":2400.00,\"hi\":2525.00,\"mon\":2440.00";
    o += ",\"busy\":"; o += sp.busyChannels;
    o += ",\"avg\":";  o += sp.bandAvgPct;
    o += ",\"wb\":";   o += sp.widebandAlert ? "true" : "false";
    o += ",\"cur\":[";
    if (g_nrfOk) { for (int i = 0; i < NRF_CH_COUNT; i++) { if (i) o += ','; o += sp.curDbm[i]; } }
    o += "],\"peak\":[";
    if (g_nrfOk) { for (int i = 0; i < NRF_CH_COUNT; i++) { if (i) o += ','; o += sp.peakDbm[i]; } }
    o += "]}";
    return;
  }
  uint32_t now = millis();
  int bIdx = ccBandIdx();
  const Band& b = BANDS[bIdx];
  o.reserve(1200);
  o = "{\"ok\":"; o += g_ccOk ? "true" : "false";
  o += ",\"mode\":"; o += g_gMode;
  o += ",\"band\":"; o += bIdx;
  o += ",\"lo\":"; o += String(b.lo, 2); o += ",\"hi\":"; o += String(b.hi, 2); o += ",\"mon\":"; o += String(b.mon, 2);
  if (g_gMode == G_SPECTRUM) {
    o += ",\"cur\":[";
    for (int i = 0; i < SP_N; i++) { if (i) o += ','; o += g_spCur[i]; }
    o += "],\"peak\":[";
    for (int i = 0; i < SP_N; i++) { if (i) o += ','; o += g_spPeak[i]; }
    o += ']';
  } else {
    o += ",\"floor\":"; o += (int)g_floor;
    o += ",\"burst\":"; o += g_burst ? "true" : "false";
    o += ",\"events\":"; o += g_events;
    o += ",\"rssi\":[";
    int from = max(0, g_monN - 120);
    for (int i = from; i < g_monN; i++) { if (i > from) o += ','; o += g_mon[i]; }
    o += "],\"ev\":[";
    for (int i = g_evN - 1; i >= 0; i--) {
      if (i < g_evN - 1) o += ',';
      o += "{\"ago\":"; o += msSince(now, g_ev[i].t) / 1000; o += ",\"ms\":"; o += g_ev[i].durMs; o += ",\"pk\":"; o += g_ev[i].peak; o += '}';
    }
    o += ']';
  }
  o += '}';
}

bool subSpecCbor(uint8_t* out, size_t cap, size_t& lenOut) {
  if (g_gMode != G_SPECTRUM) return false;
  if (isNrfActive()) {
    const Nrf24Spectrum& sp = nrf24Spec();
    CborWriter w(out, cap);
    w.writeArray(11);
    w.writeUint(TEL_SUB_SPEC);
    w.writeBool(g_nrfOk);
    w.writeUint(0);
    w.writeUint((uint64_t)BAND_24G);
    w.writeUint(240000);
    w.writeUint(252500);
    w.writeUint(244000);
    w.writeBytes((const uint8_t*)sp.curDbm,  g_nrfOk ? (size_t)NRF_CH_COUNT : 0);
    w.writeBytes((const uint8_t*)sp.peakDbm, g_nrfOk ? (size_t)NRF_CH_COUNT : 0);
    w.writeUint((uint64_t)sp.busyChannels);
    w.writeUint(sp.widebandAlert ? 1u : 0u);
    if (!w.ok()) return false;
    lenOut = w.size();
    return true;
  }
  int bIdx = ccBandIdx();
  const Band& b = BANDS[bIdx];
  CborWriter w(out, cap);
  w.writeArray(9);
  w.writeUint(TEL_SUB_SPEC);
  w.writeBool(g_ccOk);
  w.writeUint((uint64_t)g_gMode);
  w.writeUint((uint64_t)bIdx);
  w.writeUint((uint64_t)lroundf(b.lo * 100.0f));
  w.writeUint((uint64_t)lroundf(b.hi * 100.0f));
  w.writeUint((uint64_t)lroundf(b.mon * 100.0f));
  w.writeBytes((const uint8_t*)g_spCur, SP_N);
  w.writeBytes((const uint8_t*)g_spPeak, SP_N);
  if (!w.ok()) return false;
  lenOut = w.size();
  return true;
}
