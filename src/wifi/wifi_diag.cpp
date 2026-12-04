// ============================================================
//  wifi_diag.cpp — Fixed-channel 60s passive network diagnostics.
//  Receives 802.11 MGMT+DATA frames via wifi.cpp's shared promCb.
// ============================================================
#include <atomic>
#include <math.h>
#include <string.h>
#include "core/jsonutil.h"
#include "core/timeutil.h"
#include "wifi/wifi_diag.h"
#include "wifi/wifi_model.h"

static const int DIAG_SEC = 60;
static const int DIAG_OTHER_MAX = 16;
enum DiagState : uint8_t { DIAG_IDLE = 0, DIAG_RUN = 1, DIAG_DONE = 2, DIAG_STOP = 3 };

struct DiagOther {
  uint8_t  bssid[6];
  char     ssid[33];
  uint8_t  ch;
  uint32_t mgmt, data, beacons, retry;
  int32_t  rssiSum;
  uint32_t rssiCnt;
};

struct DiagData {
  DiagState state;
  uint8_t   bssid[6];
  char      ssid[33];
  uint8_t   ch, bw;
  bool      softApActive, hasExclude;
  uint8_t   excludeMac[6];
  uint32_t  startMs, lastSecMs;
  uint8_t   elapsed;
  // target AP aggregates
  int64_t   tRssiSum;
  uint32_t  tRssiCnt;
  int8_t    tRssiMin, tRssiMax;
  uint32_t  tMgmt, tData, tBeacons, tMgmtRetry, tDataRetry;
  // channel aggregates (excluding own SoftAP MAC)
  uint32_t  chMgmt, chData, chMgmtRetry, chDataRetry;
  int64_t   nfSum;
  uint32_t  nfCnt;
  int8_t    nfMin, nfMax;
  uint16_t  mgmtPeak, dataPeak;
  // current 1-second accumulators
  int32_t   curRssiSum, curNfSum;
  uint16_t  curRssiCnt, curNfCnt;
  uint16_t  curMgmt, curData, curRetry, curOther;
  // 60-second time series
  int8_t    secRssi[DIAG_SEC];
  int8_t    secNoise[DIAG_SEC];
  uint16_t  secMgmt[DIAG_SEC];
  uint16_t  secData[DIAG_SEC];
  uint16_t  secRetry[DIAG_SEC];
  uint16_t  secOther[DIAG_SEC];
  // other APs on this channel
  DiagOther other[DIAG_OTHER_MAX];
  uint8_t   nOther;
  uint16_t  otherOverflow;
};

static DiagData              s_diag = {};
static portMUX_TYPE          s_diagMux = portMUX_INITIALIZER_UNLOCKED;
static std::atomic<bool>     s_diagRun{false};
static std::atomic<uint32_t> s_diagGen{0};

static inline bool macEq(const uint8_t* a, const uint8_t* b) { return memcmp(a, b, 6) == 0; }

static DiagOther* findOrAddOther(const uint8_t* bssid) {
  for (int i = 0; i < s_diag.nOther; i++) {
    if (macEq(s_diag.other[i].bssid, bssid)) return &s_diag.other[i];
  }
  if (s_diag.nOther < DIAG_OTHER_MAX) {
    DiagOther& o = s_diag.other[s_diag.nOther++];
    memset(&o, 0, sizeof(o));
    memcpy(o.bssid, bssid, 6);
    return &o;
  }
  s_diag.otherOverflow++;
  return nullptr;
}

static void parseBeaconIes(const uint8_t* f, int len, DiagOther* o) {
  int end = len - 4;
  if (end > 256) end = 256;
  int pos = 36;
  while (pos + 2 <= end) {
    uint8_t id = f[pos], elen = f[pos + 1];
    pos += 2;
    if (pos + elen > end) break;
    if (id == 0 && elen > 0 && elen <= 32 && o->ssid[0] == 0) {
      int k = 0;
      for (int i = 0; i < elen; i++) {
        uint8_t c = f[pos + i];
        if (c == 0) break;
        if (c >= 0x20) o->ssid[k++] = (char)c;
      }
      o->ssid[k] = 0;
    } else if (id == 3 && elen == 1 && f[pos] >= 1 && f[pos] <= 14) {
      o->ch = f[pos];
    }
    pos += elen;
  }
}

static inline void recordTargetRssi(int rssi) {
  if (rssi >= 0 || rssi <= -127) return;
  s_diag.tRssiSum += rssi;
  s_diag.tRssiCnt++;
  if (s_diag.tRssiCnt == 1 || rssi < s_diag.tRssiMin) s_diag.tRssiMin = (int8_t)rssi;
  if (s_diag.tRssiCnt == 1 || rssi > s_diag.tRssiMax) s_diag.tRssiMax = (int8_t)rssi;
  s_diag.curRssiSum += rssi;
  s_diag.curRssiCnt++;
}

bool wifiDiagRx(const wifi_promiscuous_pkt_t* p, wifi_promiscuous_pkt_type_t type) {
  if (!s_diagRun.load(std::memory_order_relaxed)) return false;
  const uint8_t* f = p->payload;
  int len = p->rx_ctrl.sig_len;
  if (len < 24) return true;
  const uint8_t *a1 = f + 4, *a2 = f + 10, *a3 = f + 16;

  portENTER_CRITICAL(&s_diagMux);
  if (!s_diagRun.load(std::memory_order_relaxed)) { portEXIT_CRITICAL(&s_diagMux); return false; }
  if (s_diag.hasExclude && (macEq(a1, s_diag.excludeMac) || macEq(a2, s_diag.excludeMac) || macEq(a3, s_diag.excludeMac))) {
    portEXIT_CRITICAL(&s_diagMux);
    return true;
  }

  int nf = p->rx_ctrl.noise_floor;
  if (nf < -20 && nf > -120) {
    s_diag.nfSum += nf; s_diag.nfCnt++;
    if (s_diag.nfCnt == 1 || nf < s_diag.nfMin) s_diag.nfMin = (int8_t)nf;
    if (s_diag.nfCnt == 1 || nf > s_diag.nfMax) s_diag.nfMax = (int8_t)nf;
    s_diag.curNfSum += nf; s_diag.curNfCnt++;
  }

  uint8_t fc0 = f[0], fc1 = f[1];
  bool retry = (fc1 & 0x08) != 0;
  int rssi = p->rx_ctrl.rssi;
  bool rssiOk = (rssi < 0 && rssi > -127);

  if (type == WIFI_PKT_MGMT) {
    uint8_t sub = (fc0 >> 4) & 0x0F;
    s_diag.chMgmt++;
    if (s_diag.curMgmt < 65000) s_diag.curMgmt++;
    if (retry) { s_diag.chMgmtRetry++; if (s_diag.curRetry < 65000) s_diag.curRetry++; }
    if (macEq(a2, s_diag.bssid)) {
      s_diag.tMgmt++;
      if (sub == 8) s_diag.tBeacons++;
      if (retry) s_diag.tMgmtRetry++;
      recordTargetRssi(rssi);
    } else if (macEq(a1, s_diag.bssid) || macEq(a3, s_diag.bssid)) {
      s_diag.tMgmt++;
      if (retry) s_diag.tMgmtRetry++;
    } else if (sub == 8 || sub == 5) {
      if (s_diag.curOther < 65000) s_diag.curOther++;
      DiagOther* o = findOrAddOther(a2);
      if (o) {
        o->mgmt++; if (sub == 8) o->beacons++; if (retry) o->retry++;
        if (rssiOk) { o->rssiSum += rssi; o->rssiCnt++; }
        if (len >= 38) parseBeaconIes(f, len, o);
      }
    } else if (!(a3[0] & 0x01)) {
      for (int i = 0; i < s_diag.nOther; i++) {
        if (macEq(s_diag.other[i].bssid, a3)) {
          s_diag.other[i].mgmt++; if (retry) s_diag.other[i].retry++;
          if (s_diag.curOther < 65000) s_diag.curOther++;
          break;
        }
      }
    }
  } else if (type == WIFI_PKT_DATA) {
    uint8_t ds = fc1 & 0x03;
    const uint8_t* bssid = (ds == 1) ? a1 : (ds == 2) ? a2 : (ds == 0) ? a3 : a2;
    s_diag.chData++;
    if (s_diag.curData < 65000) s_diag.curData++;
    if (retry) { s_diag.chDataRetry++; if (s_diag.curRetry < 65000) s_diag.curRetry++; }
    if (macEq(bssid, s_diag.bssid)) {
      s_diag.tData++;
      if (retry) s_diag.tDataRetry++;
      if (ds == 2) recordTargetRssi(rssi);
    } else if (!(bssid[0] & 0x01)) {
      if (s_diag.curOther < 65000) s_diag.curOther++;
      DiagOther* o = findOrAddOther(bssid);
      if (o) {
        o->data++; if (retry) o->retry++;
        if (ds == 2 && rssiOk) { o->rssiSum += rssi; o->rssiCnt++; }
      }
    }
  }
  portEXIT_CRITICAL(&s_diagMux);
  return true;
}

bool wifiDiagBegin(const uint8_t bssid[6], const char* ssid, uint8_t ch, uint8_t bw,
                   const uint8_t* excludeMac, bool softApActive, wifi_promiscuous_cb_t rxCb) {
  if (!bssid || ch < 1 || ch > CH_MAX || !rxCb) return false;
  esp_wifi_set_promiscuous(false);
  portENTER_CRITICAL(&s_diagMux);
  memset(&s_diag, 0, sizeof(s_diag));
  s_diag.state = DIAG_RUN;
  memcpy(s_diag.bssid, bssid, 6);
  if (ssid) strlcpy(s_diag.ssid, ssid, sizeof(s_diag.ssid));
  s_diag.ch = ch;
  s_diag.bw = (bw == 40) ? 40 : 20;
  s_diag.softApActive = softApActive;
  if (excludeMac) { s_diag.hasExclude = true; memcpy(s_diag.excludeMac, excludeMac, 6); }
  uint32_t now = millis();
  s_diag.startMs = now;
  s_diag.lastSecMs = now;
  for (int i = 0; i < DIAG_SEC; i++) { s_diag.secRssi[i] = -127; s_diag.secNoise[i] = 0; }
  s_diagRun.store(true, std::memory_order_release);
  portEXIT_CRITICAL(&s_diagMux);

  wifi_promiscuous_filter_t flt = { WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA };
  esp_wifi_set_promiscuous_filter(&flt);
  esp_wifi_set_promiscuous_rx_cb(rxCb);
  esp_wifi_set_promiscuous(true);
  if (!softApActive) esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
  g_hopCh = ch;
  s_diagGen.fetch_add(1, std::memory_order_relaxed);
  return true;
}

void wifiDiagStop() {
  if (s_diagRun.exchange(false, std::memory_order_acq_rel)) {
    esp_wifi_set_promiscuous(false);
    portENTER_CRITICAL(&s_diagMux);
    if (s_diag.state == DIAG_RUN) s_diag.state = DIAG_STOP;
    portEXIT_CRITICAL(&s_diagMux);
    s_diagGen.fetch_add(1, std::memory_order_relaxed);
  }
}

bool     wifiDiagActive() { return s_diagRun.load(std::memory_order_acquire); }
uint32_t wifiDiagGen()    { return s_diagGen.load(std::memory_order_relaxed); }

void wifiDiagTick(uint32_t now) {
  if (!s_diagRun.load(std::memory_order_acquire)) return;
  if (msSince(now, s_diag.lastSecMs) < 1000) return;

  bool finished = false;
  uint8_t ch = 1;
  uint16_t sm = 0, sd = 0;
  int8_t snf = 0;

  portENTER_CRITICAL(&s_diagMux);
  if (s_diagRun.load(std::memory_order_relaxed) && s_diag.elapsed < DIAG_SEC) {
    int idx = s_diag.elapsed;
    s_diag.secRssi[idx]  = s_diag.curRssiCnt ? (int8_t)lroundf((float)s_diag.curRssiSum / s_diag.curRssiCnt) : -127;
    s_diag.secNoise[idx] = s_diag.curNfCnt   ? (int8_t)lroundf((float)s_diag.curNfSum / s_diag.curNfCnt)     : 0;
    s_diag.secMgmt[idx]  = s_diag.curMgmt;
    s_diag.secData[idx]  = s_diag.curData;
    s_diag.secRetry[idx] = s_diag.curRetry;
    s_diag.secOther[idx] = s_diag.curOther;
    if (s_diag.curMgmt > s_diag.mgmtPeak) s_diag.mgmtPeak = s_diag.curMgmt;
    if (s_diag.curData > s_diag.dataPeak) s_diag.dataPeak = s_diag.curData;
    sm = s_diag.curMgmt; sd = s_diag.curData; snf = s_diag.secNoise[idx]; ch = s_diag.ch;
    s_diag.curRssiSum = 0; s_diag.curRssiCnt = 0; s_diag.curNfSum = 0; s_diag.curNfCnt = 0;
    s_diag.curMgmt = 0; s_diag.curData = 0; s_diag.curRetry = 0; s_diag.curOther = 0;
    s_diag.elapsed++;
    s_diag.lastSecMs += 1000;
    if (msSince(now, s_diag.lastSecMs) >= 1000) s_diag.lastSecMs = now;
    if (s_diag.elapsed >= DIAG_SEC) {
      s_diag.state = DIAG_DONE;
      s_diagRun.store(false, std::memory_order_release);
      finished = true;
    }
  }
  portEXIT_CRITICAL(&s_diagMux);

  if (ch >= 1 && ch <= CH_MAX) {
    g_ppsMgmt[ch] = sm; g_ppsData[ch] = sd;
    if (snf != 0) g_noise[ch] = snf;
  }
  if (finished) esp_wifi_set_promiscuous(false);
  s_diagGen.fetch_add(1, std::memory_order_relaxed);
}

static void appendMac(String& o, const uint8_t m[6]) {
  char b[18];
  snprintf(b, sizeof(b), "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
  o += b;
}

void wifiDiagJson(String& o) {
  static DiagData snap;
  portENTER_CRITICAL(&s_diagMux);
  memcpy(&snap, &s_diag, sizeof(snap));
  portEXIT_CRITICAL(&s_diagMux);

  int ord[DIAG_OTHER_MAX];
  for (int i = 0; i < snap.nOther; i++) ord[i] = i;
  for (int i = 0; i < snap.nOther; i++) {
    for (int j = i + 1; j < snap.nOther; j++) {
      if (snap.other[ord[j]].mgmt + snap.other[ord[j]].data > snap.other[ord[i]].mgmt + snap.other[ord[i]].data) {
        int tmp = ord[i]; ord[i] = ord[j]; ord[j] = tmp;
      }
    }
  }

  const char* stStr = snap.state == DIAG_RUN ? "run" : snap.state == DIAG_DONE ? "done" : snap.state == DIAG_STOP ? "stop" : "idle";
  float secs = snap.elapsed > 0 ? (float)snap.elapsed : 1.0f;
  char nb[160];

  o.reserve(2400);
  o = "{\"state\":\""; o += stStr;
  o += "\",\"elapsed\":"; o += snap.elapsed;
  o += ",\"dur\":"; o += DIAG_SEC;
  o += ",\"ch\":"; o += snap.ch;
  o += ",\"bw\":"; o += snap.bw;
  o += ",\"b\":\""; appendMac(o, snap.bssid); o += '"';
  o += ",\"s\":"; jsonStr(o, snap.ssid);
  o += ",\"softap\":"; o += snap.softApActive ? 1 : 0;

  o += ",\"rssi\":";
  if (snap.tRssiCnt > 0) {
    snprintf(nb, sizeof(nb), "{\"avg\":%.1f,\"min\":%d,\"max\":%d,\"n\":%lu}",
             (float)snap.tRssiSum / snap.tRssiCnt, (int)snap.tRssiMin, (int)snap.tRssiMax, (unsigned long)snap.tRssiCnt);
    o += nb;
  } else o += "null";

  o += ",\"noise\":";
  if (snap.nfCnt > 0) {
    snprintf(nb, sizeof(nb), "{\"avg\":%.1f,\"min\":%d,\"max\":%d,\"n\":%lu}",
             (float)snap.nfSum / snap.nfCnt, (int)snap.nfMin, (int)snap.nfMax, (unsigned long)snap.nfCnt);
    o += nb;
  } else o += "null";

  o += ",\"snr\":";
  if (snap.tRssiCnt > 0 && snap.nfCnt > 0) o += String(((float)snap.tRssiSum / snap.tRssiCnt) - ((float)snap.nfSum / snap.nfCnt), 1);
  else o += "null";

  snprintf(nb, sizeof(nb),
           ",\"chPkt\":{\"mgmt\":%lu,\"data\":%lu,\"mgmtPs\":%.1f,\"dataPs\":%.1f,\"mgmtPk\":%u,\"dataPk\":%u,\"mRet\":%lu,\"dRet\":%lu}",
           (unsigned long)snap.chMgmt, (unsigned long)snap.chData, snap.chMgmt / secs, snap.chData / secs,
           (unsigned)snap.mgmtPeak, (unsigned)snap.dataPeak, (unsigned long)snap.chMgmtRetry, (unsigned long)snap.chDataRetry);
  o += nb;

  snprintf(nb, sizeof(nb), ",\"tPkt\":{\"mgmt\":%lu,\"data\":%lu,\"bcn\":%lu,\"mRet\":%lu,\"dRet\":%lu}",
           (unsigned long)snap.tMgmt, (unsigned long)snap.tData, (unsigned long)snap.tBeacons,
           (unsigned long)snap.tMgmtRetry, (unsigned long)snap.tDataRetry);
  o += nb;

  o += ",\"ts\":{\"r\":[";
  for (int i = 0; i < snap.elapsed; i++) { if (i) o += ','; if (snap.secRssi[i] == -127) o += "null"; else o += (int)snap.secRssi[i]; }
  o += "],\"n\":[";
  for (int i = 0; i < snap.elapsed; i++) { if (i) o += ','; if (snap.secNoise[i] == 0) o += "null"; else o += (int)snap.secNoise[i]; }
  o += "],\"m\":[";
  for (int i = 0; i < snap.elapsed; i++) { if (i) o += ','; o += snap.secMgmt[i]; }
  o += "],\"d\":[";
  for (int i = 0; i < snap.elapsed; i++) { if (i) o += ','; o += snap.secData[i]; }
  o += "],\"rt\":[";
  for (int i = 0; i < snap.elapsed; i++) { if (i) o += ','; o += snap.secRetry[i]; }
  o += "],\"o\":[";
  for (int i = 0; i < snap.elapsed; i++) { if (i) o += ','; o += snap.secOther[i]; }
  o += "]},\"other\":[";

  for (int i = 0; i < snap.nOther; i++) {
    const DiagOther& ot = snap.other[ord[i]];
    if (i) o += ',';
    const char* v = ouiName(ot.bssid);
    o += "{\"b\":\""; appendMac(o, ot.bssid);
    o += "\",\"s\":"; jsonStr(o, ot.ssid);
    o += ",\"v\":"; jsonStr(o, v ? v : "");
    o += ",\"ch\":"; o += ot.ch;
    o += ",\"r\":"; if (ot.rssiCnt > 0) o += String((float)ot.rssiSum / ot.rssiCnt, 1); else o += "null";
    o += ",\"m\":"; o += (unsigned long)ot.mgmt;
    o += ",\"d\":"; o += (unsigned long)ot.data;
    o += ",\"bcn\":"; o += (unsigned long)ot.beacons;
    o += ",\"rt\":"; o += (unsigned long)ot.retry;
    o += '}';
  }
  o += "],\"otherMore\":"; o += snap.otherOverflow;
  o += '}';
}
