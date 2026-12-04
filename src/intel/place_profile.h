// ============================================================
//  place_profile.h — GPS-free Wi-Fi Place Fingerprinting &
//  Online Spatial-Temporal Baselines (Welford + EWMA).
//  Zero Arduino dependencies: runs identically on ESP32-S3 and host C++ tests.
// ============================================================
#pragma once
#include <stddef.h>
#include <stdint.h>

static const int      INTEL_MAX_PLACES        = 12;
static const int      INTEL_SIG_K             = 8;
static const int      INTEL_MAX_SSIDS         = 8;
static const uint8_t  PLACE_UNKNOWN           = 0;
static const uint8_t  PLACE_TRANSIT           = 254;
static const float    INTEL_PLACE_JACCARD_MIN = 0.40f;
static const uint32_t INTEL_HYSTERESIS_SEC    = 30;
static const float    INTEL_TRANSIT_CHURN_MIN = 0.60f;
static const uint32_t INTEL_TRANSIT_WIN_SEC   = 120;
static const uint32_t INTEL_PLACE_STORE_MAGIC = 0x54474931u; // "TGI1"
static const uint16_t INTEL_PLACE_STORE_VER   = 1;

struct HourStat {
  uint16_t n;          // sample count (capped/decayed via EWMA after n > 120)
  float meanBle, m2Ble;
  float meanSubFloor, m2SubFloor;
  float meanSubBursts, m2SubBursts;
  float meanAudioDb, m2AudioDb;
};

struct KnownSsid {
  char    ssid[33];
  uint8_t bssid[6];
  uint8_t minEnc;      // 0 = open, >0 = encrypted (WPA/WPA2/WPA3)
  uint8_t pad;
};

struct PlaceProfile {
  uint8_t   id;                         // 1..INTEL_MAX_PLACES
  bool      used;
  bool      renamed;
  uint8_t   bssidCount;
  uint8_t   ssidCount;
  char      name[24];
  uint32_t  createdTs;
  uint32_t  lastSeenTs;
  uint64_t  bssids[INTEL_SIG_K];
  KnownSsid ssids[INTEL_MAX_SSIDS];
  HourStat  hours[24];
  HourStat  fallback;                   // used when !timeKnown
};

struct IntelWifiAp {
  uint8_t bssid[6];
  char    ssid[33];
  int8_t  rssi;
  uint8_t enc;         // 0 = open, >0 = secured
  bool    hotspot;
};

// ---------- Pure helpers ----------
uint64_t intelPackBssid(const uint8_t bssid[6]);
bool     intelIsStationaryAp(const IntelWifiAp& ap);
int      intelExtractTopK(const IntelWifiAp* aps, int n, uint64_t out[INTEL_SIG_K]);
float    intelJaccard(const uint64_t* a, int na, const uint64_t* b, int nb);

float    intelZScore(float x, uint16_t n, float mean, float m2, float minFloor);
void     intelWelfordUpdate(uint16_t& n, float& mean, float& m2, float x);
void     intelHourUpdate(HourStat& h,
                         bool hasBle,  float ble,
                         bool hasSubF, float subF,
                         bool hasSubB, float subB,
                         bool hasAud,  float aud);

// ---------- Binary persistence (/intel/places.bin) ----------
size_t   intelPlacesBinarySize();
uint32_t intelCrc32(const uint8_t* data, size_t len);
bool     intelSerializePlaces(const PlaceProfile* places, int count,
                              uint8_t* outBuf, size_t outCap, size_t& outLen);
bool     intelDeserializePlaces(const uint8_t* buf, size_t len,
                                PlaceProfile* places, int maxPlaces);
