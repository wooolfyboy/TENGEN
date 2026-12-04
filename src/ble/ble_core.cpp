// ============================================================
//  ble_core.cpp — Bluetooth section: scanning, address merging, grouping into
//  "physical" devices, history, list, navigation. Receive only: listens to
//  advertisements, never connects.
// ============================================================
#include <NimBLEDevice.h>
#include "core/lang.h"
#include <algorithm>
#include "core/jsonutil.h"
#include "core/timeutil.h"
#include "ble/ble.h"
#include "ble/ble_declarative.h"
#include "ble/ble_model.h"
#include "ble/vendors.h"
#include "core/psram.h"
#include "core/display.h"
#include "core/leds.h"
#include "core/menu.h"
#include "core/settings.h"
#include "core/radio_sched.h"
#include "wifi/wifi.h"
#include <Preferences.h>

// ---------- raw data (written by the scanner callback, under mutex) ----------
// PSRAM-backed open-addressing hash table: zero DRAM heap churn in NimBLE callbacks.
struct DevSlot { uint64_t key; bool used; Dev val; };
struct DevTable {
  static const size_t CAP  = 1024;
  static const size_t MASK = CAP - 1;
  DevSlot* slots = nullptr;
  size_t   count = 0;

  static size_t hash(uint64_t k) {
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdULL;
    k ^= k >> 33;
    return (size_t)k & MASK;
  }
  void init() {
    if (!slots) slots = psAlloc<DevSlot>(CAP);
    count = 0;
  }
  size_t size() const { return count; }
  Dev* find(uint64_t key) {
    if (!slots) return nullptr;
    size_t i = hash(key);
    while (slots[i].used) {
      if (slots[i].key == key) return &slots[i].val;
      i = (i + 1) & MASK;
    }
    return nullptr;
  }
  bool insert(uint64_t key, const Dev& val) {
    if (!slots || count >= MAX_DEVS) return false;
    size_t i = hash(key);
    while (slots[i].used) {
      if (slots[i].key == key) { slots[i].val = val; return true; }
      i = (i + 1) & MASK;
    }
    slots[i].key  = key;
    slots[i].used = true;
    slots[i].val  = val;
    count++;
    return true;
  }
  void eraseAt(size_t pos) {
    if (!slots || !slots[pos].used) return;
    count--;
    size_t empty = pos, j = (pos + 1) & MASK;
    while (slots[j].used) {
      size_t home = hash(slots[j].key);
      bool inRange = (home <= j) ? (empty >= home && empty < j)
                                 : (empty >= home || empty < j);
      if (inRange) { slots[empty] = slots[j]; empty = j; }
      j = (j + 1) & MASK;
    }
    slots[empty].used = false;
  }
};
static DevTable g_seen;                       // by MAC address (in PSRAM)

struct SensSlot { uint64_t key; bool used; Sensor val; };
static SensSlot g_sens[MAX_SENSORS];          // weather sensors (flat pool)
static Sensor* sensGetOrAdd(uint64_t key, const uint8_t mac[6]) {
  int freeIdx = -1;
  for (size_t i = 0; i < MAX_SENSORS; i++) {
    if (g_sens[i].used) {
      if (g_sens[i].key == key) return &g_sens[i].val;
    } else if (freeIdx < 0) {
      freeIdx = (int)i;
    }
  }
  if (freeIdx < 0) return nullptr;
  SensSlot& sl = g_sens[freeIdx];
  sl.used = true;
  sl.key  = key;
  memset(&sl.val, 0, sizeof(Sensor));
  memcpy(sl.val.mac, mac, 6);
  return &sl.val;
}

static uint32_t g_nextEnt = 0;
static SemaphoreHandle_t g_lock;

// ---------- section state ----------
volatile int g_mode = 0;
bool  g_bleActive = true;
int   g_lastCount = 0;
int   g_lastRaw = 0;
int   g_sensCount = 0;

Sample g_hist[HIST_N];
int    g_histLen = 0;
static float    g_base = -1.0f;
static uint32_t g_lastSampleMs = 0;
static uint32_t g_cooldownMs = 0;

std::vector<uint32_t> g_order;
static uint32_t g_orderMs = 0;
uint32_t g_sel = 0;
int      g_top = 0;
static int      g_listMove = 0;
bool     g_detail = false;
static uint32_t g_lastTouch = 0;
int8_t   g_spark[SPARK_N];
int      g_sparkN = 0;
static uint32_t g_sparkEnt = 0, g_sparkMs = 0;

// ---------- snapshot for the current frame (bleUpdate) ----------
static std::map<uint32_t, Ent> g_ents;        // physical devices
static std::vector<Sensor> g_sensSnap;
static std::vector<Blip>   g_snap;
static int   g_typeCnt[T_NUM];
static Ent   g_bestEnt;
static int   g_bestRssi = -127;
static bool  g_have = false;
static Dev   g_detDev;                        // last known details of the selected one
static bool  g_detValid = false;
static uint32_t g_detFor = 0;

static bool bleIs(int m) { return navActive(&bleSection) && g_mode == m; }

// copy parsed advertisement fields + decoded intelligence into the address record
static void fillAdv(Dev& v, const AdvInfo& ai, const BleIntel& bi) {
  if (ai.nameLen && !v.name[0]) {
    strncpy(v.name, ai.name, sizeof(v.name) - 1); v.name[sizeof(v.name) - 1] = 0;
  }
  if (ai.hasMfr) {
    v.hasCid = true; v.cid = ai.cid; v.mfrLen = ai.mfrLen;
    memcpy(v.mfr, ai.mfr, sizeof(v.mfr));
  }
  if (ai.hasApp) v.appearance = ai.appearance;
  for (uint8_t i = 0; i < ai.nUuid; i++) {
    bool have = false;
    for (uint8_t k = 0; k < v.nU; k++) if (v.uuids[k] == ai.uuids[i]) have = true;
    if (!have && v.nU < 4) v.uuids[v.nU++] = ai.uuids[i];
  }
  if (bi.txPwr != 127) { v.txPwr = bi.txPwr; v.flags |= DF_HAS_TX; }
  if (bi.bat  != 255) v.bat  = bi.bat;
  if (bi.batL != 255) v.batL = bi.batL;
  if (bi.batR != 255) v.batR = bi.batR;
  if (bi.batC != 255) v.batC = bi.batC;
  if (bi.model[0]) strlcpy(v.model, bi.model, sizeof(v.model));
  if (bi.state[0]) strlcpy(v.state, bi.state, sizeof(v.state));
  v.flags |= (bi.flags & ~(DF_ACTIVE | DF_MOVING));
  if (bi.flags & DF_ACTIVE) v.flags |= DF_ACTIVE;
}

// ---------- scanner callback (NimBLE 2.x) ----------
class ScanCB : public NimBLEScanCallbacks {
  void onResult(const NimBLEAdvertisedDevice* d) override {
    const NimBLEAddress& addr = d->getAddress();
    uint64_t key = (uint64_t)addr | ((uint64_t)addr.getType() << 48);
    int rssi = d->getRSSI();
    const uint8_t* mac = addr.getVal();

    AdvInfo ai;
    const std::vector<uint8_t>& pl = d->getPayload();
    parseAdv(pl.data(), pl.size(), ai);
    BleIntel bi;
    decodeIntel(ai, bi);
    SensorReading sr;
    bool isSensor = parseSensor(pl.data(), pl.size(), sr);
    if (!isSensor) {
      BleDeclReading dr;
      if (bleDeclDecode(pl.data(), pl.size(), dr)) {
        sr.hasT = dr.hasT; sr.hasH = dr.hasH; sr.hasB = dr.hasB; sr.hasP = dr.hasP; sr.hasCO2 = dr.hasCO2;
        sr.hasDoor = dr.hasDoor; sr.doorOpen = dr.doorOpen;
        sr.hasMotion = dr.hasMotion; sr.motion = dr.motion;
        sr.hasLeak = dr.hasLeak; sr.leak = dr.leak;
        sr.hasLux = dr.hasLux;
        sr.temp = dr.temp; sr.hum = dr.hum; sr.batt = dr.batt; sr.press = dr.press; sr.co2 = dr.co2; sr.lux = dr.lux;
        sr.model = dr.model;
        isSensor = true;
      }
    }
    Vend     vend = resolveVendor(ai);
    uint8_t  type = classify(ai);
    if (isSensor) type = T_SENSOR;
    uint32_t sig  = advSignature(ai);
    BleBehavSig bsig = bleBehavioralSig(ai, 0);
    uint8_t akind = A_PUBLIC;
    if (addr.getType() == BLE_ADDR_RANDOM) {
      switch (mac[5] >> 6) {          // top two address bits
        case 3:  akind = A_STATIC;   break;
        case 1:  akind = A_ROTATING; break;
        default: akind = A_NONRES;   break;
      }
    }
    bool rnd = (akind == A_ROTATING || akind == A_NONRES);

    if (xSemaphoreTake(g_lock, pdMS_TO_TICKS(20)) != pdTRUE) return;
    uint32_t now = millis();
    Dev* found = g_seen.find(key);
    if (found) {
      Dev& v = *found;
      uint32_t gap = msSince(now, v.t);
      if (gap >= 20 && gap <= 5000) {
        v.advIntMs = v.advIntMs ? (uint16_t)((v.advIntMs * 3 + gap) / 4) : (uint16_t)gap;
      }
      v.t = now; v.rssi = rssi; v.pkts++;
      v.rssiS = (int8_t)((v.rssiS * 3 + rssi) / 4);
      // Anti-multipath sub-dB float tracker + RSSI jitter estimator for motion detection
      {
        float m = (float)rssi;
        float diff = fabsf(m - v.rssiF);
        v.rssiJit = v.rssiJit * 0.82f + diff * 0.18f;
        float a = (m >= v.rssiF) ? 0.38f : (m < v.rssiF - 7.0f ? 0.08f : 0.22f);
        v.rssiF += (m - v.rssiF) * a;
      }
      // Rolling 4s packet-rate tracker for Active / Sleeping detection
      if (!v.rateMs) { v.rateMs = now; v.rateCnt = 1; }
      else {
        v.rateCnt++;
        uint32_t dt = msSince(now, v.rateMs);
        if (dt >= 4000) {
          uint32_t p10 = (uint32_t)v.rateCnt * 10000UL / dt;
          v.pps10 = (uint8_t)(p10 > 250 ? 250 : p10);
          v.rateMs = now;
          v.rateCnt = 0;
        }
      }
      if (v.pps10 >= 25 || (bi.flags & DF_ACTIVE)) v.flags |= DF_ACTIVE;
      else if (v.pps10 > 0 && v.pps10 <= 8 && !(bi.flags & DF_ACTIVE)) v.flags &= ~DF_ACTIVE;
      if (v.rssiJit >= 2.6f && v.pkts >= 6) v.flags |= DF_MOVING;
      else if (v.rssiJit <= 1.5f) v.flags &= ~DF_MOVING;

      if (rssi < v.rmin) v.rmin = rssi;
      if (rssi > v.rmax) v.rmax = rssi;
      if (vend.score > v.vscore) { v.cat = vend.cat; v.vkind = vend.kind; v.vcode = vend.code; v.vscore = vend.score; }
      if (type != T_UNKNOWN) v.type = type;
      if (!v.sig) v.sig = sig;
      BleBehavSig bs2 = bleBehavioralSig(ai, v.advIntMs);
      if (bs2.entropyBits >= v.behavEntropy && bs2.hash) {
        v.behavHash = bs2.hash;
        v.behavEntropy = bs2.entropyBits;
      }
      fillAdv(v, ai, bi);
    } else if (g_seen.size() < MAX_DEVS) {
      Dev nd; memset(&nd, 0, sizeof(nd));
      nd.t = now; nd.first = now; nd.sig = sig; nd.pkts = 1;
      nd.behavHash = bsig.hash; nd.behavEntropy = bsig.entropyBits;
      nd.rssi = nd.rssiS = nd.rmin = nd.rmax = (int8_t)rssi;
      nd.rssiF = (float)rssi;
      nd.txPwr = 127; nd.bat = nd.batL = nd.batR = nd.batC = 255;
      nd.rateMs = now; nd.rateCnt = 1;
      nd.cat = vend.cat; nd.vkind = vend.kind; nd.vcode = vend.code; nd.vscore = vend.score;
      nd.type = type; nd.akind = akind; nd.rnd = rnd;
      memcpy(nd.mac, mac, 6);
      fillAdv(nd, ai, bi);
      // look for a "predecessor": same fingerprint, recently went silent
      if (rnd && sig && g_seen.slots) {
        Dev* best = nullptr; int bestDiff = MERGE_DB + 1;
        for (size_t i = 0; i < DevTable::CAP; i++) {
          if (!g_seen.slots[i].used) continue;
          Dev& o = g_seen.slots[i].val;
          if (!o.rnd || o.merged || o.sig != sig) continue;
          uint32_t age = msSince(now, o.t);
          if (age < STALE_MIN || age > STALE_MAX) continue;
          int diff = abs((int)o.rssi - rssi);
          if (diff < bestDiff) { bestDiff = diff; best = &o; }
        }
        if (best) {
          best->merged = true;
          nd.ent = best->ent;
          nd.first = best->first;
          nd.pkts += best->pkts;
          if (best->advIntMs && !nd.advIntMs) nd.advIntMs = best->advIntMs;
          if (best->behavEntropy > nd.behavEntropy) {
            nd.behavHash = best->behavHash;
            nd.behavEntropy = best->behavEntropy;
          }
          if (best->rmin < nd.rmin) nd.rmin = best->rmin;
          if (best->rmax > nd.rmax) nd.rmax = best->rmax;
          if (nd.type == T_UNKNOWN) nd.type = best->type;
          if (best->vscore > nd.vscore) {
            nd.cat = best->cat; nd.vkind = best->vkind; nd.vcode = best->vcode; nd.vscore = best->vscore;
          }
          if (!nd.name[0]) memcpy(nd.name, best->name, sizeof(nd.name));
          if (nd.txPwr == 127 && best->txPwr != 127) { nd.txPwr = best->txPwr; nd.flags |= DF_HAS_TX; }
          if (nd.bat  == 255) nd.bat  = best->bat;
          if (nd.batL == 255) nd.batL = best->batL;
          if (nd.batR == 255) nd.batR = best->batR;
          if (nd.batC == 255) nd.batC = best->batC;
          if (!nd.model[0] && best->model[0]) strlcpy(nd.model, best->model, sizeof(nd.model));
          if (!nd.state[0] && best->state[0]) strlcpy(nd.state, best->state, sizeof(nd.state));
        }
      }
      if (!nd.ent) nd.ent = ++g_nextEnt;
      g_seen.insert(key, nd);
    }

    // weather sensor reading
    if (isSensor) {
      Sensor* sp = sensGetOrAdd(key, mac);
      if (sp) {
        Sensor& S = *sp;
        S.t = now; S.rssi = rssi;
        if (sr.hasT)   { S.r.temp = sr.temp;   S.r.hasT = true; }
        if (sr.hasH)   { S.r.hum = sr.hum;     S.r.hasH = true; }
        if (sr.hasB)   { S.r.batt = sr.batt;   S.r.hasB = true; }
        if (sr.hasP)   { S.r.press = sr.press; S.r.hasP = true; }
        if (sr.hasCO2) { S.r.co2 = sr.co2;     S.r.hasCO2 = true; }
        if (sr.hasDoor)   { S.r.doorOpen = sr.doorOpen; S.r.hasDoor = true; }
        if (sr.hasMotion) { S.r.motion   = sr.motion;   S.r.hasMotion = true; }
        if (sr.hasLeak)   { S.r.leak     = sr.leak;     S.r.hasLeak = true; }
        if (sr.hasLux)    { S.r.lux      = sr.lux;      S.r.hasLux = true; }
        S.r.model = sr.model;
        if (ai.nameLen && !S.name[0]) {
          strncpy(S.name, ai.name, sizeof(S.name) - 1); S.name[sizeof(S.name) - 1] = 0;
        }
      }
    }
    xSemaphoreGive(g_lock);
  }
};

// ---------- history sampler (once a second) + +-7 event detector ----------
void bleSample(uint32_t now) {
  if (!g_bleActive) return;                       // Bluetooth paused: no history
  if (now - g_lastSampleMs < 1000) return;
  g_lastSampleMs = now;
  int c = g_lastCount;

  if (g_base < 0) g_base = c;                     // init
  int8_t ev = 0;
  float delta = c - g_base;
  if (g_thresh > 0 && (int32_t)(now - g_cooldownMs) >= 0) {
    if (delta >= g_thresh)       { ev = +1; g_base = c; g_cooldownMs = now + 3000; }
    else if (delta <= -g_thresh) { ev = -1; g_base = c; g_cooldownMs = now + 3000; }
  }
  if (ev != 0 && navActive(&bleSection)) ledsEvent(ev);   // LED feed only inside the Bluetooth section
  g_base += 0.15f * (c - g_base);                 // baseline drift (EMA)

  Sample s = { c, g_base, ev };
  if (g_histLen < HIST_N) g_hist[g_histLen++] = s;
  else { memmove(&g_hist[0], &g_hist[1], sizeof(Sample) * (HIST_N - 1)); g_hist[HIST_N - 1] = s; }
}

void bleBegin() {
  g_lock = xSemaphoreCreateMutex();
  g_seen.init();
  NimBLEDevice::init("");
  NimBLEScan* s = NimBLEDevice::getScan();
  s->setScanCallbacks(new ScanCB(), true);   // true = every packet, not just the first
  s->setActiveScan(true);
  s->setInterval(100);
  s->setWindow(99);
  s->setMaxResults(0);                        // do not accumulate results: all handled in the callback
  g_bleActive = false;                        // scanning starts only on entering the section
}

void bleRadioOn() {
  if (g_bleActive) return;
  if (!NimBLEDevice::getScan()->start(0, false)) return;
  g_bleActive = true;
  g_base = -1;                              // re-learn the event baseline
  g_cooldownMs = millis() + 10000;          // and stay quiet while the list fills
}

bool bleRadioActive() { return g_bleActive; }

// ids of devices on air now (for "radio weather": who came, who left)
int bleEntityIds(uint32_t* out, int max) {
  int n = 0;
  for (auto& kv : g_ents) { if (n >= max) break; out[n++] = kv.first; }
  return n;
}

void bleRadioOff() {
  if (!g_bleActive) return;
  NimBLEDevice::getScan()->stop();
  g_bleActive = false;
}

// ---------- "calm" signal for screens ----------
// One device's signal always jitters by +-2-3 dB; that is useless and makes
// Scope targets and City towers twitch. So:
//  - the target moves only when the smoothed signal is STEADY_DB away from it;
//  - the shown value eases to the target (~0.7 s), no jumps.
// Looks matter more than accuracy: sorting and filters still use rssiS.
struct Steady { float shown; int8_t target; uint32_t t; };
static std::map<uint32_t, Steady> g_steady;
static const int STEADY_DB = 4;
static const int BEST_HYST_DB = 3;            // "nearest" changes only if another is stronger by 3 dB
static uint32_t g_steadyMs = 0, g_bestId = 0;

static int steadyRssi(uint32_t id, int rs, uint32_t now, float k) {
  auto it = g_steady.find(id);
  if (it == g_steady.end()) { g_steady[id] = { (float)rs, (int8_t)rs, now }; return rs; }
  Steady& s = it->second;
  s.t = now;
  if (abs(rs - s.target) >= STEADY_DB) s.target = (int8_t)rs;
  s.shown += (s.target - s.shown) * k;
  return (int)lroundf(s.shown);
}

// ---------- device labels (set by the user on the tablet) ----------
// Stored per MAC + behavioral signature in NVS, up to LABEL_MAX.
// Labels survive RPA address rotation when behavioral signature entropy >= 24 bits.
#define LABEL_MAX 32
static const uint8_t BLE_BEHAV_ENTROPY_MIN = 24;
struct LabelLegacy { uint8_t mac[6]; char name[21]; };
struct Label { uint8_t mac[6]; uint32_t behavHash; uint8_t behavEntropy; uint8_t pad; char name[21]; };
static Label g_labels[LABEL_MAX];
static int   g_nLabels = -1;                              // -1 = not loaded yet

static void labelsLoad() {
  if (g_nLabels >= 0) return;
  Preferences p; p.begin("labels", true);
  size_t n2 = p.getBytes("l2", g_labels, sizeof(g_labels));
  if (n2 > 0) {
    p.end();
    g_nLabels = (int)(n2 / sizeof(Label));
    return;
  }
  LabelLegacy old[LABEL_MAX];
  size_t n1 = p.getBytes("l", old, sizeof(old));
  p.end();
  int cnt = (int)(n1 / sizeof(LabelLegacy));
  for (int i = 0; i < cnt && i < LABEL_MAX; i++) {
    memset(&g_labels[i], 0, sizeof(Label));
    memcpy(g_labels[i].mac, old[i].mac, 6);
    strlcpy(g_labels[i].name, old[i].name, sizeof(g_labels[i].name));
  }
  g_nLabels = cnt;
}
static void labelsSave() {
  Preferences p; p.begin("labels", false);
  if (g_nLabels > 0) p.putBytes("l2", g_labels, g_nLabels * sizeof(Label)); else p.remove("l2");
  p.end();
}
static const char* labelFor(const uint8_t* mac, uint32_t behavHash, uint8_t behavEntropy) {
  for (int i = 0; i < g_nLabels; i++) if (!memcmp(g_labels[i].mac, mac, 6)) return g_labels[i].name;
  if (behavHash != 0 && behavEntropy >= BLE_BEHAV_ENTROPY_MIN) {
    for (int i = 0; i < g_nLabels; i++) {
      if (g_labels[i].behavHash == behavHash && g_labels[i].behavEntropy >= BLE_BEHAV_ENTROPY_MIN) {
        return g_labels[i].name;
      }
    }
  }
  return nullptr;
}

// /api/label: label a device (id from the stream) or clear it (empty name)
bool bleLabelSet(uint32_t id, const char* name, bool& stable) {
  labelsLoad();
  auto it = g_ents.find(id);
  if (it == g_ents.end()) return false;
  uint8_t mac[6]; uint8_t akind = A_ROTATING;
  uint32_t bHash = 0; uint8_t bEnt = 0;
  if (xSemaphoreTake(g_lock, pdMS_TO_TICKS(100)) != pdTRUE) return false;
  Dev* d = g_seen.find(it->second.key);
  bool ok = d != nullptr;
  if (ok) {
    memcpy(mac, d->mac, 6); akind = d->akind;
    bHash = d->behavHash; bEnt = d->behavEntropy;
  }
  xSemaphoreGive(g_lock);
  if (!ok) return false;
  stable = (akind == A_PUBLIC || akind == A_STATIC || bEnt >= BLE_BEHAV_ENTROPY_MIN);
  int k = 0;
  while (k < g_nLabels && memcmp(g_labels[k].mac, mac, 6)) k++;
  if (k == g_nLabels && bHash != 0 && bEnt >= BLE_BEHAV_ENTROPY_MIN) {
    for (int i = 0; i < g_nLabels; i++) {
      if (g_labels[i].behavHash == bHash && g_labels[i].behavEntropy >= BLE_BEHAV_ENTROPY_MIN) { k = i; break; }
    }
  }
  if (!name || !name[0]) {                                  // clear
    if (k < g_nLabels) { g_labels[k] = g_labels[g_nLabels - 1]; g_nLabels--; }
  } else {
    if (k == g_nLabels) {
      if (g_nLabels >= LABEL_MAX) { memmove(g_labels, g_labels + 1, sizeof(Label) * (LABEL_MAX - 1)); k = LABEL_MAX - 1; }   // full: evict the oldest
      else g_nLabels++;
      memset(&g_labels[k], 0, sizeof(Label));
    }
    memcpy(g_labels[k].mac, mac, 6);
    g_labels[k].behavHash = bHash;
    g_labels[k].behavEntropy = bEnt;
    size_t n = strlen(name);
    if (n > 20) {                                           // do not cut in the middle of a UTF-8 character
      n = 20;
      while (n > 0 && (name[n] & 0xC0) == 0x80) n--;
    }
    memcpy(g_labels[k].name, name, n); g_labels[k].name[n] = 0;
  }
  labelsSave();
  return true;
}

// ---------- every frame: addresses -> physical devices ----------
void bleUpdate(uint32_t now) {
  labelsLoad();
  if (g_detFor != g_sel) { g_detValid = false; g_detFor = g_sel; }
  bool wantDetail = bleIs(M_LIST) && g_detail;
  uint32_t detT = 0;
  int raw = 0;
  if (xSemaphoreTake(g_lock, pdMS_TO_TICKS(100)) != pdTRUE) return;   // keep previous frame on contention
  // do not recreate map nodes every frame (less heap churn): zero them, drop the missing ones below
  for (auto& kv : g_ents) memset(&kv.second, 0, sizeof(Ent));
  g_sensSnap.clear();
  g_snap.clear();
  int thr = RANGES[g_range].dbm;
  if (g_seen.slots) {
    for (size_t i = 0; i < DevTable::CAP; ) {
      if (g_seen.slots[i].used && msSince(now, g_seen.slots[i].val.t) > REMEMBER_MS) {
        g_seen.eraseAt(i);
        continue;
      }
      i++;
    }
    for (size_t i = 0; i < DevTable::CAP; i++) {
      if (!g_seen.slots[i].used) continue;
      Dev& d = g_seen.slots[i].val;
      // range filter with hysteresis + drop single-packet devices
      if (!d.inRange && d.rssiS >= thr) d.inRange = true;
      else if (d.inRange && d.rssiS < thr - RANGE_HYST_DB) d.inRange = false;
      if (!d.inRange || d.pkts < MIN_PKTS) continue;
      Ent& e = g_ents[d.ent];           // a new Ent is created zeroed
      if (e.t == 0) { e.txPwr = 127; e.bat = e.batL = e.batR = e.batC = 255; }
      if (d.t >= e.t) { e.t = d.t; e.rssi = d.rssi; e.rssiS = d.rssiS; e.key = g_seen.slots[i].key; }
      if (!e.first || d.first < e.first) e.first = d.first;
      if (d.pkts > e.pkts) e.pkts = d.pkts;
      if (e.nMacs < 255) e.nMacs++;                // uint8_t: do not wrap to 0
      if (d.type != T_UNKNOWN) e.type = d.type;
      if (d.vscore > e.vscore) { e.cat = d.cat; e.vkind = d.vkind; e.vcode = d.vcode; e.vscore = d.vscore; }
      if (d.name[0] && !e.name[0]) memcpy(e.name, d.name, sizeof(e.name));
      if (g_nLabels > 0 && !e.label[0]) { const char* l = labelFor(d.mac, d.behavHash, d.behavEntropy); if (l) strlcpy(e.label, l, sizeof(e.label)); }
      e.flags |= d.flags;
      if (d.txPwr != 127) e.txPwr = d.txPwr;
      if (d.bat  != 255) e.bat  = d.bat;
      if (d.batL != 255) e.batL = d.batL;
      if (d.batR != 255) e.batR = d.batR;
      if (d.batC != 255) e.batC = d.batC;
      if (d.pps10 > e.pps10) e.pps10 = d.pps10;
      if (d.model[0] && !e.model[0]) strlcpy(e.model, d.model, sizeof(e.model));
      if (d.state[0] && !e.state[0]) strlcpy(e.state, d.state, sizeof(e.state));
      if (wantDetail && d.ent == g_sel && d.t >= detT) { g_detDev = d; detT = d.t; g_detValid = true; }
    }
  }
  raw = (int)g_seen.size();
  g_sensCount = 0;
  for (size_t i = 0; i < MAX_SENSORS; i++) {
    if (!g_sens[i].used) continue;
    if (msSince(now, g_sens[i].val.t) > SENSOR_REMEMBER_MS) { g_sens[i].used = false; continue; }
    g_sensCount++;
    if (bleIs(M_WEATHER)) g_sensSnap.push_back(g_sens[i].val);
  }
  xSemaphoreGive(g_lock);
  for (auto it = g_ents.begin(); it != g_ents.end(); )   // not seen this frame: gone
    if (it->second.t == 0) it = g_ents.erase(it); else ++it;

  // calm values for all screens
  float dt = g_steadyMs ? msSince(now, g_steadyMs) / 1000.0f : 0.0f;
  g_steadyMs = now;
  float k = 1.0f - expf(-dt / 0.7f);
  for (auto& kv : g_ents) kv.second.rssi = steadyRssi(kv.first, kv.second.rssiS, now, k);
  for (auto it = g_steady.begin(); it != g_steady.end(); )
    if (msSince(now, it->second.t) > REMEMBER_MS) it = g_steady.erase(it); else ++it;

  g_have = false; g_bestRssi = -127; memset(&g_bestEnt, 0, sizeof(g_bestEnt));
  memset(g_typeCnt, 0, sizeof(g_typeCnt));
  bool wantScope = bleIs(M_SCOPE);
  auto prevBest = g_ents.find(g_bestId);
  int prevR = prevBest != g_ents.end() ? prevBest->second.rssi + BEST_HYST_DB : -127;
  if (prevBest != g_ents.end()) { g_bestRssi = prevR; g_bestEnt = prevBest->second; g_have = true; }
  for (auto& kv : g_ents) {
    const Ent& e = kv.second;
    if (e.rssi > g_bestRssi) { g_bestRssi = e.rssi; g_bestEnt = e; g_bestId = kv.first; g_have = true; }
    g_typeCnt[e.type < T_NUM ? (int)e.type : (int)T_UNKNOWN]++;
    // blip angle comes from the physical device id: stable across MAC changes
    if (wantScope) { Blip b = { e.rssi, kv.first * 2654435761u, e.cat, e.type, {0} }; strlcpy(b.label, e.label, sizeof(b.label)); g_snap.push_back(b); }
  }
  if (g_have) g_bestRssi = g_bestEnt.rssi;            // drop the hysteresis head start
  g_lastCount = (int)g_ents.size();
  g_lastRaw = raw;
}

// ---------- list: "sticky" order and row selection ----------
static void listUpdate(uint32_t now) {
  // nearest on top, but rows do not jump:
  //  - while the wheel turns or details are open, the order is frozen;
  //  - neighbours swap only if the signal differs by > ORDER_HYST_DB;
  //  - new devices go to their place, departed ones are removed.
  bool frozen = g_detail || (msSince(now, g_lastTouch) < ORDER_FREEZE);
  if (g_order.empty() || (!frozen && msSince(now, g_orderMs) >= ORDER_EVERY)) {
    struct Item { uint32_t id; int8_t rs; };
    static std::vector<Item> o;
    o.clear(); o.reserve(g_ents.size());
    for (uint32_t id : g_order) {
      auto it = g_ents.find(id);
      if (it != g_ents.end()) o.push_back({ id, it->second.rssiS });
    }
    for (size_t pass = 0; pass < o.size(); pass++) {
      bool sw = false;
      for (size_t i = 0; i + 1 < o.size(); i++)
        if (o[i + 1].rs > o[i].rs + ORDER_HYST_DB) { std::swap(o[i], o[i + 1]); sw = true; }
      if (!sw) break;
    }
    for (auto& kv : g_ents) {
      uint32_t id = kv.first;
      bool seen = false;
      for (const auto& x : o) if (x.id == id) { seen = true; break; }
      if (seen) continue;
      int8_t r = kv.second.rssiS;
      size_t pos = 0;
      while (pos < o.size() && o[pos].rs >= r) pos++;
      o.insert(o.begin() + pos, { id, r });
    }
    g_order.resize(o.size());
    for (size_t i = 0; i < o.size(); i++) g_order[i] = o[i].id;
    g_orderMs = now;
  }
  int n = (int)g_order.size();
  int idx = -1;
  for (int i = 0; i < n; i++) if (g_order[i] == g_sel) { idx = i; break; }
  int mv = g_listMove; g_listMove = 0;
  bool keep = (idx < 0 && g_detail && mv == 0);   // selected one vanished: keep its details
  if (!keep && n > 0) {
    if (idx < 0) idx = 0;
    idx = constrain(idx + mv, 0, n - 1);
    g_sel = g_order[idx];
    if (idx < g_top) g_top = idx;
    if (idx >= g_top + LIST_ROWS) g_top = idx - LIST_ROWS + 1;
  }
  if (g_top > n - LIST_ROWS) g_top = n - LIST_ROWS;
  if (g_top < 0) g_top = 0;
}

static void drawListOrDetail(uint32_t now) {
  listUpdate(now);
  if (!(g_detail && g_sel)) { drawList(g_ents); return; }
  auto it = g_ents.find(g_sel);
  bool inMap = it != g_ents.end();
  // signal history of the selected one: a point every 0.5 s
  if (g_sparkEnt != g_sel) { g_sparkEnt = g_sel; g_sparkN = 0; g_sparkMs = 0; }
  if (msSince(now, g_sparkMs) >= 500) {
    g_sparkMs = now;
    int8_t v = (inMap && msSince(now, it->second.t) < 3000) ? (int8_t)it->second.rssi : (int8_t)-127;
    if (g_sparkN < SPARK_N) g_spark[g_sparkN++] = v;
    else { memmove(g_spark, g_spark + 1, SPARK_N - 1); g_spark[SPARK_N - 1] = v; }
  }
  static Ent lastEnt;
  if (inMap) lastEnt = it->second;
  if (g_detValid) drawDetail(g_detDev, lastEnt, inMap, now);
  else            drawList(g_ents);
}

// ---------- section for the menu ----------
static void bleSubtitle(char* out, size_t n) {
  if (g_bleActive) snprintf(out, n, L("%d devices", "%d в эфире"), g_lastCount);
  else             snprintf(out, n, "%s", L("off", "выкл"));
}
static void bleEnter() { wifiRadioOff(); radioLease(RC_UI, R_BLE, RP_NORMAL); radioSchedTick(millis()); }
static void bleLeave() { radioRelease(RC_UI); radioSchedTick(millis()); ledsOff(); }   // release UI lease only; bg Intel/BB keep theirs

static void bleScreenInfo(int i, SubItem& it) {
  const char* const names[NUM_MODES] = { L("Overview", "Обзор"), L("Scope", "Радар"), L("Nearest", "Ближайшее"), L("Devices", "Устройства"), L("Weather", "Погода") };
  const char* const descs[NUM_MODES] = { L("count, trend, types", "число, тренд, типы"), L("AT-radar & contacts", "радар и эфир вокруг"), L("closest device", "самое близкое"),
    L("list + dossier", "список и досье"), L("BLE thermometers", "BLE-термометры") };
  it.name = names[i]; it.desc = descs[i]; it.value[0] = 0;
  switch (i) {
    case M_OVERVIEW: case M_LIST: snprintf(it.value, sizeof(it.value), "%d", g_lastCount); break;
    case M_SCOPE: {
      int top = -1;
      for (int t = 1; t < T_NUM; t++) if (g_typeCnt[t] > 0 && (top < 0 || g_typeCnt[t] > g_typeCnt[top])) top = t;
      if (top > 0) snprintf(it.value, sizeof(it.value), "%s %d", typeName(top), g_typeCnt[top]);
      break;
    }
    case M_NEAREST:
      if (g_have) snprintf(it.value, sizeof(it.value), L("%d dBm", "%d дБм"), g_bestRssi); else strlcpy(it.value, "-", sizeof(it.value));
      break;
    case M_WEATHER:
      if (g_sensCount) snprintf(it.value, sizeof(it.value), "%d", g_sensCount); else strlcpy(it.value, "-", sizeof(it.value));
      break;
  }
}
static int  bleScreenNow() { return g_mode; }
static void bleOpen(int m) { g_mode = m; g_detail = false; }
static void bleClose() { g_detail = false; }

static void bleClick() {
  if (g_mode == M_LIST) { g_detail = !g_detail; g_lastTouch = millis(); return; }
}
static void bleRotate(int dir) {
  static uint32_t last = 0;
  if (g_mode == M_LIST) { g_listMove += dir; g_lastTouch = millis(); return; }
  if (millis() - last < 120) return;               // so screens do not flip by on fast spinning
  last = millis();
  g_mode = (g_mode + dir + NUM_MODES) % NUM_MODES;
  g_detail = false;
}
static bool bleBack() {
  if (g_detail) { g_detail = false; return true; }
  return false;
}
static void bleDraw(uint32_t now) {
  switch (g_mode) {
    case M_OVERVIEW: drawOverview(g_lastCount, g_lastRaw, g_typeCnt); break;
    case M_SCOPE:    drawScope(g_snap); break;
    case M_NEAREST:  drawNearest(g_have, g_bestRssi, g_bestEnt, g_lastCount); break;
    case M_LIST:     drawListOrDetail(now); break;
    default:         drawWeather(g_sensSnap, now); break;
  }
}

const Section bleSection = {
  "Bluetooth", 80, 150, 240, iconBluetooth, bleSubtitle,
  bleEnter, bleLeave,
  NUM_MODES, bleScreenInfo, bleScreenNow, bleOpen, bleClose,
  bleClick, bleRotate, bleBack, nullptr, bleDraw,
};

// Compact human-readable intelligence tag for stream/UI (guaranteed short, <= 28 chars)
static void formatIntelTag(const Ent& e, char* out, size_t n) {
  out[0] = 0;
  if (e.flags & DF_SEPARATED) { strlcpy(out, "Separated!", n); return; }
  if (e.batL <= 100 || e.batR <= 100 || e.batC <= 100) {
    char b[28]; int p = 0;
    if (e.batL <= 100) p += snprintf(b + p, sizeof(b) - p, "L%d ", e.batL);
    if (e.batR <= 100) p += snprintf(b + p, sizeof(b) - p, "R%d ", e.batR);
    if (e.batC <= 100) p += snprintf(b + p, sizeof(b) - p, "C%d", e.batC);
    while (p > 0 && b[p - 1] == ' ') b[--p] = 0;
    if (e.model[0]) snprintf(out, n, "%s %s", e.model, b);
    else            strlcpy(out, b, n);
    return;
  }
  if (e.model[0]) { strlcpy(out, e.model, n); return; }
  if (e.state[0]) { strlcpy(out, e.state, n); return; }
}

// ---------- for the web page: devices as JSON ----------

void bleJson(String& o) {
  uint32_t now = millis();
  std::vector<std::pair<uint32_t, const Ent*>> v;
  v.reserve(g_ents.size());
  for (auto& kv : g_ents) v.push_back({ kv.first, &kv.second });
  std::sort(v.begin(), v.end(), [](const std::pair<uint32_t, const Ent*>& a, const std::pair<uint32_t, const Ent*>& b) { return a.second->rssiS > b.second->rssiS; });
  if (v.size() > 150) v.resize(150);
  o.reserve(64 + v.size() * 130);
  o += "{\"on\":"; o += g_bleActive ? "true" : "false";
  o += ",\"count\":"; o += g_lastCount;
  o += ",\"macs\":"; o += g_lastRaw;
  o += ",\"dev\":[";
  bool first = true;
  for (auto& pe : v) {
    const Ent* e = pe.second;
    if (!first) o += ',';
    first = false;
    char tag[30]; formatIntelTag(*e, tag, sizeof(tag));
    o += "{\"id\":"; o += pe.first;
    o += ",\"n\":"; jsonStr(o, e->name[0] ? e->name : e->model);
    o += ",\"t\":"; jsonStr(o, typeName(e->type));
    o += ",\"v\":"; jsonStr(o, vendorLabel(e->cat, e->vkind, e->vcode));
    o += ",\"r\":"; o += e->rssiS;
    o += ",\"m\":"; o += e->nMacs;
    o += ",\"p\":"; o += e->pkts;
    o += ",\"age\":"; o += msSince(now, e->first) / 1000;
    if (e->flags) { o += ",\"f\":"; o += e->flags; }
    if (e->bat <= 100) { o += ",\"bat\":"; o += e->bat; }
    if (tag[0]) { o += ",\"info\":"; jsonStr(o, tag); }
    if (e->txPwr != 127) { o += ",\"tx\":"; o += e->txPwr; }
    o += '}';
  }
  o += "],\"sens\":[";
  if (xSemaphoreTake(g_lock, pdMS_TO_TICKS(50)) == pdTRUE) {
    bool f = true;
    for (size_t i = 0; i < MAX_SENSORS; i++) {
      if (!g_sens[i].used) continue;
      const Sensor& z = g_sens[i].val;
      if (!f) o += ',';
      f = false;
      o += "{\"n\":"; jsonStr(o, z.name[0] ? z.name : z.r.model);
      o += ",\"mo\":"; jsonStr(o, z.r.model);
      o += ",\"r\":"; o += z.rssi;
      o += ",\"ago\":"; o += msSince(now, z.t) / 1000;
      if (z.r.hasT) { o += ",\"t\":"; o += String(z.r.temp, 1); }
      if (z.r.hasH) { o += ",\"h\":"; o += String(z.r.hum, 0); }
      if (z.r.hasB) { o += ",\"b\":"; o += z.r.batt; }
      if (z.r.hasP) { o += ",\"p\":"; o += String(z.r.press, 1); }
      if (z.r.hasCO2) { o += ",\"co2\":"; o += z.r.co2; }
      if (z.r.hasDoor) { o += ",\"door\":"; o += z.r.doorOpen ? 1 : 0; }
      if (z.r.hasMotion) { o += ",\"mot\":"; o += z.r.motion ? 1 : 0; }
      if (z.r.hasLeak) { o += ",\"leak\":"; o += z.r.leak ? 1 : 0; }
      if (z.r.hasLux) { o += ",\"lux\":"; o += (int)z.r.lux; }
      o += '}';
    }
    xSemaphoreGive(g_lock);
  }
  o += "]}";
}

// details of one device: all its addresses (MACs rotate), services, manufacturer data + decoded intel
void bleDevJson(uint32_t id, String& o) {
  static const char* const AK[] = { "public", "static random", "rotating (private)", "non-resolvable" };
  uint32_t now = millis();
  o = "{\"addr\":[";
  if (xSemaphoreTake(g_lock, pdMS_TO_TICKS(50)) == pdTRUE) {
    bool f = true;
    const Dev* best = nullptr;
    if (g_seen.slots) {
      for (size_t i = 0; i < DevTable::CAP; i++) {
        if (!g_seen.slots[i].used) continue;
        const Dev& d = g_seen.slots[i].val;
      if (d.ent != id) continue;
      if (!best || d.t > best->t) best = &d;
      char mac[18]; macStr(d.mac, mac);
      if (!f) o += ',';
      f = false;
      o += "{\"mac\":\""; o += mac; o += "\",\"kind\":\""; o += AK[d.akind & 3];
      o += "\",\"r\":"; o += d.rssi; o += ",\"ago\":"; o += msSince(now, d.t) / 1000; o += '}';
      }
    }
    o += ']';
    if (best) {
      const Dev& d = *best;
      o += ",\"n\":"; jsonStr(o, d.name[0] ? d.name : d.model);
      { auto ei = g_ents.find(id); o += ",\"label\":"; jsonStr(o, ei != g_ents.end() ? ei->second.label : ""); }
      o += ",\"t\":"; jsonStr(o, typeName(d.type));
      o += ",\"v\":"; jsonStr(o, vendorLabel(d.cat, d.vkind, d.vcode));
      o += ",\"r\":"; o += d.rssi;
      o += ",\"rmin\":"; o += d.rmin; o += ",\"rmax\":"; o += d.rmax;
      o += ",\"pk\":"; o += d.pkts;
      o += ",\"age\":"; o += msSince(now, d.first) / 1000;
      o += ",\"f\":"; o += d.flags;
      if (d.txPwr != 127) { o += ",\"tx\":"; o += d.txPwr; }
      if (d.bat  <= 100)  { o += ",\"bat\":"; o += d.bat; }
      if (d.batL <= 100)  { o += ",\"batL\":"; o += d.batL; }
      if (d.batR <= 100)  { o += ",\"batR\":"; o += d.batR; }
      if (d.batC <= 100)  { o += ",\"batC\":"; o += d.batC; }
      if (d.pps10 > 0)    { o += ",\"pps10\":"; o += d.pps10; }
      if (d.model[0])     { o += ",\"model\":"; jsonStr(o, d.model); }
      if (d.state[0])     { o += ",\"state\":"; jsonStr(o, d.state); }
      if (d.hasCid) { char b[8]; snprintf(b, sizeof(b), "0x%04X", d.cid); o += ",\"cid\":\""; o += b; o += '"'; }
      if (d.appearance) { o += ",\"app\":"; o += d.appearance; }
      o += ",\"uu\":[";
      for (int i = 0; i < d.nU; i++) {
        char b[8]; snprintf(b, sizeof(b), "%04X", d.uuids[i]);
        const char* own = btUuidOwner(d.uuids[i]);
        if (i) o += ',';
        o += "{\"u\":\""; o += b; o += "\",\"o\":"; jsonStr(o, own ? own : ""); o += '}';
      }
      o += "],\"mfr\":\"";
      for (int i = 0; i < min<int>(d.mfrLen, 6); i++) { char b[4]; snprintf(b, sizeof(b), "%02X", d.mfr[i]); o += b; }
      if (d.mfrLen > 6) o += "..";
      o += '"';
    }
    xSemaphoreGive(g_lock);
  } else o += ']';
  o += '}';
}

// web mode: Bluetooth scans less often so Wi-Fi gets enough air
static bool s_bleLowDuty = false;
void bleLowDuty(bool low) {
  if (s_bleLowDuty == low) return;
  s_bleLowDuty = low;
  NimBLEScan* s = NimBLEDevice::getScan();
  bool was = g_bleActive;
  if (was) s->stop();
  s->setWindow(low ? 45 : 99);
  if (was && !s->start(0, false)) g_bleActive = false;
}

// for the tablet (SSE stream): compact, arrays instead of objects, up to 80 devices
// {"n":count,"m":addresses,"d":[[id,rssi,"type","vendor","name",age_s,addresses,"label",flags,bat,"info",txPwr],...]}
void bleStreamJson(String& o) {
  uint32_t now = millis();
  std::vector<std::pair<uint32_t, const Ent*>> v;
  v.reserve(g_ents.size());
  for (auto& kv : g_ents) v.push_back({ kv.first, &kv.second });
  std::sort(v.begin(), v.end(), [](const std::pair<uint32_t, const Ent*>& a, const std::pair<uint32_t, const Ent*>& b) { return a.second->rssiS > b.second->rssiS; });
  if (v.size() > 80) v.resize(80);
  o.reserve(48 + v.size() * 88);
  o = "{\"on\":"; o += g_bleActive ? 1 : 0;
  o += ",\"n\":"; o += g_lastCount; o += ",\"m\":"; o += g_lastRaw; o += ",\"d\":[";
  for (size_t i = 0; i < v.size(); i++) {
    const Ent* e = v[i].second;
    if (i) o += ',';
    char tag[30]; formatIntelTag(*e, tag, sizeof(tag));
    o += '['; o += v[i].first; o += ','; o += e->rssi; o += ',';   // "calm" value
    jsonStr(o, typeName(e->type)); o += ','; jsonStr(o, vendorLabel(e->cat, e->vkind, e->vcode)); o += ',';
    jsonStr(o, e->name[0] ? e->name : e->model); o += ','; o += msSince(now, e->first) / 1000; o += ','; o += e->nMacs; o += ',';
    jsonStr(o, e->label); o += ','; o += (int)e->flags; o += ','; o += (e->bat <= 100 ? (int)e->bat : -1); o += ',';
    jsonStr(o, tag); o += ','; o += (int)e->txPwr; o += ']';
  }
  o += "]}";
}

bool bleMatchMac(const uint8_t mac[6], uint32_t& outEntId) {
  bool found = false;
  uint32_t bestT = 0;
  if (g_seen.slots && xSemaphoreTake(g_lock, pdMS_TO_TICKS(15)) == pdTRUE) {
    for (size_t i = 0; i < DevTable::CAP; i++) {
      if (!g_seen.slots[i].used) continue;
      const Dev& d = g_seen.slots[i].val;
      if (memcmp(d.mac, mac, 6) == 0 && (!found || d.t >= bestT)) {
        outEntId = d.ent;
        bestT = d.t;
        found = true;
      }
    }
    xSemaphoreGive(g_lock);
  }
  return found;
}

void bleLocatorBoost(bool on) {
  NimBLEDevice::setPower(ESP_PWR_LVL_P9); // max +9 dBm RF gain/power
  NimBLEScan* s = NimBLEDevice::getScan();
  bool was = g_bleActive;
  if (was) s->stop();
  if (on) {
    // Passive scan in Locator mode: hears all advertisements down to -102 dBm
    // without transmitting SCAN_REQ bursts that block Channel 6 ESP-NOW reception!
    s_bleLowDuty = false;
    s->setActiveScan(false);
    s->setInterval(96);   // 60 ms cycle
    s->setWindow(38);     // 23.75 ms BLE / 36.25 ms Wi-Fi Ch 6 ESP-NOW
  } else {
    s_bleLowDuty = true;
    s->setActiveScan(true);
    s->setInterval(100);
    s->setWindow(45);
  }
  if (was && !s->start(0, false)) g_bleActive = false;
}

// For Locator 2x: iterates over ALL active physical entities in g_seen (down to -102 dBm,
// bypassing Settings > Range cutoff and 4 dB display deadband, with sub-dB precision).
void bleForEachEnt(BleEntCb cb, void* ctx) {
  labelsLoad();
  struct Agg {
    uint32_t t;
    float    rssiSum;
    float    weightSum;
    int8_t   peakRssi;
    int8_t   txPwr;
    uint8_t  cat, type, vkind, vscore;
    uint16_t vcode;
    char     name[20];
    char     label[21];
  };
  static std::map<uint32_t, Agg> locEnts;
  locEnts.clear();
  uint32_t now = millis();
  if (g_seen.slots && xSemaphoreTake(g_lock, pdMS_TO_TICKS(25)) == pdTRUE) {
    for (size_t i = 0; i < DevTable::CAP; i++) {
      if (!g_seen.slots[i].used) continue;
      const Dev& d = g_seen.slots[i].val;
      if (msSince(now, d.t) > 15000 || d.rssiS < -102) continue;
      Agg& a = locEnts[d.ent];
      if (a.t == 0) a.txPwr = 127;
      float ageS = msSince(now, d.t) / 1000.0f;
      float w = 1.0f / (1.0f + ageS * 0.5f);
      // True sub-decibel anti-multipath rssiF (no stale all-time rmax bias, no integer rounding!)
      a.rssiSum += d.rssiF * w;
      a.weightSum += w;
      if (a.t == 0 || d.rssi > a.peakRssi) a.peakRssi = d.rssi;
      if (d.t >= a.t) a.t = d.t;
      if (d.txPwr != 127) a.txPwr = d.txPwr;
      if (d.type != T_UNKNOWN) a.type = d.type;
      if (d.vscore > a.vscore) { a.cat = d.cat; a.vkind = d.vkind; a.vcode = d.vcode; a.vscore = d.vscore; }
      if (d.name[0] && !a.name[0]) memcpy(a.name, d.name, sizeof(a.name));
      else if (d.model[0] && !a.name[0]) strlcpy(a.name, d.model, sizeof(a.name));
      if (g_nLabels > 0 && !a.label[0]) { const char* l = labelFor(d.mac, d.behavHash, d.behavEntropy); if (l) strlcpy(a.label, l, sizeof(a.label)); }
    }
    xSemaphoreGive(g_lock);
  }
  for (const auto& kv : locEnts) {
    const Agg& a = kv.second;
    if (a.weightSum <= 0) continue;
    float rF = a.rssiSum / a.weightSum;
    cb(kv.first, rF, a.type, typeName(a.type), vendorLabel(a.cat, a.vkind, a.vcode), a.name, a.label, a.txPwr, ctx);
  }
}

void bleForEachIntel(BleIntelCb cb, void* ctx) {
  if (!cb) return;
  labelsLoad();
  struct IntelAgg {
    uint32_t t;
    float    rssiF;
    uint32_t sigHash;
    uint8_t  sigEnt;
    uint8_t  type;
    uint8_t  cat, vkind, vscore;
    uint16_t vcode;
    bool     labeled;
    char     hint[22];
  };
  static std::map<uint32_t, IntelAgg> ents;
  ents.clear();
  uint32_t now = millis();
  if (g_seen.slots && xSemaphoreTake(g_lock, pdMS_TO_TICKS(25)) == pdTRUE) {
    for (size_t i = 0; i < DevTable::CAP; i++) {
      if (!g_seen.slots[i].used) continue;
      const Dev& d = g_seen.slots[i].val;
      if (msSince(now, d.t) > 15000 || d.rssiS < -102) continue;
      IntelAgg& a = ents[d.ent];
      if (d.t >= a.t) { a.t = d.t; a.rssiF = d.rssiF; }
      if (d.type != T_UNKNOWN) a.type = d.type;
      if (d.vscore > a.vscore) { a.cat = d.cat; a.vkind = d.vkind; a.vcode = d.vcode; a.vscore = d.vscore; }
      if (d.behavEntropy >= BLE_BEHAV_ENTROPY_MIN && d.behavHash && d.behavEntropy >= a.sigEnt) {
        a.sigHash = d.behavHash;
        a.sigEnt = d.behavEntropy;
      }
      if (!a.labeled && g_nLabels > 0) {
        if (labelFor(d.mac, d.behavHash, d.behavEntropy) != nullptr) a.labeled = true;
      }
      if (!a.hint[0]) {
        if (d.model[0]) strlcpy(a.hint, d.model, sizeof(a.hint));
        else if (d.name[0]) strlcpy(a.hint, d.name, sizeof(a.hint));
      }
    }
    xSemaphoreGive(g_lock);
  }
  for (const auto& kv : ents) {
    const IntelAgg& a = kv.second;
    uint32_t sh = a.sigHash ? a.sigHash : kv.first;
    const char* h = a.hint[0] ? a.hint : vendorLabel(a.cat, a.vkind, a.vcode);
    if (!h || !h[0]) h = typeName(a.type);
    cb(kv.first, sh, (int8_t)lroundf(a.rssiF), a.type, a.labeled, h, ctx);
  }
}
