// ============================================================
//  cotravel.cpp — Temporal Projection: Co-Traveling / Anti-Stalking Engine.
//  Tracks unknown BLE emitters across distinct Wi-Fi / GPS environment epochs.
// ============================================================
#include "intel/cotravel.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static const uint8_t CT_TYPE_TRACKER = 6; // T_TRACKER from ble/devtypes.h

static void ctSafeCopy(char* dst, size_t cap, const char* src) {
  if (!dst || !cap) return;
  if (!src) { dst[0] = 0; return; }
  size_t i = 0;
  while (i + 1 < cap && src[i]) { dst[i] = src[i]; i++; }
  dst[i] = 0;
}

float coTravelHaversineMeters(float lat1, float lon1, float lat2, float lon2) {
  const double deg2rad = 3.14159265358979323846 / 180.0;
  double p1 = (double)lat1 * deg2rad;
  double p2 = (double)lat2 * deg2rad;
  double dp = (double)(lat2 - lat1) * deg2rad;
  double dl = (double)(lon2 - lon1) * deg2rad;
  double s1 = sin(dp * 0.5);
  double s2 = sin(dl * 0.5);
  double a = s1 * s1 + cos(p1) * cos(p2) * s2 * s2;
  if (a < 0.0) a = 0.0;
  if (a > 1.0) a = 1.0;
  double c = 2.0 * atan2(sqrt(a), sqrt(1.0 - a));
  return (float)(6371000.0 * c);
}

void CoTravelEngine::init(CoTravelCandidate* ring, int maxCandidates) {
  m_ring = ring;
  m_maxCand = maxCandidates > COTRAVEL_MAX_CANDIDATES ? COTRAVEL_MAX_CANDIDATES : maxCandidates;
  if (m_maxCand < 0) m_maxCand = 0;
  reset();
}

void CoTravelEngine::reset() {
  if (m_ring && m_maxCand > 0) {
    memset(m_ring, 0, (size_t)m_maxCand * sizeof(CoTravelCandidate));
  }
  m_epochId = 0;
  m_epochStartSec = 0;
  memset(m_epochBssids, 0, sizeof(m_epochBssids));
  m_epochK = 0;
  m_hasGps = false;
  m_anchorLat = 0.0f;
  m_anchorLon = 0.0f;
}

void CoTravelEngine::setConfig(uint32_t minDurSec, uint16_t minEpochs, float minPresence) {
  m_minDurSec = minDurSec;
  m_minEpochs = minEpochs < 1 ? 1 : minEpochs;
  if (minPresence < 0.05f) minPresence = 0.05f;
  if (minPresence > 1.0f) minPresence = 1.0f;
  m_minPresence = minPresence;
}

bool CoTravelEngine::feedWifiEpoch(const uint64_t* topK, int k, uint32_t monoSec) {
  if (!topK || k <= 0) return false;
  int useK = k > INTEL_SIG_K ? INTEL_SIG_K : k;
  if (m_epochK == 0) {
    memcpy(m_epochBssids, topK, (size_t)useK * sizeof(uint64_t));
    m_epochK = (uint8_t)useK;
    if (m_epochId == 0) m_epochId = 1;
    m_epochStartSec = monoSec;
    return false;
  }
  float jac = intelJaccard(topK, useK, m_epochBssids, m_epochK);
  if (jac < COTRAVEL_WIFI_JACCARD_DROP &&
      monoSec >= m_epochStartSec && (monoSec - m_epochStartSec) >= 15) {
    m_epochId++;
    memcpy(m_epochBssids, topK, (size_t)useK * sizeof(uint64_t));
    m_epochK = (uint8_t)useK;
    m_epochStartSec = monoSec;
    return true;
  }
  return false;
}

bool CoTravelEngine::feedGps(float latDeg, float lonDeg, uint32_t monoSec) {
  if (!m_hasGps) {
    m_hasGps = true;
    m_anchorLat = latDeg;
    m_anchorLon = lonDeg;
    if (m_epochId == 0) m_epochId = 1;
    m_epochStartSec = monoSec;
    return false;
  }
  float dist = coTravelHaversineMeters(m_anchorLat, m_anchorLon, latDeg, lonDeg);
  if (dist > COTRAVEL_GPS_DISP_M) {
    m_epochId++;
    m_anchorLat = latDeg;
    m_anchorLon = lonDeg;
    m_epochStartSec = monoSec;
    return true;
  }
  return false;
}

int CoTravelEngine::activeCandidates() const {
  if (!m_ring || m_maxCand <= 0) return 0;
  int n = 0;
  for (int i = 0; i < m_maxCand; i++) {
    if (m_ring[i].used) n++;
  }
  return n;
}

int CoTravelEngine::stepBle(const CoTravelObs* obs, int n, uint32_t monoSec, uint32_t ts,
                            CoTravelAlert* out, int maxOut) {
  if (!m_ring || m_maxCand <= 0) return 0;
  uint32_t curEpoch = m_epochId ? m_epochId : 1;

  // Expire stale candidates and advance totalTicks for active ones
  for (int i = 0; i < m_maxCand; i++) {
    CoTravelCandidate& c = m_ring[i];
    if (!c.used) continue;
    if (monoSec > c.lastSeenSec && (monoSec - c.lastSeenSec) > COTRAVEL_CAND_EXPIRE_SEC) {
      memset(&c, 0, sizeof(CoTravelCandidate));
      continue;
    }
    c.totalTicks++;
  }

  bool seenThisTick[COTRAVEL_MAX_CANDIDATES] = {};
  if (obs && n > 0) {
    for (int i = 0; i < n; i++) {
      const CoTravelObs& o = obs[i];
      if (o.labeled || o.sigHash == 0) continue;

      int idx = -1;
      int freeIdx = -1;
      for (int j = 0; j < m_maxCand; j++) {
        if (m_ring[j].used) {
          if (m_ring[j].sigHash == o.sigHash) { idx = j; break; }
        } else if (freeIdx < 0) {
          freeIdx = j;
        }
      }

      if (idx >= 0) {
        CoTravelCandidate& c = m_ring[idx];
        if (!seenThisTick[idx]) {
          seenThisTick[idx] = true;
          c.seenTicks++;
          c.lastSeenSec = monoSec;
          c.lastSeenTs = ts;
          c.rssiMean = c.rssiMean * 0.85f + (float)o.rssi * 0.15f;
          if (o.type == CT_TYPE_TRACKER) c.type = CT_TYPE_TRACKER;
          if (!c.name[0] && o.name[0]) ctSafeCopy(c.name, sizeof(c.name), o.name);
          if (curEpoch != c.lastEpochId) {
            c.lastEpochId = curEpoch;
            c.distinctEnvEpochs++;
            c.epochMask |= (1u << (curEpoch & 31u));
          }
        }
      } else {
        int dst = freeIdx;
        if (dst < 0) {
          // Evict candidate with lowest priority: non-tracker first, lowest epochs, oldest lastSeen
          int bestEvict = -1;
          for (int j = 0; j < m_maxCand; j++) {
            const CoTravelCandidate& cur = m_ring[j];
            bool curTrk = (cur.type == CT_TYPE_TRACKER);
            if (o.type != CT_TYPE_TRACKER && curTrk && cur.distinctEnvEpochs > 1) continue;
            if (bestEvict < 0) { bestEvict = j; continue; }
            const CoTravelCandidate& prev = m_ring[bestEvict];
            bool prevTrk = (prev.type == CT_TYPE_TRACKER);
            if (curTrk != prevTrk) {
              if (!curTrk && prevTrk) bestEvict = j;
            } else if (cur.distinctEnvEpochs != prev.distinctEnvEpochs) {
              if (cur.distinctEnvEpochs < prev.distinctEnvEpochs) bestEvict = j;
            } else if (cur.lastSeenSec < prev.lastSeenSec) {
              bestEvict = j;
            }
          }
          dst = bestEvict;
        }
        if (dst >= 0) {
          CoTravelCandidate& c = m_ring[dst];
          memset(&c, 0, sizeof(CoTravelCandidate));
          c.used = true;
          c.type = o.type;
          c.sigHash = o.sigHash;
          c.firstSeenSec = monoSec;
          c.lastSeenSec = monoSec;
          c.firstSeenTs = ts;
          c.lastSeenTs = ts;
          c.lastEpochId = curEpoch;
          c.epochMask = 1u << (curEpoch & 31u);
          c.distinctEnvEpochs = 1;
          c.seenTicks = 1;
          c.totalTicks = 1;
          c.rssiMean = (float)o.rssi;
          c.presenceRatio = 1.0f;
          ctSafeCopy(c.name, sizeof(c.name), o.name);
          seenThisTick[dst] = true;
        }
      }
    }
  }

  int alertN = 0;
  for (int i = 0; i < m_maxCand; i++) {
    CoTravelCandidate& c = m_ring[i];
    if (!c.used) continue;
    uint32_t denom = c.totalTicks ? c.totalTicks : 1;
    c.presenceRatio = (float)c.seenTicks / (float)denom;

    uint32_t silence = monoSec >= c.lastSeenSec ? (monoSec - c.lastSeenSec) : 0;
    uint32_t dur = monoSec >= c.firstSeenSec ? (monoSec - c.firstSeenSec) : 0;
    if (silence <= 60 &&
        dur >= m_minDurSec &&
        c.distinctEnvEpochs >= m_minEpochs &&
        c.presenceRatio >= m_minPresence) {
      c.escalated = true;
      if (out && alertN < maxOut) {
        CoTravelAlert& a = out[alertN++];
        a.sigHash = c.sigHash;
        a.durationSec = dur;
        a.distinctEnvEpochs = c.distinctEnvEpochs;
        a.rssiMean = c.rssiMean;
        a.presenceRatio = c.presenceRatio;
        const char* tag = c.name[0] ? c.name : (c.type == CT_TYPE_TRACKER ? "Tracker" : "BLE");
        unsigned mins = (unsigned)(dur / 60u);
        if (mins > 999u) mins = 999u;
        unsigned ep = (unsigned)c.distinctEnvEpochs;
        if (ep > 99u) ep = 99u;
        int rssiInt = (int)lroundf(c.rssiMean);
        if (rssiInt < -127) rssiInt = -127;
        if (rssiInt > 0) rssiInt = 0;
        snprintf(a.summary, sizeof(a.summary), "%.10s %um · %u loc · %ddB",
                 tag, mins, ep, rssiInt);
      }
    }
  }
  return alertN;
}
