// ============================================================
//  cotravel.h — Temporal Projection: Co-Traveling / Anti-Stalking Engine.
//  Pure C++17 (zero Arduino dependencies) for ESP32-S3 PSRAM & host tests.
// ============================================================
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "intel/place_profile.h"

static const int      COTRAVEL_MAX_CANDIDATES      = 64;
static const float    COTRAVEL_WIFI_JACCARD_DROP   = 0.25f;
static const float    COTRAVEL_GPS_DISP_M          = 250.0f;
static const uint32_t COTRAVEL_DEFAULT_MIN_DUR_SEC = 900;    // 15 min
static const uint16_t COTRAVEL_DEFAULT_MIN_EPOCHS  = 3;
static const float    COTRAVEL_DEFAULT_MIN_PRESENCE = 0.45f;
static const uint32_t COTRAVEL_CAND_EXPIRE_SEC     = 1800;   // 30 min silent -> evict

struct CoTravelObs {
  uint32_t sigHash;
  int8_t   rssi;
  uint8_t  type;
  bool     labeled;
  char     name[16];
};

struct CoTravelCandidate {
  bool     used;
  bool     escalated;
  uint8_t  type;
  uint8_t  pad;
  uint32_t sigHash;
  uint32_t firstSeenSec;
  uint32_t lastSeenSec;
  uint32_t firstSeenTs;
  uint32_t lastSeenTs;
  uint32_t lastEpochId;
  uint32_t epochMask;
  uint16_t distinctEnvEpochs;
  uint16_t pad2;
  uint32_t seenTicks;
  uint32_t totalTicks;
  float    rssiMean;
  float    presenceRatio;
  char     name[16];
};

struct CoTravelAlert {
  uint32_t sigHash;
  uint32_t durationSec;
  uint16_t distinctEnvEpochs;
  float    rssiMean;
  float    presenceRatio;
  char     summary[36];
};

class CoTravelEngine {
public:
  void init(CoTravelCandidate* ring, int maxCandidates);
  void reset();
  void setConfig(uint32_t minDurSec, uint16_t minEpochs, float minPresence);

  bool feedWifiEpoch(const uint64_t* topK, int k, uint32_t monoSec);
  bool feedGps(float latDeg, float lonDeg, uint32_t monoSec);
  int  stepBle(const CoTravelObs* obs, int n, uint32_t monoSec, uint32_t ts,
               CoTravelAlert* out, int maxOut);

  uint32_t epochId() const { return m_epochId; }
  int      activeCandidates() const;

private:
  CoTravelCandidate* m_ring          = nullptr;
  int                m_maxCand       = 0;

  uint32_t           m_minDurSec     = COTRAVEL_DEFAULT_MIN_DUR_SEC;
  uint16_t           m_minEpochs     = COTRAVEL_DEFAULT_MIN_EPOCHS;
  float              m_minPresence   = COTRAVEL_DEFAULT_MIN_PRESENCE;

  uint32_t           m_epochId       = 0;
  uint32_t           m_epochStartSec = 0;
  uint64_t           m_epochBssids[INTEL_SIG_K] = {};
  uint8_t            m_epochK        = 0;

  bool               m_hasGps        = false;
  float              m_anchorLat     = 0.0f;
  float              m_anchorLon     = 0.0f;
};

float coTravelHaversineMeters(float lat1, float lon1, float lat2, float lon2);
