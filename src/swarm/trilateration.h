// ============================================================
//  trilateration.h — Weighted 2D/3D Levenberg-Marquardt RSSI
//  trilateration, multi-anchor room calibration, and replay guard.
//  Zero Arduino dependencies: shared by ESP32-S3 firmware and host tests.
// ============================================================
#pragma once
#include <stddef.h>
#include <stdint.h>

static constexpr int SWARM_MAX_NODES = 6;

enum SwarmRole : uint8_t {
  ROLE_BLE     = 0x01,
  ROLE_WIFI_24 = 0x02,
  ROLE_WIFI_5G = 0x04,
  ROLE_HYBRID  = 0x07,
};

enum SwarmHw : uint8_t {
  HW_TEMBED        = 0,
  HW_M5STICKC_PLUS = 1,
  HW_ESP32_C3      = 2,
  HW_ESP32_S3      = 3,
  HW_ESP32_C5      = 4,
};

struct AnchorObs {
  float ax, ay, az;   // node room coordinates in meters (y = vertical height)
  float rssi;         // calibrated RSSI in dBm
  float weight;       // observation weight (<=0 defaults to 1.0)
  float pathLossN;    // path-loss exponent (<=0 uses defaultN)
};

struct TrilatResult {
  float   x, y, z;
  float   errM;
  uint8_t nUsed;
  bool    is3d;
  bool    converged;
};

struct CalibSample {
  uint8_t nodeIdx;
  float   rx, ry, rz;  // receiver node coordinates
  float   tx, ty, tz;  // reference emitter coordinates
  float   rawRssi;     // raw uncalibrated RSSI
};

struct CalibResult {
  float pathLossN;
  float nodeOffsetDb[SWARM_MAX_NODES];
  bool  nodeValid[SWARM_MAX_NODES];
  float rmsDb;
  bool  ok;
};

// Solve 1..N anchor observations via RSSI-domain weighted Levenberg-Marquardt.
TrilatResult trilaterateSwarm(const AnchorObs* obs, int nObs, float txRefDb,
                              float defaultN = 2.25f, float defaultY = 0.8f);

// Estimate room path-loss exponent n and per-node antenna offsets from reference anchors.
CalibResult calibrateSwarmNodes(const CalibSample* samples, int nSamples,
                                float txRefDb, float defaultN = 2.25f);

// Monotonic sequence + 32-packet sliding-window replay guard per node.
class SwarmReplayGuard {
 public:
  void reset() {
    m_bootId = 0;
    m_maxSeq = 0;
    m_mask = 0;
    m_init = false;
  }

  bool accept(uint16_t bootId, uint32_t seq) {
    if (!m_init) {
      m_init = true;
      m_bootId = bootId;
      m_maxSeq = seq;
      m_mask = 1u;
      return true;
    }
    if (bootId != m_bootId) {
      // Allow clean reboot only with low initial sequence number
      if (seq <= 4u) {
        m_bootId = bootId;
        m_maxSeq = seq;
        m_mask = 1u;
        return true;
      }
      return false;
    }
    if (seq > m_maxSeq) {
      uint32_t shift = seq - m_maxSeq;
      m_mask = (shift >= 32u) ? 1u : ((m_mask << shift) | 1u);
      m_maxSeq = seq;
      return true;
    }
    uint32_t delta = m_maxSeq - seq;
    if (delta >= 32u) return false;
    uint32_t bit = 1u << delta;
    if (m_mask & bit) return false;
    m_mask |= bit;
    return true;
  }

 private:
  uint16_t m_bootId = 0;
  uint32_t m_maxSeq = 0;
  uint32_t m_mask   = 0;
  bool     m_init   = false;
};
