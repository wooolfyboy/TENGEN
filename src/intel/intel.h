// ============================================================
//  intel.h — Unified C++ Intelligence Engine (SA L1 -> L2).
//  Core engine is pure C++17 (zero Arduino dependency) for host tests.
//  ESP32 firmware bindings are declared under #ifdef ARDUINO.
// ============================================================
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "intel/place_profile.h"
#include "intel/cotravel.h"

enum IntelAlertKind : uint8_t {
  IA_NONE             = 0,
  IA_SUBGHZ_JAMMING   = 1,
  IA_WIFI_EVIL_TWIN   = 2,
  IA_ROOM_DRIFT       = 3,
  IA_COTRAVEL_TRACKER = 4,
  IA_UNUSUAL_ACTIVITY = 5,
};

enum IntelState : uint8_t {
  IS_CALM   = 0,
  IS_ACTIVE = 1,
  IS_WARN   = 2,
  IS_ALERT  = 3,
};

static const int INTEL_MAX_ALERTS   = 8;
static const int INTEL_WIFI_RING_N  = 8;
static const int INTEL_DRIFT_CAND_N = 8;

struct IntelAlert {
  uint32_t       id;
  IntelAlertKind kind;
  uint8_t        sev;             // 0=info, 1=warn, 2=alert
  char           reasonKey[28];
  int32_t        meta;
  uint32_t       ts;
  uint32_t       lastActiveSec;
  uint32_t       dedupKey;
  char           detail[36];
};

struct IntelZScores {
  float ble;
  float subFloor;
  float subBursts;
  float audioDb;
  float maxZ;
  float comboZ;
};

struct IntelBleEmitter {
  uint32_t key;
  int8_t   rssi;
  uint8_t  type;
  bool     labeled;
  uint32_t sigHash;
  char     name[16];
};

struct IntelSample {
  uint32_t               monoSec;
  uint32_t               ts;
  bool                   timeKnown;
  int8_t                 localHour;        // 0..23 or -1 if !timeKnown
  bool                   hasBle;
  uint16_t               bleCount;
  uint8_t                bleTrackers;
  bool                   hasSub;
  float                  subFloorDbm;
  uint16_t               subBurstsDelta;
  uint32_t               ookDecodedDelta;
  bool                   hasAudio;
  float                  audioDb;
  const IntelBleEmitter* bleEmitters;
  int                    bleEmitterCount;
};

struct RoomSnapshot {
  bool     active;
  uint8_t  placeId;
  uint32_t takenTs;
  uint8_t  bleCount;
  uint8_t  wifiCount;
  uint32_t bleKeys[64];
  uint64_t wifiBssids[32];
};

class IntelEngine {
public:
  void init(PlaceProfile* places, int maxPlaces, RoomSnapshot* snap,
            CoTravelCandidate* cotravel = nullptr, int maxCotravel = 0);
  void resetRuntime();

  void feedWifi(const IntelWifiAp* aps, int n, uint32_t monoSec, uint32_t ts);
  void feedGps(float latDeg, float lonDeg, uint32_t monoSec);
  void setCoTravelConfig(uint32_t minDurSec, uint16_t minEpochs, float minPresence);
  void step(const IntelSample& s);

  bool renamePlace(uint8_t id, const char* name);
  void takeSnapshot(uint32_t ts,
                    const IntelBleEmitter* ble, int nBle,
                    const IntelWifiAp* wifi, int nWifi);
  void clearSnapshot();

  // State accessors
  uint8_t             activePlaceId()   const { return m_activePlaceId; }
  const char*         activePlaceName() const;
  float               confidence()      const { return m_confidence; }
  IntelState          state()           const { return m_state; }
  float               activity()        const { return m_activity; }
  const IntelZScores& zScores()         const { return m_z; }
  const IntelAlert*   alerts()          const { return m_alerts; }
  int                 alertCount()      const { return m_alertCount; }
  uint32_t            gen()             const { return m_gen; }
  bool                placesDirty()     const { return m_placesDirty; }
  void                clearPlacesDirty()      { m_placesDirty = false; }
  const PlaceProfile* places()          const { return m_places; }
  int                 maxPlaces()       const { return m_maxPlaces; }
  const RoomSnapshot* snapshot()        const { return m_snap; }
  bool                snapshotActive()  const { return m_snap && m_snap->active; }
  uint32_t            coTravelEpochs()  const { return m_cotravel.epochId(); }
  int                 coTravelCandidates() const { return m_cotravel.activeCandidates(); }

  // External alert hook (e.g., Epic 1.2 Co-Travel)
  void raiseExternalAlert(IntelAlertKind kind, uint8_t sev, const char* reasonKey,
                          int32_t meta, uint32_t ts, uint32_t monoSec, const char* detail);

private:
  struct WifiObs {
    uint32_t monoSec;
    uint8_t  k;
    uint64_t bssids[INTEL_SIG_K];
  };
  struct DriftCand {
    uint64_t key;
    uint32_t firstSec;
    uint32_t lastSec;
    bool     used;
    bool     isWifi;
  };

  PlaceProfile* m_places       = nullptr;
  int           m_maxPlaces    = 0;
  RoomSnapshot* m_snap         = nullptr;

  uint8_t       m_activePlaceId = PLACE_UNKNOWN;
  float         m_confidence    = 0.0f;
  IntelState    m_state         = IS_CALM;
  float         m_activity      = 0.0f;
  IntelZScores  m_z             = {};
  uint32_t      m_gen           = 1;
  bool          m_placesDirty   = false;

  // Place switch hysteresis (30 s)
  bool          m_pendingActive = false;
  uint8_t       m_pendingId     = PLACE_UNKNOWN;
  float         m_pendingConf   = 0.0f;
  uint32_t      m_pendingSince  = 0;

  // Auto-learn stable unknown place (60 s)
  bool          m_learnActive   = false;
  uint32_t      m_learnSince    = 0;
  uint8_t       m_learnK        = 0;
  uint64_t      m_learnAnchor[INTEL_SIG_K] = {};

  // Wi-Fi 120 s churn ring
  WifiObs       m_wifiRing[INTEL_WIFI_RING_N] = {};
  uint8_t       m_wifiRingHead  = 0;
  uint8_t       m_wifiRingCount = 0;

  // Jamming & unusual activity persistence
  bool          m_jamActive     = false;
  uint32_t      m_jamSinceSec   = 0;
  bool          m_unusualActive = false;
  uint32_t      m_unusualSince  = 0;

  // Room snapshot drift tracking
  DriftCand     m_drift[INTEL_DRIFT_CAND_N] = {};

  // Co-traveling / anti-stalking temporal projection
  CoTravelEngine m_cotravel;

  // Active semantic alerts
  IntelAlert    m_alerts[INTEL_MAX_ALERTS] = {};
  int           m_alertCount    = 0;
  uint32_t      m_nextAlertId   = 1;

  PlaceProfile*       findPlace(uint8_t id);
  const PlaceProfile* findPlaceConst(uint8_t id) const;
  uint8_t             allocatePlace(const uint64_t* sig, uint8_t k,
                                    const IntelWifiAp* aps, int n, uint32_t ts);
  void                recordKnownSsids(PlaceProfile& p, const IntelWifiAp* aps, int n, bool initialLearn);
  void                upsertAlert(IntelAlertKind kind, uint8_t sev, const char* reasonKey,
                                  int32_t meta, uint32_t ts, uint32_t monoSec, const char* detail,
                                  uint32_t dedupKey = 0);
  void                expireAlerts(uint32_t monoSec);
  void                trackDrift(uint64_t key, bool isWifi, uint32_t monoSec, uint32_t ts, const char* detail);
};

const char* intelStateName(IntelState st);
const char* intelAlertKindName(IntelAlertKind k);

// ---------- ESP32 Firmware Bindings ----------
#ifdef ARDUINO
#include <Arduino.h>

void        intelBegin();
void        intelTick(uint32_t nowMs);
void        intelFlush();
void        intelFeedWifi(const IntelWifiAp* aps, int n);
void        intelFeedGps(float latDeg, float lonDeg);

void        intelStateJson(String& o);
void        intelPlacesJson(String& o);
bool        intelRenamePlace(uint8_t id, const char* name, String& o);
void        intelTriggerSnapshot(bool clear, String& o);

uint32_t    intelGen();
uint8_t     intelActivePlaceId();
IntelState  intelCurrentState();
void        intelActivePlaceName(char* out, size_t n);
bool        intelTopAlertText(char* out, size_t n, uint8_t& sevOut);
#endif
