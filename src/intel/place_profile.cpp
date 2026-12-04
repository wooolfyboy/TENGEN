// ============================================================
//  place_profile.cpp — Place Fingerprinting, Welford Baselines,
//  and CRC-protected Binary Serialization.
// ============================================================
#include "intel/place_profile.h"
#include <math.h>
#include <string.h>

uint64_t intelPackBssid(const uint8_t bssid[6]) {
  uint64_t v = 0;
  for (int i = 0; i < 6; i++) v = (v << 8) | (uint64_t)bssid[i];
  return v;
}

bool intelIsStationaryAp(const IntelWifiAp& ap) {
  if (ap.hotspot) return false;
  // Ignore multicast (bit 0) and locally-administered randomized MACs (bit 1)
  if ((ap.bssid[0] & 0x03u) != 0) return false;
  return true;
}

int intelExtractTopK(const IntelWifiAp* aps, int n, uint64_t out[INTEL_SIG_K]) {
  if (!aps || n <= 0) return 0;

  struct Cand { uint64_t bssid; int8_t rssi; };
  // Keep top-K strongest unique stationary BSSIDs via insertion sort
  Cand top[INTEL_SIG_K];
  int cnt = 0;

  for (int i = 0; i < n; i++) {
    if (!intelIsStationaryAp(aps[i])) continue;
    uint64_t b = intelPackBssid(aps[i].bssid);
    int8_t   r = aps[i].rssi;

    bool dup = false;
    for (int j = 0; j < cnt; j++) {
      if (top[j].bssid == b) {
        if (r > top[j].rssi) {
          top[j].rssi = r;
          // Re-bubble upward if stronger
          while (j > 0 && (top[j].rssi > top[j - 1].rssi ||
                 (top[j].rssi == top[j - 1].rssi && top[j].bssid < top[j - 1].bssid))) {
            Cand tmp = top[j]; top[j] = top[j - 1]; top[j - 1] = tmp;
            j--;
          }
        }
        dup = true;
        break;
      }
    }
    if (dup) continue;

    int pos = cnt;
    while (pos > 0) {
      bool better = (r > top[pos - 1].rssi) ||
                    (r == top[pos - 1].rssi && b < top[pos - 1].bssid);
      if (!better) break;
      if (pos < INTEL_SIG_K) top[pos] = top[pos - 1];
      pos--;
    }
    if (pos < INTEL_SIG_K) {
      top[pos] = { b, r };
      if (cnt < INTEL_SIG_K) cnt++;
    }
  }

  for (int i = 0; i < cnt; i++) out[i] = top[i].bssid;
  return cnt;
}

float intelJaccard(const uint64_t* a, int na, const uint64_t* b, int nb) {
  if (na <= 0 || nb <= 0) return 0.0f;
  int inter = 0;
  for (int i = 0; i < na; i++) {
    for (int j = 0; j < nb; j++) {
      if (a[i] == b[j]) { inter++; break; }
    }
  }
  int uni = na + nb - inter;
  return uni > 0 ? (float)inter / (float)uni : 0.0f;
}

float intelZScore(float x, uint16_t n, float mean, float m2, float minFloor) {
  if (n < 8) return 0.0f;
  float var = m2 / (float)(n - 1);
  if (var < 0.0f) var = 0.0f;
  float sd = sqrtf(var);
  if (sd < minFloor) sd = minFloor;
  return (x - mean) / sd;
}

static void welfordStep(uint16_t nPrev, float& mean, float& m2, float x) {
  if (nPrev == 0) {
    mean = x;
    m2 = 0.0f;
    return;
  }
  if (nPrev < 120) {
    uint16_t nNext = (uint16_t)(nPrev + 1);
    float delta = x - mean;
    mean += delta / (float)nNext;
    float delta2 = x - mean;
    m2 += delta * delta2;
  } else {
    const float alpha = 1.0f / 120.0f;
    float var = m2 / 119.0f;
    if (var < 0.0f) var = 0.0f;
    float delta = x - mean;
    mean += alpha * delta;
    float delta2 = x - mean;
    var = (1.0f - alpha) * var + alpha * delta * delta2;
    if (var < 0.0f) var = 0.0f;
    m2 = var * 119.0f;
  }
}

void intelWelfordUpdate(uint16_t& n, float& mean, float& m2, float x) {
  welfordStep(n, mean, m2, x);
  if (n < 120) n++;
}

void intelHourUpdate(HourStat& h,
                     bool hasBle,  float ble,
                     bool hasSubF, float subF,
                     bool hasSubB, float subB,
                     bool hasAud,  float aud) {
  uint16_t prevN = h.n;
  if (hasBle) welfordStep(prevN, h.meanBle, h.m2Ble, ble);
  if (hasSubF) {
    // Sub-GHz noise floor is negative dBm; 0.0f indicates unseeded modality
    if (h.meanSubFloor == 0.0f && h.m2SubFloor == 0.0f) {
      h.meanSubFloor = subF;
      h.m2SubFloor = 0.0f;
    } else {
      welfordStep(prevN, h.meanSubFloor, h.m2SubFloor, subF);
    }
  }
  if (hasSubB) {
    welfordStep(prevN, h.meanSubBursts, h.m2SubBursts, subB);
  }
  if (hasAud) {
    if (h.meanAudioDb == 0.0f && h.m2AudioDb == 0.0f) {
      h.meanAudioDb = aud;
      h.m2AudioDb = 0.0f;
    } else {
      welfordStep(prevN, h.meanAudioDb, h.m2AudioDb, aud);
    }
  }
  if (h.n < 120) h.n++;
}

// ---------- Binary store ----------
struct __attribute__((packed)) PlaceStoreHeader {
  uint32_t magic;
  uint16_t ver;
  uint16_t count;
  uint32_t payloadSize;
  uint32_t crc32;
};

size_t intelPlacesBinarySize() {
  return sizeof(PlaceStoreHeader) + (size_t)INTEL_MAX_PLACES * sizeof(PlaceProfile);
}

uint32_t intelCrc32(const uint8_t* data, size_t len) {
  uint32_t crc = 0xFFFFFFFFu;
  for (size_t i = 0; i < len; i++) {
    crc ^= data[i];
    for (int b = 0; b < 8; b++) {
      crc = (crc >> 1) ^ ((crc & 1u) ? 0xEDB88320u : 0u);
    }
  }
  return ~crc;
}

bool intelSerializePlaces(const PlaceProfile* places, int count,
                          uint8_t* outBuf, size_t outCap, size_t& outLen) {
  if (!places || !outBuf || count < 0 || count > INTEL_MAX_PLACES) return false;
  size_t payloadSz = (size_t)count * sizeof(PlaceProfile);
  size_t need = sizeof(PlaceStoreHeader) + payloadSz;
  if (outCap < need) return false;

  PlaceStoreHeader hdr;
  hdr.magic = INTEL_PLACE_STORE_MAGIC;
  hdr.ver = INTEL_PLACE_STORE_VER;
  hdr.count = (uint16_t)count;
  hdr.payloadSize = (uint32_t)payloadSz;
  hdr.crc32 = intelCrc32((const uint8_t*)places, payloadSz);

  memcpy(outBuf, &hdr, sizeof(hdr));
  if (payloadSz > 0) memcpy(outBuf + sizeof(hdr), places, payloadSz);
  outLen = need;
  return true;
}

bool intelDeserializePlaces(const uint8_t* buf, size_t len,
                            PlaceProfile* places, int maxPlaces) {
  if (!buf || !places || maxPlaces <= 0) return false;
  if (len < sizeof(PlaceStoreHeader)) return false;

  PlaceStoreHeader hdr;
  memcpy(&hdr, buf, sizeof(hdr));
  if (hdr.magic != INTEL_PLACE_STORE_MAGIC || hdr.ver != INTEL_PLACE_STORE_VER) return false;
  if (hdr.count > maxPlaces || hdr.count > INTEL_MAX_PLACES) return false;
  size_t expect = (size_t)hdr.count * sizeof(PlaceProfile);
  if (hdr.payloadSize != expect || len < sizeof(PlaceStoreHeader) + expect) return false;

  const uint8_t* payload = buf + sizeof(PlaceStoreHeader);
  if (intelCrc32(payload, expect) != hdr.crc32) return false;

  memset(places, 0, (size_t)maxPlaces * sizeof(PlaceProfile));
  if (expect > 0) memcpy(places, payload, expect);
  for (int i = 0; i < maxPlaces; i++) {
    if (places[i].used && (places[i].id == 0 || places[i].id > INTEL_MAX_PLACES)) {
      places[i].id = (uint8_t)(i + 1);
    }
    if (places[i].bssidCount > INTEL_SIG_K) places[i].bssidCount = INTEL_SIG_K;
    if (places[i].ssidCount > INTEL_MAX_SSIDS) places[i].ssidCount = INTEL_MAX_SSIDS;
    places[i].name[sizeof(places[i].name) - 1] = 0;
  }
  return true;
}
