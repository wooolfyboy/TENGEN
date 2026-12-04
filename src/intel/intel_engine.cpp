// ============================================================
//  intel_engine.cpp — Pure C++17 Contextual Intelligence Engine.
//  Handles GPS-free place fingerprinting, 30 s hysteresis,
//  Welford baselines, jamming / evil-twin / room-drift / night-anomaly
//  detection with zero Arduino dependencies.
// ============================================================
#include "intel/intel.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static void safeCopy(char* dst, size_t cap, const char* src) {
  if (!dst || !cap) return;
  if (!src) { dst[0] = 0; return; }
  size_t i = 0;
  while (i + 1 < cap && src[i]) { dst[i] = src[i]; i++; }
  dst[i] = 0;
}

static void copyUtf8Safe(char* dst, size_t cap, const char* src) {
  if (!dst || !cap) return;
  if (!src) { dst[0] = 0; return; }
  size_t n = strlen(src);
  if (n >= cap) {
    n = cap - 1;
    while (n > 0 && ((uint8_t)src[n] & 0xC0u) == 0x80u) n--;
  }
  memcpy(dst, src, n);
  dst[n] = 0;
}

const char* intelStateName(IntelState st) {
  switch (st) {
    case IS_ACTIVE: return "active";
    case IS_WARN:   return "warn";
    case IS_ALERT:  return "alert";
    default:        return "calm";
  }
}

const char* intelAlertKindName(IntelAlertKind k) {
  switch (k) {
    case IA_SUBGHZ_JAMMING:   return "subghz_jamming";
    case IA_WIFI_EVIL_TWIN:   return "wifi_evil_twin";
    case IA_ROOM_DRIFT:       return "room_drift";
    case IA_COTRAVEL_TRACKER: return "cotravel_tracker";
    case IA_UNUSUAL_ACTIVITY: return "unusual_activity";
    default:                  return "none";
  }
}

void IntelEngine::init(PlaceProfile* places, int maxPlaces, RoomSnapshot* snap,
                       CoTravelCandidate* cotravel, int maxCotravel) {
  m_places = places;
  m_maxPlaces = maxPlaces > INTEL_MAX_PLACES ? INTEL_MAX_PLACES : maxPlaces;
  m_snap = snap;
  m_cotravel.init(cotravel, maxCotravel);
  resetRuntime();
}

void IntelEngine::resetRuntime() {
  m_cotravel.reset();
  m_activePlaceId = PLACE_UNKNOWN;
  m_confidence = 0.0f;
  m_state = IS_CALM;
  m_activity = 0.0f;
  memset(&m_z, 0, sizeof(m_z));
  m_gen = 1;
  m_placesDirty = false;
  m_pendingActive = false;
  m_pendingId = PLACE_UNKNOWN;
  m_pendingConf = 0.0f;
  m_pendingSince = 0;
  m_learnActive = false;
  m_learnSince = 0;
  m_learnK = 0;
  memset(m_learnAnchor, 0, sizeof(m_learnAnchor));
  memset(m_wifiRing, 0, sizeof(m_wifiRing));
  m_wifiRingHead = 0;
  m_wifiRingCount = 0;
  m_jamActive = false;
  m_jamSinceSec = 0;
  m_unusualActive = false;
  m_unusualSince = 0;
  memset(m_drift, 0, sizeof(m_drift));
  memset(m_alerts, 0, sizeof(m_alerts));
  m_alertCount = 0;
  m_nextAlertId = 1;
}

PlaceProfile* IntelEngine::findPlace(uint8_t id) {
  if (!m_places || id == PLACE_UNKNOWN || id == PLACE_TRANSIT) return nullptr;
  for (int i = 0; i < m_maxPlaces; i++) {
    if (m_places[i].used && m_places[i].id == id) return &m_places[i];
  }
  return nullptr;
}

const PlaceProfile* IntelEngine::findPlaceConst(uint8_t id) const {
  if (!m_places || id == PLACE_UNKNOWN || id == PLACE_TRANSIT) return nullptr;
  for (int i = 0; i < m_maxPlaces; i++) {
    if (m_places[i].used && m_places[i].id == id) return &m_places[i];
  }
  return nullptr;
}

const char* IntelEngine::activePlaceName() const {
  if (m_activePlaceId == PLACE_TRANSIT) return "Transit";
  if (m_activePlaceId == PLACE_UNKNOWN) return "Unknown";
  const PlaceProfile* p = findPlaceConst(m_activePlaceId);
  return (p && p->name[0]) ? p->name : "Unknown";
}

void IntelEngine::recordKnownSsids(PlaceProfile& p, const IntelWifiAp* aps, int n, bool initialLearn) {
  if (!aps || n <= 0) return;
  for (int i = 0; i < n; i++) {
    const IntelWifiAp& ap = aps[i];
    if (!ap.ssid[0] || !intelIsStationaryAp(ap)) continue;

    bool havePair = false;
    bool haveSsid = false;
    for (int k = 0; k < p.ssidCount; k++) {
      if (strncmp(p.ssids[k].ssid, ap.ssid, 32) == 0) {
        haveSsid = true;
        if (memcmp(p.ssids[k].bssid, ap.bssid, 6) == 0) {
          havePair = true;
          break;
        }
      }
    }
    if (havePair) continue;
    if (haveSsid && !initialLearn) continue;
    if (p.ssidCount < INTEL_MAX_SSIDS) {
      KnownSsid& ks = p.ssids[p.ssidCount++];
      memset(&ks, 0, sizeof(ks));
      safeCopy(ks.ssid, sizeof(ks.ssid), ap.ssid);
      memcpy(ks.bssid, ap.bssid, 6);
      ks.minEnc = ap.enc;
    }
  }
}

uint8_t IntelEngine::allocatePlace(const uint64_t* sig, uint8_t k,
                                   const IntelWifiAp* aps, int n, uint32_t ts) {
  if (!m_places || m_maxPlaces <= 0 || k == 0) return PLACE_UNKNOWN;

  int slot = -1;
  uint8_t usedIdsMask = 0; // bit (id-1) for id <= 12 -> fits in uint16_t
  uint16_t idMask = 0;
  for (int i = 0; i < m_maxPlaces; i++) {
    if (!m_places[i].used) {
      if (slot < 0) slot = i;
    } else if (m_places[i].id >= 1 && m_places[i].id <= INTEL_MAX_PLACES) {
      idMask |= (uint16_t)(1u << (m_places[i].id - 1));
    }
  }
  (void)usedIdsMask;

  // Evict oldest non-renamed (or oldest overall) if full
  if (slot < 0) {
    int bestNonRen = -1;
    int bestAny = 0;
    for (int i = 0; i < m_maxPlaces; i++) {
      if (m_places[i].lastSeenTs < m_places[bestAny].lastSeenTs) bestAny = i;
      if (!m_places[i].renamed &&
          (bestNonRen < 0 || m_places[i].lastSeenTs < m_places[bestNonRen].lastSeenTs)) {
        bestNonRen = i;
      }
    }
    slot = bestNonRen >= 0 ? bestNonRen : bestAny;
    if (m_places[slot].id >= 1 && m_places[slot].id <= INTEL_MAX_PLACES) {
      idMask &= (uint16_t)~(1u << (m_places[slot].id - 1));
    }
  }

  uint8_t newId = 1;
  for (uint8_t id = 1; id <= (uint8_t)m_maxPlaces; id++) {
    if (!(idMask & (uint16_t)(1u << (id - 1)))) { newId = id; break; }
  }

  PlaceProfile& p = m_places[slot];
  memset(&p, 0, sizeof(p));
  p.id = newId;
  p.used = true;
  p.renamed = false;
  p.bssidCount = k > INTEL_SIG_K ? INTEL_SIG_K : k;
  for (uint8_t i = 0; i < p.bssidCount; i++) p.bssids[i] = sig[i];
  snprintf(p.name, sizeof(p.name), "Place #%u", (unsigned)newId);
  p.createdTs = ts;
  p.lastSeenTs = ts;
  recordKnownSsids(p, aps, n, true);
  m_placesDirty = true;
  return newId;
}

void IntelEngine::upsertAlert(IntelAlertKind kind, uint8_t sev, const char* reasonKey,
                              int32_t meta, uint32_t ts, uint32_t monoSec, const char* detail,
                              uint32_t dedupKey) {
  for (int i = 0; i < m_alertCount; i++) {
    bool match = false;
    if (m_alerts[i].kind == kind) {
      if (dedupKey != 0) match = (m_alerts[i].dedupKey == dedupKey);
      else match = (strncmp(m_alerts[i].detail, detail ? detail : "", sizeof(m_alerts[i].detail) - 1) == 0);
    }
    if (match) {
      if (sev > m_alerts[i].sev) m_alerts[i].sev = sev;
      m_alerts[i].meta = meta;
      m_alerts[i].ts = ts;
      m_alerts[i].lastActiveSec = monoSec;
      safeCopy(m_alerts[i].reasonKey, sizeof(m_alerts[i].reasonKey), reasonKey);
      safeCopy(m_alerts[i].detail, sizeof(m_alerts[i].detail), detail);
      return;
    }
  }

  int dst = m_alertCount;
  if (m_alertCount >= INTEL_MAX_ALERTS) {
    // Replace oldest low-severity (or oldest overall)
    dst = 0;
    for (int i = 1; i < m_alertCount; i++) {
      if (m_alerts[i].sev < m_alerts[dst].sev ||
          (m_alerts[i].sev == m_alerts[dst].sev && m_alerts[i].lastActiveSec < m_alerts[dst].lastActiveSec)) {
        dst = i;
      }
    }
  } else {
    m_alertCount++;
  }

  IntelAlert& a = m_alerts[dst];
  memset(&a, 0, sizeof(a));
  a.id = m_nextAlertId++;
  a.kind = kind;
  a.sev = sev;
  safeCopy(a.reasonKey, sizeof(a.reasonKey), reasonKey);
  a.meta = meta;
  a.ts = ts;
  a.lastActiveSec = monoSec;
  a.dedupKey = dedupKey;
  safeCopy(a.detail, sizeof(a.detail), detail);
  m_gen++;
}

void IntelEngine::expireAlerts(uint32_t monoSec) {
  int w = 0;
  bool dropped = false;
  for (int i = 0; i < m_alertCount; i++) {
    uint32_t age = monoSec >= m_alerts[i].lastActiveSec ? (monoSec - m_alerts[i].lastActiveSec) : 0;
    if (age <= 45) {
      if (w != i) m_alerts[w] = m_alerts[i];
      w++;
    } else {
      dropped = true;
    }
  }
  m_alertCount = w;
  if (dropped) m_gen++;
}

void IntelEngine::raiseExternalAlert(IntelAlertKind kind, uint8_t sev, const char* reasonKey,
                                     int32_t meta, uint32_t ts, uint32_t monoSec, const char* detail) {
  upsertAlert(kind, sev, reasonKey, meta, ts, monoSec, detail);
}

void IntelEngine::trackDrift(uint64_t key, bool isWifi, uint32_t monoSec, uint32_t ts, const char* detail) {
  int slot = -1;
  int oldest = 0;
  for (int i = 0; i < INTEL_DRIFT_CAND_N; i++) {
    if (m_drift[i].used) {
      if (m_drift[i].key == key && m_drift[i].isWifi == isWifi) {
        m_drift[i].lastSec = monoSec;
        if (monoSec >= m_drift[i].firstSec && (monoSec - m_drift[i].firstSec) >= 20) {
          upsertAlert(IA_ROOM_DRIFT, 1, "room_drift", isWifi ? 1 : 0, ts, monoSec, detail);
        }
        return;
      }
      if (m_drift[i].lastSec < m_drift[oldest].lastSec) oldest = i;
    } else if (slot < 0) {
      slot = i;
    }
  }
  if (slot < 0) slot = oldest;
  m_drift[slot].used = true;
  m_drift[slot].key = key;
  m_drift[slot].isWifi = isWifi;
  m_drift[slot].firstSec = monoSec;
  m_drift[slot].lastSec = monoSec;
}

void IntelEngine::feedWifi(const IntelWifiAp* aps, int n, uint32_t monoSec, uint32_t ts) {
  uint64_t curSig[INTEL_SIG_K] = {};
  int curK = intelExtractTopK(aps, n, curSig);
  m_cotravel.feedWifiEpoch(curSig, curK, monoSec);

  // Push into 120 s ring buffer if separated by >= 10 s or empty
  bool pushObs = (m_wifiRingCount == 0);
  if (!pushObs) {
    uint8_t prevIdx = (uint8_t)((m_wifiRingHead + INTEL_WIFI_RING_N - 1) % INTEL_WIFI_RING_N);
    if (monoSec >= m_wifiRing[prevIdx].monoSec && (monoSec - m_wifiRing[prevIdx].monoSec) >= 10) {
      pushObs = true;
    }
  }
  if (pushObs) {
    WifiObs& w = m_wifiRing[m_wifiRingHead];
    w.monoSec = monoSec;
    w.k = (uint8_t)curK;
    memcpy(w.bssids, curSig, sizeof(curSig));
    m_wifiRingHead = (uint8_t)((m_wifiRingHead + 1) % INTEL_WIFI_RING_N);
    if (m_wifiRingCount < INTEL_WIFI_RING_N) m_wifiRingCount++;
  }

  // Compute BSSID churn over up to 120 s
  float churn = 0.0f;
  uint32_t spanSec = 0;
  for (uint8_t i = 0; i < m_wifiRingCount; i++) {
    uint8_t idx = (uint8_t)((m_wifiRingHead + INTEL_WIFI_RING_N - 1 - i) % INTEL_WIFI_RING_N);
    const WifiObs& obs = m_wifiRing[idx];
    uint32_t dt = monoSec >= obs.monoSec ? (monoSec - obs.monoSec) : 0;
    if (dt <= INTEL_TRANSIT_WIN_SEC && dt >= spanSec && obs.k > 0) {
      spanSec = dt;
      churn = 1.0f - intelJaccard(curSig, curK, obs.bssids, obs.k);
    }
  }

  // Match against stored PlaceProfiles
  uint8_t bestId = PLACE_UNKNOWN;
  float bestJac = 0.0f;
  if (m_places && curK > 0) {
    for (int i = 0; i < m_maxPlaces; i++) {
      if (!m_places[i].used || m_places[i].bssidCount == 0) continue;
      float j = intelJaccard(curSig, curK, m_places[i].bssids, m_places[i].bssidCount);
      if (j > bestJac) {
        bestJac = j;
        bestId = m_places[i].id;
      }
    }
  }

  uint8_t candId = PLACE_UNKNOWN;
  float candConf = 0.0f;
  if (bestJac >= INTEL_PLACE_JACCARD_MIN) {
    candId = bestId;
    candConf = bestJac;
  } else if (curK >= 2 && spanSec >= 20 && churn > INTEL_TRANSIT_CHURN_MIN) {
    candId = PLACE_TRANSIT;
    candConf = churn;
  }

  // 30 s hysteresis before switching active placeId
  if (candId != m_activePlaceId) {
    if (m_pendingActive && m_pendingId == candId) {
      m_pendingConf = candConf;
      if (monoSec >= m_pendingSince && (monoSec - m_pendingSince) >= INTEL_HYSTERESIS_SEC) {
        m_activePlaceId = candId;
        m_confidence = candConf;
        m_pendingActive = false;
        m_jamActive = false;
        m_jamSinceSec = 0;
        m_unusualActive = false;
        m_unusualSince = 0;
        m_gen++;
      }
    } else {
      m_pendingActive = true;
      m_pendingId = candId;
      m_pendingConf = candConf;
      m_pendingSince = monoSec;
    }
  } else {
    m_pendingActive = false;
    m_confidence = candConf;
  }

  // Auto-learn new stable unknown place after 60 s stability
  if (m_activePlaceId == PLACE_UNKNOWN && candId == PLACE_UNKNOWN && curK >= 2) {
    if (!m_learnActive) {
      m_learnActive = true;
      m_learnSince = monoSec;
      m_learnK = (uint8_t)curK;
      memcpy(m_learnAnchor, curSig, sizeof(curSig));
    } else {
      float stability = intelJaccard(curSig, curK, m_learnAnchor, m_learnK);
      if (stability < 0.50f) {
        m_learnSince = monoSec;
        m_learnK = (uint8_t)curK;
        memcpy(m_learnAnchor, curSig, sizeof(curSig));
      } else if (monoSec >= m_learnSince && (monoSec - m_learnSince) >= 60) {
        uint8_t nid = allocatePlace(curSig, (uint8_t)curK, aps, n, ts);
        if (nid != PLACE_UNKNOWN) {
          m_activePlaceId = nid;
          m_confidence = 1.0f;
          m_learnActive = false;
          m_pendingActive = false;
          m_gen++;
        }
      }
    }
  } else {
    m_learnActive = false;
  }

  // Known place checks: Evil Twin & SSID learning
  PlaceProfile* active = findPlace(m_activePlaceId);
  if (active) {
    active->lastSeenTs = ts;
    for (int i = 0; i < n; i++) {
      const IntelWifiAp& ap = aps[i];
      if (!ap.ssid[0]) continue;
      bool ssidKnown = false;
      bool bssidMatched = false;
      uint8_t refMinEnc = 0;
      for (int k = 0; k < active->ssidCount; k++) {
        if (strncmp(active->ssids[k].ssid, ap.ssid, 32) == 0) {
          if (!ssidKnown) { ssidKnown = true; refMinEnc = active->ssids[k].minEnc; }
          if (memcmp(active->ssids[k].bssid, ap.bssid, 6) == 0) {
            bssidMatched = true;
            bool downgraded = (ap.enc == 0 && active->ssids[k].minEnc > 0);
            if (downgraded) {
              upsertAlert(IA_WIFI_EVIL_TWIN, 2, "wifi_evil_twin", 1, ts, monoSec, ap.ssid);
            }
            break;
          }
        }
      }
      if (ssidKnown && !bssidMatched) {
        bool downgraded = (ap.enc == 0 && refMinEnc > 0);
        upsertAlert(IA_WIFI_EVIL_TWIN, 2, "wifi_evil_twin", downgraded ? 1 : 0, ts, monoSec, ap.ssid);
      }
    }
    recordKnownSsids(*active, aps, n, false);
  }

  // Room Snapshot Wi-Fi drift check
  if (m_snap && m_snap->active &&
      (m_snap->placeId == m_activePlaceId || m_snap->placeId == PLACE_UNKNOWN) &&
      aps && n > 0) {
    for (int i = 0; i < n; i++) {
      const IntelWifiAp& ap = aps[i];
      if (!intelIsStationaryAp(ap) || ap.rssi < -75) continue;
      uint64_t b = intelPackBssid(ap.bssid);
      bool inSnap = false;
      for (uint8_t j = 0; j < m_snap->wifiCount; j++) {
        if (m_snap->wifiBssids[j] == b) { inSnap = true; break; }
      }
      if (!inSnap) {
        trackDrift(b, true, monoSec, ts, ap.ssid[0] ? ap.ssid : "Wi-Fi AP");
      }
    }
  }
}

void IntelEngine::feedGps(float latDeg, float lonDeg, uint32_t monoSec) {
  m_cotravel.feedGps(latDeg, lonDeg, monoSec);
}

void IntelEngine::setCoTravelConfig(uint32_t minDurSec, uint16_t minEpochs, float minPresence) {
  m_cotravel.setConfig(minDurSec, minEpochs, minPresence);
}

void IntelEngine::step(const IntelSample& s) {
  PlaceProfile* active = findPlace(m_activePlaceId);
  HourStat* bucket = nullptr;
  if (active) {
    if (s.timeKnown && s.localHour >= 0 && s.localHour < 24) {
      bucket = &active->hours[s.localHour];
    } else {
      bucket = &active->fallback;
    }
  }

  // Compute per-modality z-scores
  memset(&m_z, 0, sizeof(m_z));
  if (bucket && bucket->n >= 8) {
    if (s.hasBle) {
      m_z.ble = intelZScore((float)s.bleCount, bucket->n, bucket->meanBle, bucket->m2Ble, 1.5f);
    }
    if (s.hasSub && bucket->meanSubFloor < -1.0f) {
      m_z.subFloor = intelZScore(s.subFloorDbm, bucket->n, bucket->meanSubFloor, bucket->m2SubFloor, 3.0f);
      m_z.subBursts = intelZScore((float)s.subBurstsDelta, bucket->n, bucket->meanSubBursts, bucket->m2SubBursts, 1.5f);
    }
    if (s.hasAudio && (bucket->meanAudioDb < -0.5f || bucket->m2AudioDb > 0.0f)) {
      m_z.audioDb = intelZScore(s.audioDb, bucket->n, bucket->meanAudioDb, bucket->m2AudioDb, 4.0f);
    }
  }

  auto pos = [](float v) { return v > 0.0f ? v : 0.0f; };
  float pb = pos(m_z.ble);
  float psf = pos(m_z.subFloor);
  float psb = pos(m_z.subBursts);
  float pa = pos(m_z.audioDb);
  m_z.comboZ = sqrtf(pb * pb + psf * psf + psb * psb + pa * pa);
  m_z.maxZ = pb;
  if (psf > m_z.maxZ) m_z.maxZ = psf;
  if (psb > m_z.maxZ) m_z.maxZ = psb;
  if (pa  > m_z.maxZ) m_z.maxZ = pa;

  // 1. Sub-GHz Jamming: floor rises > +18 dB above baseline for > 5 s with 0 decoded OOK packets
  float baseFloor = -100.0f;
  if (bucket && bucket->n >= 8 && bucket->meanSubFloor < -1.0f) {
    baseFloor = bucket->meanSubFloor;
  } else if (active && active->fallback.n >= 8 && active->fallback.meanSubFloor < -1.0f) {
    baseFloor = active->fallback.meanSubFloor;
  }
  if (s.hasSub) {
    float deltaDb = s.subFloorDbm - baseFloor;
    if (s.ookDecodedDelta > 0) {
      m_jamActive = false;
      m_jamSinceSec = 0;
    } else if (deltaDb > 18.0f) {
      if (!m_jamActive) {
        m_jamActive = true;
        m_jamSinceSec = s.monoSec;
      } else if (s.monoSec >= m_jamSinceSec && (s.monoSec - m_jamSinceSec) > 5) {
        char det[36];
        snprintf(det, sizeof(det), "+%d dB", (int)lroundf(deltaDb));
        upsertAlert(IA_SUBGHZ_JAMMING, 2, "subghz_jamming",
                    (int32_t)lroundf(deltaDb), s.ts, s.monoSec, det);
      }
    } else {
      m_jamActive = false;
      m_jamSinceSec = 0;
    }
  } else {
    m_jamActive = false;
    m_jamSinceSec = 0;
  }

  // 2. Unusual Activity during quiet hours (23:00 .. 07:00) of a known place
  bool quietHour = s.timeKnown && (s.localHour >= 23 || s.localHour < 7);
  if (active && bucket && bucket->n >= 8 && quietHour && m_z.comboZ > 3.0f) {
    if (!m_unusualActive) {
      m_unusualActive = true;
      m_unusualSince = s.monoSec;
    } else if (s.monoSec >= m_unusualSince && (s.monoSec - m_unusualSince) >= 5) {
      uint8_t sev = m_z.comboZ >= 5.0f ? 2 : 1;
      char det[36];
      snprintf(det, sizeof(det), "z=%.1f", m_z.comboZ);
      upsertAlert(IA_UNUSUAL_ACTIVITY, sev, "unusual_activity",
                  (int32_t)lroundf(m_z.comboZ * 10.0f), s.ts, s.monoSec, det);
    }
  } else {
    m_unusualActive = false;
    m_unusualSince = 0;
  }

  // 3. Room Snapshot BLE drift check
  if (m_snap && m_snap->active &&
      (m_snap->placeId == m_activePlaceId || m_snap->placeId == PLACE_UNKNOWN) &&
      s.bleEmitters && s.bleEmitterCount > 0) {
    for (int i = 0; i < s.bleEmitterCount; i++) {
      const IntelBleEmitter& em = s.bleEmitters[i];
      if (em.labeled || em.rssi < -75) continue;
      bool inSnap = false;
      for (uint8_t j = 0; j < m_snap->bleCount; j++) {
        if (m_snap->bleKeys[j] == em.key) { inSnap = true; break; }
      }
      if (!inSnap) {
        char det[36];
        snprintf(det, sizeof(det), "BLE %d dBm", (int)em.rssi);
        trackDrift((uint64_t)em.key, false, s.monoSec, s.ts, det);
      }
    }
  }

  // 4. Co-Traveling / Anti-Stalking Temporal Projection
  if (s.hasBle) {
    CoTravelObs ctObs[COTRAVEL_MAX_CANDIDATES];
    int ctN = 0;
    if (s.bleEmitters && s.bleEmitterCount > 0) {
      int lim = s.bleEmitterCount > COTRAVEL_MAX_CANDIDATES ? COTRAVEL_MAX_CANDIDATES : s.bleEmitterCount;
      for (int i = 0; i < lim; i++) {
        const IntelBleEmitter& em = s.bleEmitters[i];
        CoTravelObs& o = ctObs[ctN++];
        o.sigHash = em.sigHash ? em.sigHash : em.key;
        o.rssi = em.rssi;
        o.type = em.type;
        o.labeled = em.labeled;
        if (em.name[0]) safeCopy(o.name, sizeof(o.name), em.name);
        else safeCopy(o.name, sizeof(o.name), em.type == 6 ? "Tracker" : "BLE");
      }
    }
    CoTravelAlert ctAlerts[4];
    int nCt = m_cotravel.stepBle(ctObs, ctN, s.monoSec, s.ts, ctAlerts, 4);
    for (int i = 0; i < nCt; i++) {
      upsertAlert(IA_COTRAVEL_TRACKER, 2, "cotravel_tracker",
                  (int32_t)ctAlerts[i].distinctEnvEpochs, s.ts, s.monoSec,
                  ctAlerts[i].summary, ctAlerts[i].sigHash);
    }
  }

  // 5. Online baseline update (avoid poisoning baseline during jamming or strong anomalies)
  if (active && bucket && !m_jamActive && (bucket->n < 8 || m_z.maxZ < 4.0f)) {
    intelHourUpdate(*bucket,
                    s.hasBle, (float)s.bleCount,
                    s.hasSub, s.subFloorDbm,
                    s.hasSub, (float)s.subBurstsDelta,
                    s.hasAudio, s.audioDb);
    // Also feed fallback bucket when time-specific bucket updates so cold hours have Sub-GHz floor ref
    if (bucket != &active->fallback) {
      intelHourUpdate(active->fallback,
                      s.hasBle, (float)s.bleCount,
                      s.hasSub, s.subFloorDbm,
                      s.hasSub, (float)s.subBurstsDelta,
                      s.hasAudio, s.audioDb);
    }
    m_placesDirty = true;
  }

  // 5. Expire stale alerts
  expireAlerts(s.monoSec);

  // 6. Compute calm/active/warn/alert state & normalized 0..1 activity
  uint8_t maxSev = 0;
  for (int i = 0; i < m_alertCount; i++) {
    if (m_alerts[i].sev > maxSev) maxSev = m_alerts[i].sev;
  }

  float norm = 0.0f;
  if (bucket && bucket->n >= 8) {
    norm = m_z.comboZ / 5.0f;
  } else {
    float b = s.hasBle ? fminf(1.0f, (float)s.bleCount / 25.0f) : 0.0f;
    float r = s.hasSub ? fminf(1.0f, (float)s.subBurstsDelta / 5.0f) : 0.0f;
    float a = s.hasAudio ? fmaxf(0.0f, fminf(1.0f, (s.audioDb + 65.0f) / 40.0f)) : 0.0f;
    int parts = (s.hasBle ? 1 : 0) + (s.hasSub ? 1 : 0) + (s.hasAudio ? 1 : 0);
    norm = parts > 0 ? (b + r + a) / (float)parts : 0.0f;
  }
  if (maxSev >= 2 && norm < 0.85f) norm = 0.85f;
  else if (maxSev == 1 && norm < 0.62f) norm = 0.62f;
  if (norm < 0.0f) norm = 0.0f;
  if (norm > 1.0f) norm = 1.0f;
  m_activity = norm;

  if (maxSev >= 2 || norm >= 0.80f) m_state = IS_ALERT;
  else if (maxSev == 1 || norm >= 0.58f) m_state = IS_WARN;
  else if (norm >= 0.28f) m_state = IS_ACTIVE;
  else m_state = IS_CALM;
}

bool IntelEngine::renamePlace(uint8_t id, const char* name) {
  PlaceProfile* p = findPlace(id);
  if (!p || !name || !name[0]) return false;
  copyUtf8Safe(p->name, sizeof(p->name), name);
  if (!p->name[0]) return false;
  p->renamed = true;
  m_placesDirty = true;
  m_gen++;
  return true;
}

void IntelEngine::takeSnapshot(uint32_t ts,
                               const IntelBleEmitter* ble, int nBle,
                               const IntelWifiAp* wifi, int nWifi) {
  if (!m_snap) return;
  memset(m_snap, 0, sizeof(RoomSnapshot));
  m_snap->active = true;
  m_snap->placeId = m_activePlaceId;
  m_snap->takenTs = ts;
  if (ble && nBle > 0) {
    int c = nBle > 64 ? 64 : nBle;
    for (int i = 0; i < c; i++) m_snap->bleKeys[i] = ble[i].key;
    m_snap->bleCount = (uint8_t)c;
  }
  if (wifi && nWifi > 0) {
    for (int i = 0; i < nWifi && m_snap->wifiCount < 32; i++) {
      if (!intelIsStationaryAp(wifi[i])) continue;
      uint64_t b = intelPackBssid(wifi[i].bssid);
      bool dup = false;
      for (uint8_t j = 0; j < m_snap->wifiCount; j++) {
        if (m_snap->wifiBssids[j] == b) { dup = true; break; }
      }
      if (!dup) m_snap->wifiBssids[m_snap->wifiCount++] = b;
    }
  }
  memset(m_drift, 0, sizeof(m_drift));
  m_gen++;
}

void IntelEngine::clearSnapshot() {
  if (!m_snap) return;
  memset(m_snap, 0, sizeof(RoomSnapshot));
  memset(m_drift, 0, sizeof(m_drift));
  m_gen++;
}
