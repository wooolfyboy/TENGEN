// ============================================================
//  intel_fw.cpp — ESP32-S3 Firmware Bindings for Unified Intelligence Engine.
//  Allocates PlaceProfiles & RoomSnapshot in PSRAM, persists to LittleFS
//  (/intel/places.bin), feeds live BLE/Wi-Fi/Sub-GHz/Audio/OOK telemetry,
//  and serves /api/intel/* + SSE/USB "@E intel" + Black Box logging.
// ============================================================
#include "intel/intel.h"
#include "core/storage.h"
#include <LittleFS.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "core/psram.h"
#include "core/jsonutil.h"
#include "core/lang.h"
#include "core/timeutil.h"
#include "core/crumb.h"
#include "core/blackbox.h"
#include "core/menu.h"
#include "core/battery.h"
#include "core/radio_sched.h"
#include "core/event_bus.h"
#include "ble/ble.h"
#include "ble/devtypes.h"
#include "wifi/wifi.h"
#include "wifi/wifi_model.h"
#include "subghz/subghz.h"
#include "subghz/subghz_model.h"
#include "subghz/sensors.h"
#include "audio/audio_model.h"
#include "gallery/astro.h"
#include "web/web_internal.h"

static const char*    INTEL_PLACES_PATH   = "/intel/places.bin";
static const uint32_t INTEL_FLUSH_MS      = 300000UL;
static const int      INTEL_SNAP_BLE_MAX  = 64;
static const int      INTEL_SNAP_WIFI_MAX = 32;

static IntelEngine         s_eng;
static PlaceProfile*       s_places          = nullptr;
static RoomSnapshot*       s_snap            = nullptr;
static CoTravelCandidate*  s_cotravel        = nullptr;
static uint8_t*            s_ioBuf           = nullptr;
static IntelWifiAp*   s_lastWifi        = nullptr;
static int            s_lastWifiN       = 0;
static bool           s_ready           = false;
static bool           s_fsOk            = false;
static uint32_t       s_lastTickMs      = 0;
static uint32_t       s_lastFlushMs     = 0;
static uint32_t       s_prevSubEvents   = 0;
static uint32_t       s_prevOokPkts     = 0;
static uint32_t       s_lastLoggedAlId  = 0;

static void intelSaveNow() {
  if (!s_ready || !s_fsOk || !s_places || !s_ioBuf) return;
  if (!LittleFS.exists("/intel")) LittleFS.mkdir("/intel");
  size_t cap = intelPlacesBinarySize();
  size_t outLen = 0;
  if (!intelSerializePlaces(s_places, INTEL_MAX_PLACES, s_ioBuf, cap, outLen)) return;
  File f = LittleFS.open(INTEL_PLACES_PATH, "w");
  if (f) {
    f.write(s_ioBuf, outLen);
    f.close();
    s_eng.clearPlacesDirty();
    s_lastFlushMs = millis();
  }
}

static void intelLoadFromFs() {
  if (!s_fsOk || !s_places || !s_ioBuf) return;
  if (!LittleFS.exists(INTEL_PLACES_PATH)) return;
  File f = LittleFS.open(INTEL_PLACES_PATH, "r");
  if (!f) return;
  size_t cap = intelPlacesBinarySize();
  size_t n = f.read(s_ioBuf, cap);
  f.close();
  if (n > 0) {
    if (!intelDeserializePlaces(s_ioBuf, n, s_places, INTEL_MAX_PLACES)) {
      memset(s_places, 0, sizeof(PlaceProfile) * INTEL_MAX_PLACES);
    }
  }
}

static void logNewAlertsToBlackBox() {
  const IntelAlert* al = s_eng.alerts();
  int n = s_eng.alertCount();
  for (int i = 0; i < n; i++) {
    if (al[i].id <= s_lastLoggedAlId) continue;
    s_lastLoggedAlId = al[i].id;
    char msg[36];
    if (al[i].detail[0]) {
      snprintf(msg, sizeof(msg), "%s: %s", al[i].reasonKey, al[i].detail);
    } else {
      snprintf(msg, sizeof(msg), "%s", al[i].reasonKey);
    }
    bbLogEvent(BBE_INTEL_ALERT, al[i].sev, -127, (uint32_t)al[i].kind, msg);
    eventBus().publish(BusEvent{ EV_INTEL_ALERT, millis(), (int32_t)al[i].kind, (int32_t)al[i].sev, &al[i] });
  }
}

void intelBegin() {
  if (!s_places)   s_places   = psAlloc<PlaceProfile>(INTEL_MAX_PLACES);
  if (!s_snap)     s_snap     = psAlloc<RoomSnapshot>(1);
  if (!s_cotravel) s_cotravel = psAlloc<CoTravelCandidate>(COTRAVEL_MAX_CANDIDATES);
  if (!s_ioBuf)    s_ioBuf    = psAlloc<uint8_t>(intelPlacesBinarySize());
  if (!s_lastWifi) s_lastWifi = psAlloc<IntelWifiAp>(INTEL_SNAP_WIFI_MAX);
  if (!s_places || !s_snap) return;

  s_eng.init(s_places, INTEL_MAX_PLACES, s_snap, s_cotravel, COTRAVEL_MAX_CANDIDATES);
  s_fsOk = storageEnsureLittleFS();
  if (s_fsOk) intelLoadFromFs();

  s_prevSubEvents = g_events;
  s_prevOokPkts   = g_sensPackets;
  s_lastTickMs    = millis();
  s_lastFlushMs   = s_lastTickMs;
  s_ready         = true;
}

void intelFlush() {
  if (s_ready && s_eng.placesDirty()) intelSaveNow();
}

void intelFeedWifi(const IntelWifiAp* aps, int n) {
  if (!s_ready) return;
  if (s_lastWifi && aps && n > 0) {
    int c = n > INTEL_SNAP_WIFI_MAX ? INTEL_SNAP_WIFI_MAX : n;
    memcpy(s_lastWifi, aps, (size_t)c * sizeof(IntelWifiAp));
    s_lastWifiN = c;
  }
  uint32_t monoSec = millis() / 1000UL;
  uint32_t ts = astroTimeKnown() ? (uint32_t)astroUnixNow() : monoSec;
  uint8_t prevPlace = s_eng.activePlaceId();
  s_eng.feedWifi(aps, n, monoSec, ts);
  logNewAlertsToBlackBox();
  if (s_eng.activePlaceId() != prevPlace && s_eng.placesDirty()) {
    intelSaveNow();
  }
}

void intelFeedGps(float latDeg, float lonDeg) {
  if (!s_ready) return;
  s_eng.feedGps(latDeg, lonDeg, millis() / 1000UL);
}

struct IntelBleCollectCtx {
  IntelBleEmitter* out;
  int              count;
  int              cap;
  uint16_t         total;
  uint8_t          trackers;
};

static void intelBleCb(uint32_t entId, uint32_t sigHash, int8_t rssi, uint8_t rawType,
                       bool labeled, const char* hint, void* ctx) {
  IntelBleCollectCtx* c = (IntelBleCollectCtx*)ctx;
  c->total++;
  if (rawType == T_TRACKER) c->trackers++;
  if (c->out && c->count < c->cap) {
    IntelBleEmitter& em = c->out[c->count++];
    em.key = entId;
    em.rssi = rssi;
    em.type = rawType;
    em.labeled = labeled;
    em.sigHash = sigHash;
    strlcpy(em.name, hint ? hint : "", sizeof(em.name));
  }
}

void intelTick(uint32_t nowMs) {
  if (!s_ready) return;
  if (msSince(nowMs, s_lastTickMs) < 1000UL) return;
  s_lastTickMs = nowMs;

  IntelBleEmitter bleBuf[INTEL_SNAP_BLE_MAX];
  IntelBleCollectCtx bctx = { bleBuf, 0, INTEL_SNAP_BLE_MAX, 0, 0 };
  bool hasBle = bleRadioActive();
  if (hasBle) bleForEachIntel(intelBleCb, &bctx);

  bool hasSub = g_ccOk && radioHasGrant(R_SUBGHZ) && (g_gMode != G_SPECTRUM);
  uint32_t subBurstDelta = g_events - s_prevSubEvents;
  s_prevSubEvents = g_events;
  uint32_t ookDelta = g_sensPackets - s_prevOokPkts;
  s_prevOokPkts = g_sensPackets;

  bool tKnown = astroTimeKnown();
  int8_t lHour = -1;
  uint32_t ts = nowMs / 1000UL;
  if (tKnown) {
    double u = astroUnixNow();
    ts = (uint32_t)u;
    int64_t loc = (int64_t)u + (int64_t)astroTzOffset();
    int64_t h = (loc / 3600) % 24;
    if (h < 0) h += 24;
    lHour = (int8_t)h;
  }

  IntelSample s = {};
  s.monoSec = nowMs / 1000UL;
  s.ts = ts;
  s.timeKnown = tKnown;
  s.localHour = lHour;
  s.hasBle = hasBle;
  s.bleCount = bctx.total;
  s.bleTrackers = bctx.trackers;
  s.hasSub = hasSub;
  s.subFloorDbm = g_floor;
  s.subBurstsDelta = (uint16_t)(subBurstDelta > 65535UL ? 65535UL : subBurstDelta);
  s.ookDecodedDelta = ookDelta;
  s.hasAudio = g_micOk;
  s.audioDb = g_au.level;
  s.bleEmitters = hasBle ? bleBuf : nullptr;
  s.bleEmitterCount = hasBle ? bctx.count : 0;

  s_eng.step(s);
  logNewAlertsToBlackBox();

  if (s_eng.placesDirty() && msSince(nowMs, s_lastFlushMs) >= INTEL_FLUSH_MS) {
    intelSaveNow();
  }

  // Keep Intel's background BLE lease active outside Watch mode (yields on battery sleep)
  if (!bbWatchActive()) {
    radioLease(RC_INTEL, R_BLE, RP_BG, batUsb() ? 0 : 4000, 15000);
  } else if (radioSched().hasLease(RC_INTEL)) {
    radioRelease(RC_INTEL);
  }
}

uint32_t   intelGen()           { return s_ready ? s_eng.gen() : 0; }
uint8_t    intelActivePlaceId() { return s_ready ? s_eng.activePlaceId() : PLACE_UNKNOWN; }
IntelState intelCurrentState()  { return s_ready ? s_eng.state() : IS_CALM; }

void intelActivePlaceName(char* out, size_t n) {
  if (!out || !n) return;
  if (!s_ready) { strlcpy(out, L("Unknown", "Неизвестно"), n); return; }
  uint8_t pid = s_eng.activePlaceId();
  if (pid == PLACE_TRANSIT) { strlcpy(out, L("Transit", "В пути"), n); return; }
  if (pid == PLACE_UNKNOWN) { strlcpy(out, L("Unknown", "Неизвестно"), n); return; }
  const char* raw = s_eng.activePlaceName();
  if (strncmp(raw, "Place #", 7) == 0 && LANG_RU) {
    snprintf(out, n, "Место #%s", raw + 7);
  } else {
    strlcpy(out, raw, n);
  }
}

static const char* localizedReason(IntelAlertKind k) {
  switch (k) {
    case IA_SUBGHZ_JAMMING:   return L("Sub-GHz jamming", "Глушение 433 МГц");
    case IA_WIFI_EVIL_TWIN:   return L("Wi-Fi Evil Twin", "Двойник Wi-Fi");
    case IA_ROOM_DRIFT:       return L("New emitter in room", "Новый передатчик");
    case IA_COTRAVEL_TRACKER: return L("Co-travel tracker", "Трекер следования");
    case IA_UNUSUAL_ACTIVITY: return L("Unusual activity", "Аномалия в эфире");
    default:                  return L("Calm", "Спокойно");
  }
}

bool intelTopAlertText(char* out, size_t n, uint8_t& sevOut) {
  if (!out || !n) return false;
  out[0] = 0;
  sevOut = 0;
  if (!s_ready || s_eng.alertCount() == 0) return false;

  const IntelAlert* al = s_eng.alerts();
  int best = 0;
  for (int i = 1; i < s_eng.alertCount(); i++) {
    if (al[i].sev > al[best].sev ||
        (al[i].sev == al[best].sev && al[i].id > al[best].id)) {
      best = i;
    }
  }
  sevOut = al[best].sev;
  if (al[best].detail[0]) {
    snprintf(out, n, "%s · %s", localizedReason(al[best].kind), al[best].detail);
  } else {
    strlcpy(out, localizedReason(al[best].kind), n);
  }
  return true;
}

void intelStateJson(String& o) {
  o.reserve(512);
  if (!s_ready) {
    o = "{\"v\":2,\"placeId\":0,\"placeName\":\"Unknown\",\"placeKind\":\"unknown\",\"confidence\":0,\"state\":\"calm\",\"activity\":0,\"zScores\":{\"ble\":0,\"subFloor\":0,\"subBursts\":0,\"audio\":0,\"combo\":0},\"snapActive\":false,\"alerts\":[]}";
    return;
  }
  uint8_t pid = s_eng.activePlaceId();
  const char* pKind = pid == PLACE_TRANSIT ? "transit" : (pid == PLACE_UNKNOWN ? "unknown" : "learned");
  const IntelZScores& z = s_eng.zScores();

  o = "{\"v\":2,\"placeId\":"; o += pid;
  o += ",\"placeName\":"; jsonStr(o, s_eng.activePlaceName());
  o += ",\"placeKind\":\""; o += pKind;
  o += "\",\"confidence\":"; o += String(s_eng.confidence(), 2);
  o += ",\"state\":\""; o += intelStateName(s_eng.state());
  o += "\",\"activity\":"; o += String(s_eng.activity(), 3);
  o += ",\"zScores\":{\"ble\":"; o += String(z.ble, 2);
  o += ",\"subFloor\":"; o += String(z.subFloor, 2);
  o += ",\"subBursts\":"; o += String(z.subBursts, 2);
  o += ",\"audio\":"; o += String(z.audioDb, 2);
  o += ",\"combo\":"; o += String(z.comboZ, 2);
  o += "},\"snapActive\":"; o += s_eng.snapshotActive() ? "true" : "false";
  o += ",\"cotravel\":{\"epochs\":"; o += (unsigned long)s_eng.coTravelEpochs();
  o += ",\"cand\":"; o += s_eng.coTravelCandidates();
  o += "},\"alerts\":[";
  const IntelAlert* al = s_eng.alerts();
  int n = s_eng.alertCount();
  for (int i = 0; i < n; i++) {
    if (i) o += ',';
    o += "{\"id\":"; o += al[i].id;
    o += ",\"kind\":\""; o += intelAlertKindName(al[i].kind);
    o += "\",\"sev\":"; o += al[i].sev;
    o += ",\"reasonKey\":"; jsonStr(o, al[i].reasonKey);
    o += ",\"meta\":"; o += al[i].meta;
    o += ",\"detail\":"; jsonStr(o, al[i].detail);
    o += ",\"ts\":"; o += al[i].ts;
    o += '}';
  }
  o += "]}";
}

void intelPlacesJson(String& o) {
  o.reserve(512);
  o = "{\"ok\":true,\"active\":"; o += intelActivePlaceId();
  o += ",\"places\":[";
  if (s_ready && s_places) {
    bool first = true;
    for (int i = 0; i < INTEL_MAX_PLACES; i++) {
      const PlaceProfile& p = s_places[i];
      if (!p.used) continue;
      if (!first) o += ',';
      first = false;
      o += "{\"id\":"; o += p.id;
      o += ",\"name\":"; jsonStr(o, p.name);
      o += ",\"renamed\":"; o += p.renamed ? "true" : "false";
      o += ",\"aps\":"; o += p.bssidCount;
      o += ",\"ssids\":"; o += p.ssidCount;
      o += ",\"seen\":"; o += p.lastSeenTs;
      o += '}';
    }
  }
  o += "]}";
}

bool intelRenamePlace(uint8_t id, const char* name, String& o) {
  if (!s_ready || !s_eng.renamePlace(id, name)) {
    o = "{\"ok\":false,\"err\":\"place not found or invalid name\"}";
    return false;
  }
  intelSaveNow();
  o = "{\"ok\":true,\"id\":"; o += id;
  o += ",\"name\":"; jsonStr(o, s_eng.activePlaceId() == id ? s_eng.activePlaceName() : name);
  o += '}';
  return true;
}

void intelTriggerSnapshot(bool clear, String& o) {
  if (!s_ready) {
    o = "{\"ok\":false,\"err\":\"intel not ready\"}";
    return;
  }
  if (clear) {
    s_eng.clearSnapshot();
    o = "{\"ok\":true,\"active\":false}";
    return;
  }
  IntelBleEmitter bleBuf[INTEL_SNAP_BLE_MAX];
  IntelBleCollectCtx bctx = { bleBuf, 0, INTEL_SNAP_BLE_MAX, 0, 0 };
  if (bleRadioActive()) bleForEachIntel(intelBleCb, &bctx);
  uint32_t ts = astroTimeKnown() ? (uint32_t)astroUnixNow() : (millis() / 1000UL);
  s_eng.takeSnapshot(ts, bleBuf, bctx.count, s_lastWifi, s_lastWifiN);
  o = "{\"ok\":true,\"active\":true,\"ble\":"; o += (int)s_snap->bleCount;
  o += ",\"wifi\":"; o += (int)s_snap->wifiCount;
  o += ",\"placeId\":"; o += (int)s_snap->placeId;
  o += '}';
}
