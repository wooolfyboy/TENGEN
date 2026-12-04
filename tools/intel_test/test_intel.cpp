// ============================================================
//  test_intel.cpp — Deterministic Host C++ Test Suite for
//  Unified C++ Intelligence Engine (src/intel/) & BLE Behavioral Identity.
//  Zero Arduino dependencies.
// ============================================================
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "intel/place_profile.h"
#include "intel/intel.h"
#include "ble/devtypes.h"
#include "core/bb_util.h"

#define CHECK(cond) do { \
  if (!(cond)) { \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    exit(1); \
  } \
} while (0)

static IntelWifiAp makeAp(const uint8_t b[6], const char* ssid, int8_t rssi, uint8_t enc, bool hotspot = false) {
  IntelWifiAp a = {};
  memcpy(a.bssid, b, 6);
  if (ssid) snprintf(a.ssid, sizeof(a.ssid), "%s", ssid);
  a.rssi = rssi;
  a.enc = enc;
  a.hotspot = hotspot;
  return a;
}

static void feedHomeWifi(IntelEngine& eng, uint32_t monoSec, uint32_t ts) {
  const uint8_t b1[6] = { 0xA4, 0x2B, 0x8C, 0x11, 0x22, 0x01 };
  const uint8_t b2[6] = { 0xA4, 0x2B, 0x8C, 0x11, 0x22, 0x02 };
  const uint8_t b3[6] = { 0xE8, 0x94, 0xF6, 0x33, 0x44, 0x03 };
  const uint8_t bRand[6] = { 0x02, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE }; // locally-administered random MAC (must be ignored)
  const uint8_t bHot[6]  = { 0x50, 0x11, 0x22, 0x33, 0x44, 0x55 }; // hotspot (must be ignored)
  IntelWifiAp aps[5] = {
    makeAp(b1, "HomeNet", -45, 3),
    makeAp(b2, "Neighbor5G_24", -62, 3),
    makeAp(b3, "CafeWifi", -74, 3),
    makeAp(bRand, "Pixel_Rand", -40, 3),
    makeAp(bHot, "iPhone_Hotspot", -35, 3, true),
  };
  eng.feedWifi(aps, 5, monoSec, ts);
}

static void feedOfficeWifi(IntelEngine& eng, uint32_t monoSec, uint32_t ts) {
  const uint8_t o1[6] = { 0x10, 0x20, 0x30, 0x40, 0x50, 0x01 };
  const uint8_t o2[6] = { 0x10, 0x20, 0x30, 0x40, 0x50, 0x02 };
  const uint8_t o3[6] = { 0x10, 0x20, 0x30, 0x40, 0x50, 0x03 };
  IntelWifiAp aps[3] = {
    makeAp(o1, "OfficeCorp", -48, 4),
    makeAp(o2, "OfficeGuest", -56, 3),
    makeAp(o3, "PrinterNet", -68, 3),
  };
  eng.feedWifi(aps, 3, monoSec, ts);
}

static void testHomeNightQuietAndUnusual() {
  PlaceProfile places[INTEL_MAX_PLACES] = {};
  RoomSnapshot snap = {};
  IntelEngine eng;
  eng.init(places, INTEL_MAX_PLACES, &snap);

  // Auto-learn Home over 65 s
  for (uint32_t t = 0; t <= 65; t += 5) {
    feedHomeWifi(eng, t, 1700000000u + t);
  }
  CHECK(eng.activePlaceId() == 1);
  CHECK(places[0].used && places[0].bssidCount == 3); // random MAC + hotspot excluded!
  CHECK(eng.renamePlace(1, "Home"));
  CHECK(strcmp(eng.activePlaceName(), "Home") == 0);

  // Warm up hour 2 (02:00) and hour 14 (14:00) with 20 quiet samples
  for (uint32_t i = 0; i < 20; i++) {
    IntelSample s = {};
    s.monoSec = 70 + i * 2;
    s.ts = 1700000070u + i * 2;
    s.timeKnown = true;
    s.localHour = 2;
    s.hasBle = true; s.bleCount = (uint16_t)(2 + (i % 2));
    s.hasSub = true; s.subFloorDbm = -102.0f + (float)(i % 2);
    s.hasAudio = true; s.audioDb = -72.0f + (float)(i % 2);
    eng.step(s);
    CHECK(eng.alertCount() == 0);
  }
  for (uint32_t i = 0; i < 20; i++) {
    IntelSample s = {};
    s.monoSec = 110 + i;
    s.ts = 1700000110u + i;
    s.timeKnown = true;
    s.localHour = 14;
    s.hasBle = true; s.bleCount = (uint16_t)(2 + (i % 2));
    s.hasSub = true; s.subFloorDbm = -102.0f + (float)(i % 2);
    s.hasAudio = true; s.audioDb = -72.0f + (float)(i % 2);
    eng.step(s);
    CHECK(eng.alertCount() == 0);
  }
  CHECK(eng.state() == IS_CALM);

  // Daytime spike at 14:00 must NOT trigger IA_UNUSUAL_ACTIVITY (only quiet hours)
  for (uint32_t dt = 0; dt <= 7; dt++) {
    IntelSample s = {};
    s.monoSec = 140 + dt;
    s.ts = 1700000140u + dt;
    s.timeKnown = true;
    s.localHour = 14;
    s.hasBle = true; s.bleCount = 14;
    s.hasSub = true; s.subFloorDbm = -95.0f; s.subBurstsDelta = 4;
    s.hasAudio = true; s.audioDb = -44.0f;
    eng.step(s);
    for (int i = 0; i < eng.alertCount(); i++) {
      CHECK(eng.alerts()[i].kind != IA_UNUSUAL_ACTIVITY);
    }
  }

  // Inject multi-modal night spike at 02:00 for 7 s -> IA_UNUSUAL_ACTIVITY
  for (uint32_t dt = 0; dt <= 7; dt++) {
    IntelSample s = {};
    s.monoSec = 160 + dt;
    s.ts = 1700000160u + dt;
    s.timeKnown = true;
    s.localHour = 2;
    s.hasBle = true; s.bleCount = 14;
    s.hasSub = true; s.subFloorDbm = -95.0f; s.subBurstsDelta = 4;
    s.hasAudio = true; s.audioDb = -44.0f;
    eng.step(s);
  }
  CHECK(eng.zScores().comboZ > 3.0f);
  CHECK(eng.alertCount() >= 1);
  bool foundUnusual = false;
  for (int i = 0; i < eng.alertCount(); i++) {
    if (eng.alerts()[i].kind == IA_UNUSUAL_ACTIVITY) foundUnusual = true;
  }
  CHECK(foundUnusual);
  CHECK(eng.state() == IS_ALERT || eng.state() == IS_WARN);
  printf("OK   home night quiet + unusual activity (comboZ=%.2f)\n", eng.zScores().comboZ);
}

static void testSubGhzJammingVsValidOok() {
  PlaceProfile places[INTEL_MAX_PLACES] = {};
  RoomSnapshot snap = {};
  IntelEngine eng;
  eng.init(places, INTEL_MAX_PLACES, &snap);

  for (uint32_t t = 0; t <= 65; t += 5) feedHomeWifi(eng, t, 1000 + t);
  CHECK(eng.activePlaceId() == 1);

  // Build baseline at -102 dBm
  for (uint32_t i = 0; i < 12; i++) {
    IntelSample s = {};
    s.monoSec = 70 + i;
    s.ts = 1070 + i;
    s.timeKnown = true;
    s.localHour = 14;
    s.hasSub = true; s.subFloorDbm = -102.0f; s.subBurstsDelta = 0; s.ookDecodedDelta = 0;
    eng.step(s);
  }
  CHECK(eng.alertCount() == 0);

  // High noise floor WITH decoded OOK packets -> NOT jamming
  for (uint32_t i = 0; i < 8; i++) {
    IntelSample s = {};
    s.monoSec = 90 + i;
    s.ts = 1090 + i;
    s.timeKnown = true;
    s.localHour = 14;
    s.hasSub = true; s.subFloorDbm = -76.0f; s.subBurstsDelta = 1; s.ookDecodedDelta = 1;
    eng.step(s);
  }
  CHECK(eng.alertCount() == 0);

  // Sustained +26 dB noise floor WITHOUT decoded OOK for 7 s -> IA_SUBGHZ_JAMMING
  for (uint32_t i = 0; i <= 7; i++) {
    IntelSample s = {};
    s.monoSec = 100 + i;
    s.ts = 1100 + i;
    s.timeKnown = true;
    s.localHour = 14;
    s.hasSub = true; s.subFloorDbm = -76.0f; s.subBurstsDelta = 0; s.ookDecodedDelta = 0;
    eng.step(s);
  }
  CHECK(eng.alertCount() == 1);
  CHECK(eng.alerts()[0].kind == IA_SUBGHZ_JAMMING);
  CHECK(eng.alerts()[0].sev == 2);
  CHECK(eng.state() == IS_ALERT);
  printf("OK   sub-ghz jamming vs legitimate OOK\n");
}

static void testWifiEvilTwin() {
  PlaceProfile places[INTEL_MAX_PLACES] = {};
  RoomSnapshot snap = {};
  IntelEngine eng;
  eng.init(places, INTEL_MAX_PLACES, &snap);

  for (uint32_t t = 0; t <= 65; t += 5) feedHomeWifi(eng, t, 2000 + t);
  CHECK(eng.activePlaceId() == 1);
  CHECK(eng.alertCount() == 0);

  // Rogue AP claiming "HomeNet" with new BSSID and downgraded security (open = 0)
  const uint8_t b1[6]    = { 0xA4, 0x2B, 0x8C, 0x11, 0x22, 0x01 };
  const uint8_t b2[6]    = { 0xA4, 0x2B, 0x8C, 0x11, 0x22, 0x02 };
  const uint8_t rogue[6] = { 0xDE, 0xAD, 0xBE, 0xEF, 0x00, 0x01 };
  IntelWifiAp aps[3] = {
    makeAp(b1, "HomeNet", -50, 3),
    makeAp(b2, "Neighbor5G_24", -64, 3),
    makeAp(rogue, "HomeNet", -38, 0),
  };
  eng.feedWifi(aps, 3, 70, 2070);
  CHECK(eng.alertCount() == 1);
  CHECK(eng.alerts()[0].kind == IA_WIFI_EVIL_TWIN);
  CHECK(eng.alerts()[0].sev == 2);
  CHECK(eng.alerts()[0].meta == 1);
  CHECK(strcmp(eng.alerts()[0].detail, "HomeNet") == 0);
  printf("OK   wifi evil twin detection\n");
}

static void testPlaceTransitionHysteresisAndTransit() {
  PlaceProfile places[INTEL_MAX_PLACES] = {};
  RoomSnapshot snap = {};
  IntelEngine eng;
  eng.init(places, INTEL_MAX_PLACES, &snap);

  // Seed Home (1) and Office (2)
  places[0].id = 1; places[0].used = true; places[0].bssidCount = 3;
  snprintf(places[0].name, sizeof(places[0].name), "Home");
  places[0].bssids[0] = 0xA42B8C112201ULL;
  places[0].bssids[1] = 0xA42B8C112202ULL;
  places[0].bssids[2] = 0xE894F6334403ULL;

  places[1].id = 2; places[1].used = true; places[1].bssidCount = 3;
  snprintf(places[1].name, sizeof(places[1].name), "Office");
  places[1].bssids[0] = 0x102030405001ULL;
  places[1].bssids[1] = 0x102030405002ULL;
  places[1].bssids[2] = 0x102030405003ULL;

  // Enter Home (30 s hysteresis from PLACE_UNKNOWN -> 1)
  for (uint32_t t = 0; t <= 32; t += 5) feedHomeWifi(eng, t, 3000 + t);
  CHECK(eng.activePlaceId() == 1);

  // Brief 15 s Office glimpse -> MUST stay Home
  for (uint32_t t = 40; t <= 55; t += 5) feedOfficeWifi(eng, t, 3000 + t);
  CHECK(eng.activePlaceId() == 1);

  // Back to Home, then sustained 35 s Office -> switches to Office
  feedHomeWifi(eng, 60, 3060);
  for (uint32_t t = 65; t <= 100; t += 5) feedOfficeWifi(eng, t, 3000 + t);
  CHECK(eng.activePlaceId() == 2);
  CHECK(eng.confidence() >= 0.40f);

  // Rapidly changing unknown BSSIDs -> PLACE_TRANSIT
  for (uint32_t step = 0; step < 12; step++) {
    uint32_t t = 110 + step * 10;
    uint8_t m1[6] = { 0x20, 0x00, 0x00, 0x00, (uint8_t)step, 0x01 };
    uint8_t m2[6] = { 0x20, 0x00, 0x00, 0x00, (uint8_t)step, 0x02 };
    uint8_t m3[6] = { 0x20, 0x00, 0x00, 0x00, (uint8_t)step, 0x03 };
    IntelWifiAp aps[3] = {
      makeAp(m1, "BusAP1", -65, 3),
      makeAp(m2, "BusAP2", -70, 3),
      makeAp(m3, "TramAP", -75, 3),
    };
    eng.feedWifi(aps, 3, t, 3000 + t);
  }
  CHECK(eng.activePlaceId() == PLACE_TRANSIT);
  CHECK(strcmp(eng.activePlaceName(), "Transit") == 0);
  printf("OK   place transition hysteresis + transit detection\n");
}

static void testRoomSnapshotDrift() {
  PlaceProfile places[INTEL_MAX_PLACES] = {};
  RoomSnapshot snap = {};
  IntelEngine eng;
  eng.init(places, INTEL_MAX_PLACES, &snap);

  for (uint32_t t = 0; t <= 65; t += 5) feedHomeWifi(eng, t, 4000 + t);
  CHECK(eng.activePlaceId() == 1);

  IntelBleEmitter baseBle[2] = {
    { 101, -60, 1, true, 0, "" },
    { 102, -70, 3, false, 0, "" },
  };
  eng.takeSnapshot(4070, baseBle, 2, nullptr, 0);
  CHECK(eng.snapshotActive());

  // Existing emitters -> 0 drift
  for (uint32_t t = 72; t <= 95; t += 5) {
    IntelSample s = {};
    s.monoSec = t; s.ts = 4000 + t;
    s.hasBle = true; s.bleCount = 2;
    s.bleEmitters = baseBle; s.bleEmitterCount = 2;
    eng.step(s);
    CHECK(eng.alertCount() == 0);
  }

  // New strong unknown emitter persists >= 20 s -> IA_ROOM_DRIFT
  IntelBleEmitter withNew[3] = {
    { 101, -60, 1, true, 0, "" },
    { 102, -70, 3, false, 0, "" },
    { 999, -58, 0, false, 0, "" },
  };
  for (uint32_t t = 100; t <= 125; t += 5) {
    IntelSample s = {};
    s.monoSec = t; s.ts = 4000 + t;
    s.hasBle = true; s.bleCount = 3;
    s.bleEmitters = withNew; s.bleEmitterCount = 3;
    eng.step(s);
  }
  CHECK(eng.alertCount() == 1);
  CHECK(eng.alerts()[0].kind == IA_ROOM_DRIFT);
  printf("OK   room snapshot drift detection\n");
}

static void testPlacesBinaryRoundTrip() {
  PlaceProfile src[INTEL_MAX_PLACES] = {};
  src[0].id = 1; src[0].used = true; src[0].renamed = true;
  src[0].bssidCount = 2;
  snprintf(src[0].name, sizeof(src[0].name), "Дома");
  src[0].bssids[0] = 0x112233445566ULL;
  src[0].bssids[1] = 0xAABBCCDDEEFFULL;
  src[0].hours[3].n = 25;
  src[0].hours[3].meanBle = 4.5f;
  src[0].hours[3].meanSubFloor = -101.2f;

  uint8_t buf[sizeof(PlaceProfile) * INTEL_MAX_PLACES + 64] = {};
  size_t outLen = 0;
  CHECK(intelSerializePlaces(src, INTEL_MAX_PLACES, buf, sizeof(buf), outLen));
  CHECK(outLen > 0 && outLen <= intelPlacesBinarySize());

  PlaceProfile dst[INTEL_MAX_PLACES] = {};
  CHECK(intelDeserializePlaces(buf, outLen, dst, INTEL_MAX_PLACES));
  CHECK(dst[0].used && dst[0].renamed);
  CHECK(strcmp(dst[0].name, "Дома") == 0);
  CHECK(dst[0].bssids[0] == 0x112233445566ULL);
  CHECK(fabsf(dst[0].hours[3].meanBle - 4.5f) < 0.001f);
  CHECK(fabsf(dst[0].hours[3].meanSubFloor + 101.2f) < 0.001f);

  // Corrupt 1 payload byte -> CRC must reject
  buf[outLen - 5] ^= 0x55;
  PlaceProfile bad[INTEL_MAX_PLACES] = {};
  CHECK(!intelDeserializePlaces(buf, outLen, bad, INTEL_MAX_PLACES));
  printf("OK   binary serialization + CRC32 verification\n");
}

static void testBehavioralBleSignature() {
  // AirPods Pro 2 Apple Continuity packet (0x004C, msg 0x07, model 0x1420)
  // Two packets with different battery/lid bytes -> same structural behavioral hash
  const uint8_t pktA[] = { 12, 0xFF, 0x4C, 0x00, 0x07, 0x09, 0x00, 0x14, 0x20, 0x22, 0x88, 0x09, 0x08 };
  const uint8_t pktB[] = { 12, 0xFF, 0x4C, 0x00, 0x07, 0x09, 0x00, 0x14, 0x20, 0x20, 0x77, 0x05, 0x00 };
  AdvInfo a = {}, b = {};
  parseAdv(pktA, sizeof(pktA), a);
  parseAdv(pktB, sizeof(pktB), b);
  BleBehavSig sa = bleBehavioralSig(a, 100);
  BleBehavSig sb = bleBehavioralSig(b, 110);
  CHECK(sa.hash != 0 && sa.hash == sb.hash);
  CHECK(sa.entropyBits >= 24);

  // FastPair + Name -> high entropy
  const uint8_t fp[] = { 6, 0x16, 0x2C, 0xFE, 0x82, 0x1F, 0x66, 7, 0x09, 'W', 'H', '-', 'X', 'M', '5' };
  AdvInfo af = {};
  parseAdv(fp, sizeof(fp), af);
  BleBehavSig sf = bleBehavioralSig(af, 200);
  CHECK(sf.entropyBits >= 24);

  // Low-entropy bare unknown packet -> < 24 bits
  const uint8_t low[] = { 4, 0xFF, 0x4C, 0x00, 0x10 };
  AdvInfo al = {};
  parseAdv(low, sizeof(low), al);
  BleBehavSig sl = bleBehavioralSig(al, 0);
  CHECK(sl.entropyBits < 24);
  printf("OK   behavioral BLE RPA-resilient signature (ent=%u/%u vs low=%u)\n",
         (unsigned)sa.entropyBits, (unsigned)sf.entropyBits, (unsigned)sl.entropyBits);
}

static IntelBleEmitter makeBle(uint32_t key, int8_t rssi, uint8_t type, bool labeled, uint32_t sigHash, const char* name) {
  IntelBleEmitter e = {};
  e.key = key;
  e.rssi = rssi;
  e.type = type;
  e.labeled = labeled;
  e.sigHash = sigHash;
  if (name) snprintf(e.name, sizeof(e.name), "%s", name);
  return e;
}

static void feedWifiEpochTag(IntelEngine& eng, uint8_t tag, uint32_t monoSec, uint32_t ts) {
  const uint8_t a[6] = { 0x40, 0x10, 0x20, 0x30, tag, 0x01 };
  const uint8_t b[6] = { 0x40, 0x10, 0x20, 0x30, tag, 0x02 };
  const uint8_t c[6] = { 0x40, 0x10, 0x20, 0x30, tag, 0x03 };
  IntelWifiAp aps[3] = {
    makeAp(a, "AP_A", -55, 3),
    makeAp(b, "AP_B", -62, 3),
    makeAp(c, "AP_C", -68, 3),
  };
  eng.feedWifi(aps, 3, monoSec, ts);
}

static void testCoTravelMetroCrowdZeroAlerts() {
  PlaceProfile places[INTEL_MAX_PLACES] = {};
  RoomSnapshot snap = {};
  CoTravelCandidate ct[COTRAVEL_MAX_CANDIDATES] = {};
  IntelEngine eng;
  eng.init(places, INTEL_MAX_PLACES, &snap, ct, COTRAVEL_MAX_CANDIDATES);

  // Case A: Stationary crowd (1 Wi-Fi env) with 8 unknown trackers for 25 min -> 0 alerts
  feedWifiEpochTag(eng, 1, 0, 5000);
  IntelBleEmitter crowd[8];
  for (int i = 0; i < 8; i++) {
    crowd[i] = makeBle((uint32_t)(10 + i), -58, T_TRACKER, false, (uint32_t)(0xA100u + i), "AirTag");
  }
  for (uint32_t t = 0; t <= 1500; t += 15) {
    IntelSample s = {};
    s.monoSec = t; s.ts = 5000 + t;
    s.hasBle = true; s.bleCount = 8; s.bleTrackers = 8;
    s.bleEmitters = crowd; s.bleEmitterCount = 8;
    eng.step(s);
    for (int i = 0; i < eng.alertCount(); i++) {
      CHECK(eng.alerts()[i].kind != IA_COTRAVEL_TRACKER);
    }
  }
  CHECK(eng.state() != IS_ALERT);

  // Case B: 3 Wi-Fi envs, but only 6 minutes (< 900 s) -> 0 alerts
  eng.resetRuntime();
  IntelBleEmitter trk = makeBle(50, -60, T_TRACKER, false, 0xBEEF0001u, "SmartTag");
  for (uint32_t t = 0; t <= 360; t += 15) {
    if (t == 0) feedWifiEpochTag(eng, 11, t, 6000 + t);
    if (t == 120) feedWifiEpochTag(eng, 12, t, 6000 + t);
    if (t == 240) feedWifiEpochTag(eng, 13, t, 6000 + t);
    IntelSample s = {};
    s.monoSec = t; s.ts = 6000 + t;
    s.hasBle = true; s.bleCount = 1; s.bleTrackers = 1;
    s.bleEmitters = &trk; s.bleEmitterCount = 1;
    eng.step(s);
    CHECK(eng.alertCount() == 0);
  }

  // Case C: 20 min across 3 envs, but low presence (20% < 45%) -> 0 alerts
  // Plus user's own labeled tracker across 4 envs -> 0 alerts
  eng.resetRuntime();
  IntelBleEmitter own = makeBle(51, -55, T_TRACKER, true, 0x0FF1CE01u, "MyKeys");
  for (uint32_t step = 0; step <= 80; step++) {
    uint32_t t = step * 15; // up to 1200 s
    if (step == 0)  feedWifiEpochTag(eng, 21, t, 7000 + t);
    if (step == 25) feedWifiEpochTag(eng, 22, t, 7000 + t);
    if (step == 50) feedWifiEpochTag(eng, 23, t, 7000 + t);
    if (step == 70) feedWifiEpochTag(eng, 24, t, 7000 + t);
    IntelBleEmitter list[2];
    int cnt = 0;
    list[cnt++] = own; // always present, labeled
    if (step % 5 == 0) list[cnt++] = trk; // only 20% presence
    IntelSample s = {};
    s.monoSec = t; s.ts = 7000 + t;
    s.hasBle = true; s.bleCount = (uint16_t)cnt; s.bleTrackers = (uint8_t)cnt;
    s.bleEmitters = list; s.bleEmitterCount = cnt;
    eng.step(s);
    CHECK(eng.alertCount() == 0);
  }
  printf("OK   co-travel metro crowd / short hop / low presence / own tag = 0 alerts\n");
}

static void testCoTravelStalkerAcross3WifiEnvs() {
  PlaceProfile places[INTEL_MAX_PLACES] = {};
  RoomSnapshot snap = {};
  CoTravelCandidate ct[COTRAVEL_MAX_CANDIDATES] = {};
  IntelEngine eng;
  eng.init(places, INTEL_MAX_PLACES, &snap, ct, COTRAVEL_MAX_CANDIDATES);

  // Synthetic tracker following user across 3 Wi-Fi environments over 20 min (1200 s)
  IntelBleEmitter stalker = makeBle(77, -62, T_TRACKER, false, 0x5A17A901u, "AirTag");
  IntelBleEmitter passer  = makeBle(88, -70, T_PHONE,   false, 0x11223344u, "Phone");

  int ctAlertsBefore900 = 0;
  for (uint32_t t = 0; t <= 1200; t += 15) {
    if (t == 0)   feedWifiEpochTag(eng, 31, t, 8000 + t);
    if (t == 405) feedWifiEpochTag(eng, 32, t, 8000 + t);
    if (t == 810) feedWifiEpochTag(eng, 33, t, 8000 + t);

    IntelBleEmitter obs[2];
    int cnt = 0;
    if ((t / 15) % 6 != 0) obs[cnt++] = stalker; // ~83% presence across all 3 envs
    if (t < 200) obs[cnt++] = passer;            // bystander disappears early

    IntelSample s = {};
    s.monoSec = t; s.ts = 8000 + t;
    s.hasBle = true; s.bleCount = (uint16_t)cnt; s.bleTrackers = (obs[0].type == T_TRACKER ? 1 : 0);
    s.bleEmitters = obs; s.bleEmitterCount = cnt;
    eng.step(s);

    if (t < 900) {
      for (int i = 0; i < eng.alertCount(); i++) {
        if (eng.alerts()[i].kind == IA_COTRAVEL_TRACKER) ctAlertsBefore900++;
      }
    }
  }
  CHECK(ctAlertsBefore900 == 0);
  CHECK(eng.coTravelEpochs() == 3);

  int foundCt = 0;
  const IntelAlert* ctAl = nullptr;
  for (int i = 0; i < eng.alertCount(); i++) {
    if (eng.alerts()[i].kind == IA_COTRAVEL_TRACKER) {
      foundCt++;
      ctAl = &eng.alerts()[i];
    }
  }
  CHECK(foundCt == 1 && ctAl != nullptr);
  CHECK(ctAl->sev == 2);
  CHECK(ctAl->meta == 3);
  CHECK(eng.state() == IS_ALERT);
  CHECK(strstr(ctAl->detail, "AirTag") != nullptr);
  CHECK(strstr(ctAl->detail, "3 loc") != nullptr);
  printf("OK   co-travel stalker across 3 Wi-Fi envs -> alert (%s)\n", ctAl->detail);
}

static void testCoTravelGpsDisplacementEpochs() {
  PlaceProfile places[INTEL_MAX_PLACES] = {};
  RoomSnapshot snap = {};
  CoTravelCandidate ct[COTRAVEL_MAX_CANDIDATES] = {};
  IntelEngine eng;
  eng.init(places, INTEL_MAX_PLACES, &snap, ct, COTRAVEL_MAX_CANDIDATES);

  // Zero Wi-Fi scans; GPS moves > 250 m twice (3 epochs total) over 16 min (960 s)
  IntelBleEmitter stalker = makeBle(91, -64, T_TRACKER, false, 0xCAFE1234u, "Tile");
  for (uint32_t t = 0; t <= 960; t += 15) {
    if (t == 0)   eng.feedGps(55.7512f, 37.6184f, t); // Epoch 1 (Moscow center)
    if (t == 150) eng.feedGps(55.7517f, 37.6189f, t); // ~64 m jitter -> MUST stay Epoch 1
    if (t == 360) eng.feedGps(55.7545f, 37.6184f, t); // ~367 m north -> Epoch 2
    if (t == 720) eng.feedGps(55.7580f, 37.6184f, t); // ~389 m north -> Epoch 3

    IntelSample s = {};
    s.monoSec = t; s.ts = 9000 + t;
    s.hasBle = true; s.bleCount = 1; s.bleTrackers = 1;
    s.bleEmitters = &stalker; s.bleEmitterCount = 1;
    eng.step(s);
  }
  CHECK(eng.coTravelEpochs() == 3);
  int foundCt = 0;
  for (int i = 0; i < eng.alertCount(); i++) {
    if (eng.alerts()[i].kind == IA_COTRAVEL_TRACKER && eng.alerts()[i].sev == 2 && eng.alerts()[i].meta == 3) {
      foundCt++;
    }
  }
  CHECK(foundCt == 1);
  printf("OK   co-travel GPS displacement epochs (>250m) -> alert\n");
}

static void testBlackBoxDayKeyAndValidation() {
  char k[9] = {};
  bbDayKeyFromUnix(0, 0, false, k);
  CHECK(strcmp(k, "00000000") == 0);
  // 2024-02-29 23:30:00 UTC + 3h -> 2024-03-01 (leap year + timezone crossing midnight)
  bbDayKeyFromUnix(1709249400u, 10800, true, k);
  CHECK(strcmp(k, "20240301") == 0);
  // 2024-02-29 12:00:00 UTC -> 20240229
  bbDayKeyFromUnix(1709208000u, 0, true, k);
  CHECK(strcmp(k, "20240229") == 0);

  CHECK(bbValidDayKey("20261202"));
  CHECK(!bbValidDayKey("../etc/p"));
  CHECK(!bbValidDayKey("2026120"));
  CHECK(!bbValidDayKey("202612021"));
  CHECK(!bbValidDayKey("2026120a"));
  printf("OK   blackbox YYYYMMDD day-key & path-traversal validation\n");
}

int main() {
  testHomeNightQuietAndUnusual();
  testSubGhzJammingVsValidOok();
  testWifiEvilTwin();
  testPlaceTransitionHysteresisAndTransit();
  testRoomSnapshotDrift();
  testPlacesBinaryRoundTrip();
  testBehavioralBleSignature();
  testCoTravelMetroCrowdZeroAlerts();
  testCoTravelStalkerAcross3WifiEnvs();
  testCoTravelGpsDisplacementEpochs();
  testBlackBoxDayKeyAndValidation();
  printf("11 host intel test suites passed\n");
  return 0;
}
