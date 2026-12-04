// ============================================================
//  swarm.cpp — TENGEN Swarm Coordinator (TGN2 encrypted ESP-NOW
//  + legacy TGN1 Ear #2 + 5 GHz Wi-Fi offload + 3D LM trilateration).
// ============================================================
#include "swarm/swarm.h"
#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_now.h>
#include <esp_random.h>
#include <Preferences.h>
#include <math.h>
#include <algorithm>
#include "ble/ble.h"
#include "ble/devtypes.h"
#include "wifi/wifi.h"
#include "intel/intel.h"
#include "core/lang.h"
#include "core/jsonutil.h"
#include "core/timeutil.h"
#include "core/crumb.h"
#include "core/psram.h"
#include "core/radio_sched.h"

// ---------------- Wire Protocols (TGN1 legacy & TGN2 encrypted) ----------------
enum Tgn2Kind : uint8_t {
  TGN2_PAIR_REQ  = 1,
  TGN2_PAIR_ACK  = 2,
  TGN2_BLE_OBS   = 3,
  TGN2_WIFI_OBS  = 4,
  TGN2_HEARTBEAT = 5,
};

#pragma pack(push, 1)
struct EarEntryTgn1 {
  uint8_t mac[6];
  int8_t  rssi;
  uint8_t type;
};
struct EarPacketTgn1 {
  char     magic[4];   // "TGN1"
  uint8_t  nodeId;     // 1
  uint8_t  batPct;
  uint8_t  flags;
  uint8_t  count;      // 0..28
  uint32_t seq;
  EarEntryTgn1 entries[28];
};
struct AckPacketTgn1 {
  char     magic[4];   // "TGNA"
  uint8_t  channel;
  uint8_t  active;
  uint16_t matched;
};

struct Tgn2Hdr {
  char     magic[4];   // "TGN2"
  uint8_t  kind;
  uint8_t  nodeId;
  uint16_t bootId;
  uint32_t seq;
};
struct Tgn2PairReq {
  Tgn2Hdr hdr;
  uint8_t hwType;
  uint8_t roleMask;
  uint8_t batPct;
  uint8_t flags;
  char    name[16];
};
struct Tgn2PairAck {
  Tgn2Hdr hdr;
  uint8_t targetMac[6];
  uint8_t assignedId;
  uint8_t channel;
  uint8_t roleMask;
  uint8_t reserved;
  uint8_t psk[16];
};
struct Tgn2BleEntry {
  uint8_t mac[6];
  int8_t  rssi;
  uint8_t type;
  int8_t  txPwr;
};
struct Tgn2BlePacket {
  Tgn2Hdr      hdr;
  uint8_t      batPct;
  uint8_t      flags;
  uint8_t      count;    // 0..25
  uint8_t      reserved;
  Tgn2BleEntry entries[25];
};
struct Tgn2WifiEntry {
  uint8_t bssid[6];
  char    ssid[24];
  int8_t  rssi;
  uint8_t ch;
  uint8_t enc;
  uint8_t band;          // 0=2.4GHz, 1=5GHz
};
struct Tgn2WifiPacket {
  Tgn2Hdr       hdr;
  uint8_t       batPct;
  uint8_t       flags;
  uint8_t       count;   // 0..6
  uint8_t       reserved;
  Tgn2WifiEntry entries[6];
};
struct Tgn2Heartbeat {
  Tgn2Hdr  hdr;
  uint8_t  channel;
  uint8_t  active;
  uint16_t matched;
  uint8_t  assignedRole;
  uint8_t  reserved;
};
#pragma pack(pop)

// ---------------- Internal Records ----------------
struct SwarmNodeCfg {
  uint8_t  id;
  bool     paired;
  bool     legacyTgn1;
  bool     peerAdded;
  uint8_t  hwType;
  uint8_t  roleMask;
  uint8_t  mac[6];
  float    x, y, z;
  float    offsetDb;
  float    liveOfs;
  char     name[16];
  // runtime telemetry
  uint32_t seenMs;
  uint8_t  batPct;
  uint8_t  flags;
  int      linkRssi;
  uint32_t pkts;
  SwarmReplayGuard replay;
};

struct RawBleObs {
  uint8_t  mac[6];
  float    rssiS;
  uint8_t  type;
  int8_t   txPwr;
  uint32_t seenMs;
  bool     used;
};

struct SwarmTarget {
  uint32_t id;
  uint8_t  nodeMask;
  uint8_t  nodeCount;
  bool     is3d;
  uint32_t nodeSeenMs[SWARM_MAX_NODES];
  float    rF[SWARM_MAX_NODES];
  float    rVar[SWARM_MAX_NODES];
  float    rRawF[SWARM_MAX_NODES];
  int      rDisp[SWARM_MAX_NODES];
  float    targetX, targetY, targetZ;
  float    x, y, z, err;
  uint8_t  rawType;
  int8_t   txPwr;
  char     type[16];
  char     vendor[24];
  char     name[24];
  char     label[24];
  uint32_t seenMs;
};

struct RemoteWifiAp {
  uint8_t  bssid[6];
  char     ssid[25];
  int8_t   rssi;
  uint8_t  ch;
  uint8_t  enc;
  uint8_t  band;      // 0=2.4G, 1=5G
  uint8_t  srcNode;
  uint32_t seenMs;
};

static const int MAX_RAW_PER_NODE = 48;
static const int MAX_SWARM_TARGETS = 64;
static const int MAX_REMOTE_WIFI = 48;

static SwarmNodeCfg     s_nodes[SWARM_MAX_NODES];
static RawBleObs*       s_rawObs = nullptr;       // PSRAM: SWARM_MAX_NODES * MAX_RAW_PER_NODE
static int              s_rawCnt[SWARM_MAX_NODES] = {};
static SwarmTarget*     s_targets = nullptr;      // PSRAM: MAX_SWARM_TARGETS
static int              s_nTargets = 0;
static RemoteWifiAp*    s_wifiRem = nullptr;      // PSRAM: MAX_REMOTE_WIFI
static int              s_nWifiRem = 0;

static SemaphoreHandle_t s_lock = nullptr;
static bool     s_on = false;
static bool     s_ownWifi = false;
static bool     s_espNowOk = false;
static bool     s_prefsLoaded = false;

static uint8_t  s_psk[16] = {};
static uint16_t s_coordBootId = 0;
static uint32_t s_hbSeq = 0;
static float    s_baseM = 3.0f;
static float    s_pathLossN = 2.25f;
static float    s_envShift = 0.0f;
static uint32_t s_anchorId = 0;
static float    s_anchorX = 0.0f, s_anchorY = 0.8f, s_anchorZ = 0.65f;
static float    s_anchorMean = -60.0f;
static uint32_t s_pairUntilMs = 0;
static uint32_t s_hbMs = 0;
static uint32_t s_calcMs = 0;
static uint16_t s_matchedCnt = 0;
static uint32_t s_calToastMs = 0;
static char     s_calMsg[40] = "";

static bool ensurePsram() {
  if (!s_rawObs)  s_rawObs  = psAlloc<RawBleObs>((size_t)SWARM_MAX_NODES * MAX_RAW_PER_NODE);
  if (!s_targets) s_targets = psAlloc<SwarmTarget>(MAX_SWARM_TARGETS);
  if (!s_wifiRem) s_wifiRem = psAlloc<RemoteWifiAp>(MAX_REMOTE_WIFI);
  return s_rawObs && s_targets && s_wifiRem;
}

static void initDefaultNodes() {
  memset(s_nodes, 0, sizeof(s_nodes));
  const float defX[SWARM_MAX_NODES] = { -1.5f, 1.5f, -1.5f, 1.5f, 0.0f, 0.0f };
  const float defY[SWARM_MAX_NODES] = {  0.8f, 0.8f,  1.8f, 1.8f, 2.2f, 0.8f };
  const float defZ[SWARM_MAX_NODES] = {  0.0f, 0.0f,  3.0f, 3.0f, 1.5f, 3.0f };
  for (int i = 0; i < SWARM_MAX_NODES; i++) {
    s_nodes[i].id = (uint8_t)i;
    s_nodes[i].x = defX[i];
    s_nodes[i].y = defY[i];
    s_nodes[i].z = defZ[i];
    s_nodes[i].roleMask = ROLE_BLE;
    s_nodes[i].offsetDb = (i == 1) ? -6.0f : 0.0f;
    s_nodes[i].liveOfs = s_nodes[i].offsetDb;
    s_nodes[i].linkRssi = -70;
    snprintf(s_nodes[i].name, sizeof(s_nodes[i].name), i == 0 ? "CORE #0" : "EAR #%d", i);
  }
  s_nodes[0].paired = true;
  s_nodes[0].hwType = HW_TEMBED;
  s_nodes[0].roleMask = ROLE_BLE | ROLE_WIFI_24;
}

static void syncBaseCoords() {
  s_nodes[0].x = -s_baseM * 0.5f;
  s_nodes[0].z = 0.0f;
  s_nodes[1].x =  s_baseM * 0.5f;
  s_nodes[1].z = 0.0f;
}

static void loadPrefs() {
  if (s_prefsLoaded) return;
  s_prefsLoaded = true;
  initDefaultNodes();
  Preferences p;
  if (p.begin("swarm", false)) {
    if (p.getBytesLength("psk") == 16) {
      p.getBytes("psk", s_psk, 16);
    } else {
      esp_fill_random(s_psk, 16);
      p.putBytes("psk", s_psk, 16);
    }
    s_baseM = constrain(p.getFloat("base", 3.0f), 1.0f, 12.0f);
    s_pathLossN = constrain(p.getFloat("nexp", 2.25f), 1.6f, 4.0f);
    for (int i = 0; i < SWARM_MAX_NODES; i++) {
      char k[16];
      snprintf(k, sizeof(k), "n%d_on", i);
      bool hasSaved = p.isKey(k);
      if (i > 0 && hasSaved) {
        s_nodes[i].paired = p.getBool(k, false);
        snprintf(k, sizeof(k), "n%d_mac", i);
        if (p.getBytesLength(k) == 6) p.getBytes(k, s_nodes[i].mac, 6);
        snprintf(k, sizeof(k), "n%d_hw", i);  s_nodes[i].hwType = (uint8_t)p.getUChar(k, HW_M5STICKC_PLUS);
        snprintf(k, sizeof(k), "n%d_rl", i);  s_nodes[i].roleMask = (uint8_t)p.getUChar(k, ROLE_BLE);
        snprintf(k, sizeof(k), "n%d_lg", i);  s_nodes[i].legacyTgn1 = p.getBool(k, false);
        snprintf(k, sizeof(k), "n%d_nm", i);
        String nm = p.getString(k, "");
        if (nm.length()) strlcpy(s_nodes[i].name, nm.c_str(), sizeof(s_nodes[i].name));
      }
      if (hasSaved) {
        snprintf(k, sizeof(k), "n%d_x", i);   s_nodes[i].x = constrain(p.getFloat(k, s_nodes[i].x), -15.0f, 15.0f);
        snprintf(k, sizeof(k), "n%d_y", i);   s_nodes[i].y = constrain(p.getFloat(k, s_nodes[i].y), -1.0f, 6.0f);
        snprintf(k, sizeof(k), "n%d_z", i);   s_nodes[i].z = constrain(p.getFloat(k, s_nodes[i].z), -15.0f, 15.0f);
        snprintf(k, sizeof(k), "n%d_of", i);  s_nodes[i].offsetDb = constrain(p.getFloat(k, s_nodes[i].offsetDb), -25.0f, 25.0f);
        s_nodes[i].liveOfs = s_nodes[i].offsetDb;
      }
    }
    p.end();
  } else {
    esp_fill_random(s_psk, 16);
  }
  // Also inherit legacy locator base/offset on first migration if swarm wasn't configured yet
  Preferences lp;
  if (lp.begin("loc", true)) {
    if (lp.isKey("base")) {
      float lb = lp.getFloat("base", 3.0f);
      if (lb >= 1.0f && lb <= 12.0f) { s_baseM = lb; syncBaseCoords(); }
    }
    if (lp.isKey("ofs") && !s_nodes[1].paired) {
      int lofs = lp.getInt("ofs", 6);
      s_nodes[1].offsetDb = constrain((float)(-lofs), -25.0f, 25.0f);
      s_nodes[1].liveOfs = s_nodes[1].offsetDb;
    }
    lp.end();
  }
}

static void savePrefs() {
  Preferences p;
  if (!p.begin("swarm", false)) return;
  p.putBytes("psk", s_psk, 16);
  p.putFloat("base", s_baseM);
  p.putFloat("nexp", s_pathLossN);
  for (int i = 0; i < SWARM_MAX_NODES; i++) {
    char k[16];
    snprintf(k, sizeof(k), "n%d_on", i);  p.putBool(k, s_nodes[i].paired);
    snprintf(k, sizeof(k), "n%d_mac", i); p.putBytes(k, s_nodes[i].mac, 6);
    snprintf(k, sizeof(k), "n%d_hw", i);  p.putUChar(k, s_nodes[i].hwType);
    snprintf(k, sizeof(k), "n%d_rl", i);  p.putUChar(k, s_nodes[i].roleMask);
    snprintf(k, sizeof(k), "n%d_lg", i);  p.putBool(k, s_nodes[i].legacyTgn1);
    snprintf(k, sizeof(k), "n%d_nm", i);  p.putString(k, s_nodes[i].name);
    snprintf(k, sizeof(k), "n%d_x", i);   p.putFloat(k, s_nodes[i].x);
    snprintf(k, sizeof(k), "n%d_y", i);   p.putFloat(k, s_nodes[i].y);
    snprintf(k, sizeof(k), "n%d_z", i);   p.putFloat(k, s_nodes[i].z);
    snprintf(k, sizeof(k), "n%d_of", i);  p.putFloat(k, s_nodes[i].offsetDb);
  }
  p.end();
}

static float txRefForType(uint8_t rawType) {
  switch (rawType) {
    case T_COMPUTER:
    case T_TV:      return -55.0f;
    case T_PHONE:   return -58.5f;
    case T_AUDIO:   return -61.5f;
    case T_WATCH:   return -63.0f;
    case T_TRACKER: return -62.5f;
    default:        return -59.0f;
  }
}

static float effTxRef(uint8_t rawType, int8_t txPwr) {
  float ref = txRefForType(rawType);
  if (txPwr >= -40 && txPwr <= 20) ref += constrain((float)txPwr * 0.25f, -3.0f, 3.0f);
  return ref;
}

static void kalmanRssi(float& est, float& var, float meas) {
  if (var <= 0.0f) { est = meas; var = 3.0f; return; }
  float diff = meas - est;
  float Q = 0.06f;
  float R = (diff < -6.0f) ? 32.0f : (diff < -2.0f) ? 12.0f : 6.5f;
  var += Q;
  float K = var / (var + R);
  est += K * diff;
  var = (1.0f - K) * var;
}

static void ensureEncryptedPeer(int nodeIdx) {
  if (!s_espNowOk || nodeIdx < 1 || nodeIdx >= SWARM_MAX_NODES) return;
  SwarmNodeCfg& n = s_nodes[nodeIdx];
  if (!n.paired || n.legacyTgn1) return;
  if (!(n.mac[0] | n.mac[1] | n.mac[2] | n.mac[3] | n.mac[4] | n.mac[5])) return;
  esp_now_peer_info_t p{};
  memcpy(p.peer_addr, n.mac, 6);
  p.channel = 0;
  p.encrypt = true;
  memcpy(p.lmk, s_psk, 16);
  if (esp_now_is_peer_exist(n.mac)) esp_now_del_peer(n.mac);
  if (esp_now_add_peer(&p) == ESP_OK) n.peerAdded = true;
}

static int findNodeByMac(const uint8_t mac[6]) {
  for (int i = 1; i < SWARM_MAX_NODES; i++) {
    if (s_nodes[i].paired && memcmp(s_nodes[i].mac, mac, 6) == 0) return i;
  }
  return -1;
}

static void upsertBleObs(int nodeIdx, const uint8_t mac[6], float rssi, uint8_t type, int8_t txPwr, uint32_t now) {
  if (!s_rawObs || nodeIdx < 1 || nodeIdx >= SWARM_MAX_NODES) return;
  if (rssi >= 0.0f || rssi < -110.0f) return;
  RawBleObs* base = s_rawObs + nodeIdx * MAX_RAW_PER_NODE;
  int& cnt = s_rawCnt[nodeIdx];
  int idx = -1;
  for (int k = 0; k < cnt; k++) {
    if (memcmp(base[k].mac, mac, 6) == 0) { idx = k; break; }
  }
  if (idx >= 0) {
    float alpha = (rssi >= base[idx].rssiS) ? 0.45f : (rssi < base[idx].rssiS - 7.0f ? 0.12f : 0.25f);
    base[idx].rssiS += (rssi - base[idx].rssiS) * alpha;
    if (type) base[idx].type = type;
    if (txPwr != 127) base[idx].txPwr = txPwr;
    base[idx].seenMs = now;
  } else if (cnt < MAX_RAW_PER_NODE) {
    RawBleObs& nr = base[cnt++];
    memcpy(nr.mac, mac, 6);
    nr.rssiS = rssi;
    nr.type = type;
    nr.txPwr = txPwr;
    nr.seenMs = now;
  }
}

static void upsertWifiRemote(uint8_t srcNode, const Tgn2WifiEntry& e, uint32_t now) {
  if (!s_wifiRem || e.rssi >= 0 || e.rssi < -105) return;
  int idx = -1;
  for (int i = 0; i < s_nWifiRem; i++) {
    if (memcmp(s_wifiRem[i].bssid, e.bssid, 6) == 0) { idx = i; break; }
  }
  if (idx < 0) {
    if (s_nWifiRem >= MAX_REMOTE_WIFI) return;
    idx = s_nWifiRem++;
    memset(&s_wifiRem[idx], 0, sizeof(RemoteWifiAp));
    memcpy(s_wifiRem[idx].bssid, e.bssid, 6);
  }
  RemoteWifiAp& ap = s_wifiRem[idx];
  memcpy(ap.ssid, e.ssid, 24);
  ap.ssid[24] = 0;
  ap.rssi = e.rssi;
  ap.ch = e.ch;
  ap.enc = e.enc;
  ap.band = e.band;
  ap.srcNode = srcNode;
  ap.seenMs = now;
}

static void onEspNowRecv(const esp_now_recv_info_t* info, const uint8_t* data, int len) {
  if (!data || len < 12 || !info || !info->src_addr) return;
  uint32_t now = millis();
  const uint8_t* srcMac = info->src_addr;

  // Legacy TGN1 Ear #2 compatibility (unencrypted, mapped to Node #1)
  if (len >= 12 && memcmp(data, "TGN1", 4) == 0) {
    const EarPacketTgn1* pkt = (const EarPacketTgn1*)data;
    int cnt = min<int>(pkt->count, 28);
    if (len < 12 + cnt * (int)sizeof(EarEntryTgn1)) return;
    if (!s_lock || xSemaphoreTake(s_lock, pdMS_TO_TICKS(10)) != pdTRUE) return;
    SwarmNodeCfg& n1 = s_nodes[1];
    n1.paired = true;
    n1.legacyTgn1 = true;
    n1.hwType = HW_M5STICKC_PLUS;
    n1.roleMask = ROLE_BLE;
    memcpy(n1.mac, srcMac, 6);
    n1.seenMs = now ? now : 1;
    n1.batPct = pkt->batPct;
    n1.flags = pkt->flags;
    n1.pkts++;
    if (info->rx_ctrl) n1.linkRssi = (n1.linkRssi * 3 + info->rx_ctrl->rssi) / 4;
    for (int i = 0; i < cnt; i++) {
      upsertBleObs(1, pkt->entries[i].mac, (float)pkt->entries[i].rssi, pkt->entries[i].type, 127, now);
    }
    xSemaphoreGive(s_lock);
    return;
  }

  // TGN2 Encrypted Swarm Mesh
  if (len < (int)sizeof(Tgn2Hdr) || memcmp(data, "TGN2", 4) != 0) return;
  const Tgn2Hdr* hdr = (const Tgn2Hdr*)data;

  // Pairing request (allowed only inside active pairing window)
  if (hdr->kind == TGN2_PAIR_REQ && len >= (int)sizeof(Tgn2PairReq)) {
    if (!s_pairUntilMs || msSince(now, s_pairUntilMs) < 0x80000000UL && now > s_pairUntilMs) return;
    if (now > s_pairUntilMs) return;
    const Tgn2PairReq* req = (const Tgn2PairReq*)data;
    if (!s_lock || xSemaphoreTake(s_lock, pdMS_TO_TICKS(15)) != pdTRUE) return;
    int slot = findNodeByMac(srcMac);
    if (slot < 0) {
      for (int i = 1; i < SWARM_MAX_NODES; i++) {
        if (!s_nodes[i].paired) { slot = i; break; }
      }
    }
    if (slot >= 1 && slot < SWARM_MAX_NODES) {
      SwarmNodeCfg& nd = s_nodes[slot];
      nd.paired = true;
      nd.legacyTgn1 = false;
      nd.peerAdded = false;
      memcpy(nd.mac, srcMac, 6);
      nd.hwType = req->hwType;
      nd.roleMask = req->roleMask ? req->roleMask : ROLE_BLE;
      nd.batPct = req->batPct;
      nd.flags = req->flags;
      nd.seenMs = now ? now : 1;
      nd.replay.reset();
      if (req->name[0]) {
        memcpy(nd.name, req->name, 15);
        nd.name[15] = 0;
      }
      savePrefs();
      ensureEncryptedPeer(slot);

      Tgn2PairAck ack{};
      memcpy(ack.hdr.magic, "TGN2", 4);
      ack.hdr.kind = TGN2_PAIR_ACK;
      ack.hdr.nodeId = 0;
      ack.hdr.bootId = (uint16_t)s_coordBootId;
      ack.hdr.seq = ++s_hbSeq;
      memcpy(ack.targetMac, srcMac, 6);
      ack.assignedId = (uint8_t)slot;
      ack.channel = 6;
      ack.roleMask = nd.roleMask;
      memcpy(ack.psk, s_psk, 16);
      uint8_t bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
      esp_now_send(bcast, (const uint8_t*)&ack, sizeof(ack));
    }
    xSemaphoreGive(s_lock);
    return;
  }

  // Telemetry packets require a paired TGN2 node + replay guard
  if (!s_lock || xSemaphoreTake(s_lock, pdMS_TO_TICKS(10)) != pdTRUE) return;
  int nodeIdx = findNodeByMac(srcMac);
  if (nodeIdx < 1 || nodeIdx >= SWARM_MAX_NODES || s_nodes[nodeIdx].legacyTgn1) {
    xSemaphoreGive(s_lock);
    return;
  }
  SwarmNodeCfg& nd = s_nodes[nodeIdx];
  if (!nd.replay.accept(hdr->bootId, hdr->seq)) {
    xSemaphoreGive(s_lock);
    return;
  }
  nd.seenMs = now ? now : 1;
  nd.pkts++;
  if (info->rx_ctrl) nd.linkRssi = (nd.linkRssi * 3 + info->rx_ctrl->rssi) / 4;

  if (hdr->kind == TGN2_BLE_OBS && len >= 16) {
    const Tgn2BlePacket* bp = (const Tgn2BlePacket*)data;
    int cnt = min<int>(bp->count, 25);
    if (len >= 16 + cnt * (int)sizeof(Tgn2BleEntry)) {
      nd.batPct = bp->batPct;
      nd.flags = bp->flags;
      for (int i = 0; i < cnt; i++) {
        upsertBleObs(nodeIdx, bp->entries[i].mac, (float)bp->entries[i].rssi,
                     bp->entries[i].type, bp->entries[i].txPwr, now);
      }
    }
  } else if (hdr->kind == TGN2_WIFI_OBS && len >= 16) {
    const Tgn2WifiPacket* wp = (const Tgn2WifiPacket*)data;
    int cnt = min<int>(wp->count, 6);
    if (len >= 16 + cnt * (int)sizeof(Tgn2WifiEntry)) {
      nd.batPct = wp->batPct;
      nd.flags = wp->flags;
      for (int i = 0; i < cnt; i++) {
        upsertWifiRemote((uint8_t)nodeIdx, wp->entries[i], now);
      }
    }
  }
  xSemaphoreGive(s_lock);
}

static void initEspNow() {
  if (s_espNowOk) return;
  if (esp_now_init() != ESP_OK) return;
  esp_now_set_pmk(s_psk);
  esp_now_register_recv_cb(onEspNowRecv);
  esp_now_peer_info_t peer{};
  memset(peer.peer_addr, 0xFF, 6);
  peer.channel = 0;
  peer.encrypt = false;
  esp_now_add_peer(&peer);
  s_espNowOk = true;
  for (int i = 1; i < SWARM_MAX_NODES; i++) ensureEncryptedPeer(i);
}

static void stopEspNow() {
  if (!s_espNowOk) return;
  esp_now_unregister_recv_cb();
  esp_now_deinit();
  s_espNowOk = false;
  for (int i = 1; i < SWARM_MAX_NODES; i++) s_nodes[i].peerAdded = false;
}

void swarmBegin() {
  if (!s_lock) s_lock = xSemaphoreCreateMutex();
  if (!s_coordBootId) s_coordBootId = (uint16_t)(esp_random() & 0xFFFFu);
  loadPrefs();
  ensurePsram();
}

void swarmStart() {
  swarmBegin();
  if (s_on) return;
  crumb("swarm start");
  wifi_mode_t m = WiFi.getMode();
  if (m == WIFI_OFF) {
    wifiRadioOff();
    WiFi.mode(WIFI_STA);
    esp_wifi_set_promiscuous(true);
    esp_wifi_set_channel(6, WIFI_SECOND_CHAN_NONE);
    esp_wifi_set_promiscuous(false);
    s_ownWifi = true;
  } else {
    esp_wifi_scan_stop();
    WiFi.scanDelete();
    esp_wifi_set_channel(6, WIFI_SECOND_CHAN_NONE);
    s_ownWifi = false;
  }
  esp_wifi_set_ps(WIFI_PS_NONE);
  esp_wifi_set_max_tx_power(78);
  initEspNow();
  radioLease(RC_LOCATOR, R_ESPNOW | R_BLE, RP_REALTIME);
  radioSchedTick(millis());
  bleLocatorBoost(true);
  s_on = true;
}

void swarmStop() {
  if (!s_on) return;
  crumb("swarm stop");
  stopEspNow();
  bleLocatorBoost(false);
  radioRelease(RC_LOCATOR);
  radioSchedTick(millis());
  if (s_ownWifi) {
    WiFi.mode(WIFI_OFF);
    s_ownWifi = false;
  }
  s_on = false;
}

bool swarmActive() { return s_on; }

void swarmSetBase(float meters) {
  loadPrefs();
  s_baseM = constrain(meters, 1.0f, 12.0f);
  syncBaseCoords();
  savePrefs();
}
float swarmGetBase()      { loadPrefs(); return s_baseM; }
int   swarmGetOffset()    { loadPrefs(); return (int)lroundf(-s_nodes[1].offsetDb); }
float swarmGetPathLossN() { loadPrefs(); return s_pathLossN; }

void swarmStartPair(uint32_t durationMs) {
  uint32_t now = millis();
  s_pairUntilMs = now + constrain(durationMs, 5000u, 120000u);
  snprintf(s_calMsg, sizeof(s_calMsg), "%s", L("PAIRING WINDOW 30S", "ПОИСК УЗЛОВ 30 С"));
  s_calToastMs = now;
}

uint32_t swarmPairRemSec(uint32_t now) {
  if (!s_pairUntilMs || now >= s_pairUntilMs) return 0;
  return (s_pairUntilMs - now + 999) / 1000;
}

bool swarmSetNode(int id, float x, float y, float z, uint8_t roleMask, const char* name) {
  loadPrefs();
  if (id < 0 || id >= SWARM_MAX_NODES) return false;
  SwarmNodeCfg& n = s_nodes[id];
  n.x = constrain(x, -15.0f, 15.0f);
  n.y = constrain(y, -1.0f, 6.0f);
  n.z = constrain(z, -15.0f, 15.0f);
  if (roleMask) n.roleMask = roleMask;
  if (name && name[0]) strlcpy(n.name, name, sizeof(n.name));
  if (id == 0 || id == 1) {
    s_baseM = constrain(hypotf(s_nodes[1].x - s_nodes[0].x, s_nodes[1].z - s_nodes[0].z), 1.0f, 12.0f);
  }
  savePrefs();
  return true;
}

bool swarmUnpairNode(int id) {
  loadPrefs();
  if (id < 1 || id >= SWARM_MAX_NODES) return false;
  if (s_espNowOk && s_nodes[id].peerAdded) esp_now_del_peer(s_nodes[id].mac);
  s_nodes[id].paired = false;
  s_nodes[id].legacyTgn1 = false;
  s_nodes[id].peerAdded = false;
  memset(s_nodes[id].mac, 0, 6);
  s_nodes[id].seenMs = 0;
  s_rawCnt[id] = 0;
  savePrefs();
  return true;
}

bool swarmCalibrate(String& out, uint32_t targetId,
                    bool hasRef, float refX, float refY, float refZ) {
  loadPrefs();
  if (!s_targets || s_nTargets <= 0) {
    snprintf(s_calMsg, sizeof(s_calMsg), "%s", L("NEED 2+ NODES + PHONE", "НУЖНЫ 2+ УЗЛА И ТЕЛЕФОН"));
    s_calToastMs = millis();
    out = "{\"ok\":false,\"err\":\"no targets\"}";
    return false;
  }

  int bestIdx = -1;
  float bestScore = -9999.0f;
  for (int i = 0; i < s_nTargets; i++) {
    const SwarmTarget& t = s_targets[i];
    if (t.nodeCount < 2) continue;
    if (targetId != 0 && t.id == targetId) { bestIdx = i; break; }
    float typeBonus = (t.rawType == T_PHONE) ? 14.0f : (t.rawType == T_COMPUTER || t.rawType == T_TV ? -8.0f : 0.0f);
    float sumR = 0.0f;
    for (int u = 0; u < SWARM_MAX_NODES; u++) {
      if (t.nodeMask & (1u << u)) sumR += t.rRawF[u];
    }
    float score = (sumR / t.nodeCount) + t.nodeCount * 10.0f + typeBonus;
    if (score > bestScore) { bestScore = score; bestIdx = i; }
  }
  if (bestIdx < 0) {
    snprintf(s_calMsg, sizeof(s_calMsg), "%s", L("NEED 2+ NODES + PHONE", "НУЖНЫ 2+ УЗЛА И ТЕЛЕФОН"));
    s_calToastMs = millis();
    out = "{\"ok\":false,\"err\":\"no shared device heard by 2+ nodes\"}";
    return false;
  }

  SwarmTarget& b = s_targets[bestIdx];
  float ax = refX, ay = refY, az = refZ;
  if (!hasRef) {
    float txRef = effTxRef(b.rawType, b.txPwr);
    float dEst = constrain(powf(10.0f, (txRef - b.rF[0]) / (10.0f * s_pathLossN)), 0.35f, 6.0f);
    float halfD = max(1.0f, s_baseM) * 0.5f;
    ax = 0.0f;
    ay = s_nodes[0].y;
    az = (dEst > halfD) ? sqrtf(dEst * dEst - halfD * halfD) : (0.35f + dEst * 0.25f);
    az = constrain(az, 0.35f, 2.2f);
  }

  CalibSample samples[SWARM_MAX_NODES];
  int ns = 0;
  for (int u = 0; u < SWARM_MAX_NODES; u++) {
    if (b.nodeMask & (1u << u)) {
      samples[ns++] = { (uint8_t)u, s_nodes[u].x, s_nodes[u].y, s_nodes[u].z, ax, ay, az, b.rRawF[u] };
    }
  }
  float refDb = effTxRef(b.rawType, b.txPwr);
  CalibResult cr = calibrateSwarmNodes(samples, ns, refDb, s_pathLossN);
  if (!cr.ok) {
    out = "{\"ok\":false,\"err\":\"calibration failed\"}";
    return false;
  }

  // Normalize offsets relative to Coordinator (Node 0) so Node 0 offset stays 0 dB
  float ofs0 = cr.nodeValid[0] ? cr.nodeOffsetDb[0] : 0.0f;
  for (int u = 0; u < SWARM_MAX_NODES; u++) {
    if (cr.nodeValid[u]) {
      s_nodes[u].offsetDb = constrain(cr.nodeOffsetDb[u] - ofs0, -25.0f, 25.0f);
      s_nodes[u].liveOfs = s_nodes[u].offsetDb;
    }
  }
  s_pathLossN = cr.pathLossN;
  s_envShift = 0.0f;
  s_anchorId = b.id;
  s_anchorX = ax; s_anchorY = ay; s_anchorZ = az;
  s_anchorMean = b.rRawF[0];
  savePrefs();

  for (int i = 0; i < s_nTargets; i++) {
    for (int u = 0; u < SWARM_MAX_NODES; u++) {
      if (s_targets[i].nodeMask & (1u << u)) {
        s_targets[i].rF[u] = constrain(s_targets[i].rRawF[u] - s_nodes[u].liveOfs, -105.0f, -25.0f);
        s_targets[i].rDisp[u] = (int)lroundf(s_targets[i].rF[u]);
        s_targets[i].rVar[u] = 2.0f;
      }
    }
    s_targets[i].targetZ = 0.0f;
  }

  int ofs1 = (int)lroundf(-s_nodes[1].offsetDb);
  snprintf(s_calMsg, sizeof(s_calMsg), L("CAL OK: %+d dB", "КАЛИБРОВКА: %+d дБ"), ofs1);
  s_calToastMs = millis();
  out = "{\"ok\":true,\"ofs\":"; out += ofs1;
  out += ",\"nExp\":"; out += String(s_pathLossN, 2);
  out += ",\"dev\":"; jsonStr(out, b.label[0] ? b.label : (b.name[0] ? b.name : b.type));
  out += '}';
  return true;
}

static void recomputeSwarm(uint32_t now) {
  if (!ensurePsram()) return;
  if (!s_lock || xSemaphoreTake(s_lock, pdMS_TO_TICKS(15)) != pdTRUE) return;

  // 1. Prune stale remote BLE & Wi-Fi entries and snapshot matched IDs
  struct RemoteMatch { uint32_t id; uint8_t nodeIdx; float rssiS; uint8_t type; int8_t txPwr; uint8_t mac[6]; bool used; };
  static RemoteMatch* s_matches = nullptr;
  if (!s_matches) s_matches = psAlloc<RemoteMatch>(SWARM_MAX_NODES * MAX_RAW_PER_NODE);
  int nMatches = 0;

  for (int u = 1; u < SWARM_MAX_NODES; u++) {
    RawBleObs* base = s_rawObs + u * MAX_RAW_PER_NODE;
    int w = 0;
    for (int i = 0; i < s_rawCnt[u]; i++) {
      if (msSince(now, base[i].seenMs) < 12000) base[w++] = base[i];
    }
    s_rawCnt[u] = w;
    for (int i = 0; i < w && s_matches; i++) {
      uint32_t entId = 0;
      if (!bleMatchMac(base[i].mac, entId)) {
        uint32_t h = 2166136261u;
        for (int b = 0; b < 6; b++) h = (h ^ base[i].mac[b]) * 16777619u;
        entId = 0x80000000u | (h & 0x7FFFFFFFu);
      }
      RemoteMatch& rm = s_matches[nMatches++];
      rm.id = entId; rm.nodeIdx = (uint8_t)u; rm.rssiS = base[i].rssiS;
      rm.type = base[i].type; rm.txPwr = base[i].txPwr;
      memcpy(rm.mac, base[i].mac, 6);
      rm.used = false;
    }
  }

  // Prune stale remote Wi-Fi APs (> 60 s)
  int ww = 0;
  for (int i = 0; i < s_nWifiRem; i++) {
    if (msSince(now, s_wifiRem[i].seenMs) < 60000) s_wifiRem[ww++] = s_wifiRem[i];
  }
  s_nWifiRem = ww;
  xSemaphoreGive(s_lock);

  // 2. Update from Core #0 local BLE scanner table
  struct SeenCtx { uint32_t now; } ctx = { now };
  bleForEachEnt([](uint32_t id, float rssiF, uint8_t rawType, const char* typeStr,
                   const char* vendor, const char* name, const char* label, int8_t txPwr, void* vctx) {
    SeenCtx* c = (SeenCtx*)vctx;
    int idx = -1;
    for (int i = 0; i < s_nTargets; i++) if (s_targets[i].id == id) { idx = i; break; }
    if (idx < 0) {
      if (s_nTargets >= MAX_SWARM_TARGETS) return;
      idx = s_nTargets++;
      memset(&s_targets[idx], 0, sizeof(SwarmTarget));
      s_targets[idx].id = id;
      s_targets[idx].txPwr = 127;
      s_targets[idx].x = s_nodes[0].x * 0.5f;
      s_targets[idx].y = s_nodes[0].y;
      s_targets[idx].z = 1.5f;
      s_targets[idx].err = 1.5f;
    }
    SwarmTarget& t = s_targets[idx];
    t.nodeMask |= 1u;
    t.nodeSeenMs[0] = c->now;
    t.rRawF[0] = rssiF;
    kalmanRssi(t.rF[0], t.rVar[0], rssiF);
    t.rDisp[0] = (int)lroundf(t.rF[0]);
    t.rawType = rawType;
    if (txPwr != 127) t.txPwr = txPwr;
    strlcpy(t.type, typeStr ? typeStr : "device", sizeof(t.type));
    strlcpy(t.vendor, vendor ? vendor : "", sizeof(t.vendor));
    strlcpy(t.name, name ? name : "", sizeof(t.name));
    strlcpy(t.label, label ? label : "", sizeof(t.label));
    t.seenMs = c->now;
  }, &ctx);

  // 3. Merge remote node observations (nodes 1..5)
  for (int k = 0; k < nMatches && s_matches; k++) {
    RemoteMatch& rm = s_matches[k];
    uint8_t u = rm.nodeIdx;
    int idx = -1;
    for (int i = 0; i < s_nTargets; i++) if (s_targets[i].id == rm.id) { idx = i; break; }
    if (idx < 0) {
      if (s_nTargets >= MAX_SWARM_TARGETS) continue;
      idx = s_nTargets++;
      memset(&s_targets[idx], 0, sizeof(SwarmTarget));
      s_targets[idx].id = rm.id;
      s_targets[idx].txPwr = 127;
      s_targets[idx].x = s_nodes[u].x;
      s_targets[idx].y = s_nodes[u].y;
      s_targets[idx].z = 1.5f;
      s_targets[idx].err = 1.8f;
    }
    SwarmTarget& t = s_targets[idx];
    t.nodeMask |= (uint8_t)(1u << u);
    t.nodeSeenMs[u] = now;
    t.rRawF[u] = rm.rssiS;
    float calR = constrain(rm.rssiS - s_nodes[u].liveOfs, -105.0f, -25.0f);
    kalmanRssi(t.rF[u], t.rVar[u], calR);
    t.rDisp[u] = (int)lroundf(t.rF[u]);
    if (!t.rawType && rm.type) t.rawType = rm.type;
    if (t.txPwr == 127 && rm.txPwr != 127) t.txPwr = rm.txPwr;
    if (!t.type[0] || !strcmp(t.type, "unknown")) strlcpy(t.type, typeName(t.rawType), sizeof(t.type));
    if (!t.name[0]) snprintf(t.name, sizeof(t.name), "EAR %02X:%02X", rm.mac[5], rm.mac[4]);
    t.seenMs = now;
  }

  // Expire per-node locks (> 6.5 s) and targets (> 4 s)
  int nw = 0;
  for (int i = 0; i < s_nTargets; i++) {
    SwarmTarget& t = s_targets[i];
    if (msSince(now, t.seenMs) > 4000) continue;
    uint8_t mask = 0, cnt = 0;
    for (int u = 0; u < SWARM_MAX_NODES; u++) {
      if ((t.nodeMask & (1u << u)) && msSince(now, t.nodeSeenMs[u]) <= 6500) {
        mask |= (uint8_t)(1u << u);
        cnt++;
      }
    }
    if (!cnt) continue;
    t.nodeMask = mask;
    t.nodeCount = cnt;
    s_targets[nw++] = t;
  }
  s_nTargets = nw;

  std::sort(s_targets, s_targets + s_nTargets, [](const SwarmTarget& a, const SwarmTarget& b) {
    return a.id < b.id;
  });

  // 4. Static Reference Anchor live drift compensation
  if (s_anchorId != 0) {
    for (int i = 0; i < s_nTargets; i++) {
      const SwarmTarget& an = s_targets[i];
      if (an.id == s_anchorId && (an.nodeMask & 1u) && an.nodeCount >= 2) {
        for (int u = 1; u < SWARM_MAX_NODES; u++) {
          if (an.nodeMask & (1u << u)) {
            float measOfs = constrain(an.rRawF[u] - an.rF[0], s_nodes[u].offsetDb - 6.0f, s_nodes[u].offsetDb + 6.0f);
            s_nodes[u].liveOfs += (measOfs - s_nodes[u].liveOfs) * 0.04f;
          }
        }
        float measShift = constrain(an.rF[0] - s_anchorMean, -4.5f, 4.5f);
        s_envShift += (measShift - s_envShift) * 0.04f;
        break;
      }
    }
  }

  // 5. Solve 1..6 node 2D/3D positions via trilaterateSwarm
  static float rawTx[MAX_SWARM_TARGETS], rawTy[MAX_SWARM_TARGETS], rawTz[MAX_SWARM_TARGETS], rawErr[MAX_SWARM_TARGETS];
  uint16_t matched = 0;
  for (int i = 0; i < s_nTargets; i++) {
    SwarmTarget& t = s_targets[i];
    float idPhase = ((t.id * 2654435761u) % 1000) / 1000.0f;
    if (s_anchorId != 0 && t.id == s_anchorId && t.nodeCount >= 2) {
      matched++;
      rawTx[i] = s_anchorX; rawTy[i] = s_anchorY; rawTz[i] = s_anchorZ;
      rawErr[i] = 0.15f;
      t.is3d = false;
      continue;
    }

    AnchorObs obs[SWARM_MAX_NODES];
    int nObs = 0;
    for (int u = 0; u < SWARM_MAX_NODES; u++) {
      if (!(t.nodeMask & (1u << u))) continue;
      float rAdj = t.rF[u] - s_envShift;
      float w = (u == 0) ? 1.15f : 1.0f;
      obs[nObs++] = { s_nodes[u].x, s_nodes[u].y, s_nodes[u].z, rAdj, w, s_pathLossN };
    }
    if (nObs >= 2) matched++;
    float txRef = effTxRef(t.rawType, t.txPwr);
    TrilatResult tr = trilaterateSwarm(obs, nObs, txRef, s_pathLossN, s_nodes[0].y);
    t.is3d = tr.is3d;
    rawTx[i] = tr.x + (idPhase - 0.5f) * 0.08f;
    rawTy[i] = tr.y;
    rawTz[i] = max(0.20f, tr.z + (idPhase - 0.5f) * 0.08f);
    rawErr[i] = tr.errM;
  }
  s_matchedCnt = matched;

  // 6. Deterministic de-clustering & spatial deadband hysteresis
  const float D = max(1.0f, s_baseM);
  const float minSep = constrain(D * 0.14f, 0.32f, 0.52f);
  for (int pass = 0; pass < 2; pass++) {
    for (int i = 0; i < s_nTargets; i++) {
      for (int j = i + 1; j < s_nTargets; j++) {
        float dx = rawTx[j] - rawTx[i];
        float dz = rawTz[j] - rawTz[i];
        float dist = hypotf(dx, dz);
        if (dist < minSep) {
          float push = (minSep - dist) * 0.42f;
          float ang = (dist > 0.02f) ? atan2f(dz, dx) : (((s_targets[i].id ^ s_targets[j].id) % 360) * 0.017453f);
          float px = cosf(ang) * push, pz = sinf(ang) * push;
          bool pinI = (s_anchorId != 0 && s_targets[i].id == s_anchorId);
          bool pinJ = (s_anchorId != 0 && s_targets[j].id == s_anchorId);
          if (!pinI) { rawTx[i] -= px * (pinJ ? 1.8f : 1.0f); rawTz[i] = max(0.20f, rawTz[i] - pz * (pinJ ? 1.8f : 1.0f)); }
          if (!pinJ) { rawTx[j] += px * (pinI ? 1.8f : 1.0f); rawTz[j] = max(0.20f, rawTz[j] + pz * (pinI ? 1.8f : 1.0f)); }
        }
      }
    }
  }

  const float deadbandM = constrain(D * 0.14f, 0.25f, 0.45f);
  for (int i = 0; i < s_nTargets; i++) {
    SwarmTarget& t = s_targets[i];
    if (s_anchorId != 0 && t.id == s_anchorId && t.nodeCount >= 2) {
      t.targetX = t.x = s_anchorX;
      t.targetY = t.y = s_anchorY;
      t.targetZ = t.z = s_anchorZ;
      t.err = 0.15f;
      continue;
    }
    if (t.targetZ <= 0.01f) {
      t.targetX = t.x = rawTx[i];
      t.targetY = t.y = rawTy[i];
      t.targetZ = t.z = rawTz[i];
      t.err = rawErr[i];
      continue;
    }
    float jump = hypotf(rawTx[i] - t.targetX, rawTz[i] - t.targetZ);
    if (jump > deadbandM) {
      float kT = min(0.55f, (jump - deadbandM) / (deadbandM * 2.5f));
      t.targetX += (rawTx[i] - t.targetX) * kT;
      t.targetY += (rawTy[i] - t.targetY) * kT;
      t.targetZ += (rawTz[i] - t.targetZ) * kT;
    } else {
      t.targetX += (rawTx[i] - t.targetX) * 0.02f;
      t.targetY += (rawTy[i] - t.targetY) * 0.02f;
      t.targetZ += (rawTz[i] - t.targetZ) * 0.02f;
    }
    t.x += (t.targetX - t.x) * 0.15f;
    t.y += (t.targetY - t.y) * 0.15f;
    t.z += (t.targetZ - t.z) * 0.15f;
    t.err += (rawErr[i] - t.err) * 0.15f;
  }

  // Sort for display: multi-node locks first, then strongest RSSI
  std::sort(s_targets, s_targets + s_nTargets, [](const SwarmTarget& a, const SwarmTarget& b) {
    auto bestR = [](const SwarmTarget& x) {
      float best = -110.0f;
      for (int u = 0; u < SWARM_MAX_NODES; u++) if (x.nodeMask & (1u << u)) best = max(best, x.rF[u]);
      return x.nodeCount * 200.0f + best;
    };
    return bestR(a) > bestR(b);
  });

  // Feed remote 5GHz/2.4GHz Wi-Fi APs to Intel Engine when fresh
  if (s_nWifiRem > 0) {
    IntelWifiAp iw[32];
    int iwN = min(s_nWifiRem, 32);
    for (int i = 0; i < iwN; i++) {
      memcpy(iw[i].bssid, s_wifiRem[i].bssid, 6);
      strlcpy(iw[i].ssid, s_wifiRem[i].ssid, sizeof(iw[i].ssid));
      iw[i].rssi = s_wifiRem[i].rssi;
      iw[i].enc = s_wifiRem[i].enc;
      iw[i].hotspot = false;
    }
    intelFeedWifi(iw, iwN);
  }
}

void swarmTick(uint32_t now) {
  if (!s_on) return;
  if (msSince(now, s_calcMs) >= 200) {
    s_calcMs = now;
    recomputeSwarm(now);
  }
  if (s_espNowOk && msSince(now, s_hbMs) >= 600) {
    s_hbMs = now;
    // Legacy TGNA broadcast/unicast if Node #1 is TGN1 (or unpaired for backward compat)
    if (!s_nodes[1].paired || s_nodes[1].legacyTgn1) {
      AckPacketTgn1 ack = { {'T', 'G', 'N', 'A'}, 6, 1, s_matchedCnt };
      uint8_t bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
      esp_now_send(bcast, (const uint8_t*)&ack, sizeof(ack));
    }
    // Encrypted TGN2 heartbeat to paired TGN2 nodes
    for (int i = 1; i < SWARM_MAX_NODES; i++) {
      if (!s_nodes[i].paired || s_nodes[i].legacyTgn1) continue;
      if (!s_nodes[i].peerAdded) ensureEncryptedPeer(i);
      if (!s_nodes[i].peerAdded) continue;
      Tgn2Heartbeat hb{};
      memcpy(hb.hdr.magic, "TGN2", 4);
      hb.hdr.kind = TGN2_HEARTBEAT;
      hb.hdr.nodeId = 0;
      hb.hdr.bootId = s_coordBootId;
      hb.hdr.seq = ++s_hbSeq;
      hb.channel = 6;
      hb.active = 1;
      hb.matched = s_matchedCnt;
      hb.assignedRole = s_nodes[i].roleMask;
      esp_now_send(s_nodes[i].mac, (const uint8_t*)&hb, sizeof(hb));
    }
  }
}

// ---------------- JSON Serialization & View Helpers ----------------
int swarmOnlineCount(uint32_t now) {
  int c = 1; // Core #0
  for (int i = 1; i < SWARM_MAX_NODES; i++) {
    if (s_nodes[i].seenMs && msSince(now, s_nodes[i].seenMs) < 10000) c++;
  }
  return c;
}

int swarmWifi5gCount(uint32_t now) {
  int c = 0;
  if (!s_wifiRem) return 0;
  if (s_lock && xSemaphoreTake(s_lock, pdMS_TO_TICKS(5)) != pdTRUE) return 0;
  for (int i = 0; i < s_nWifiRem; i++) {
    if (s_wifiRem[i].band == 1 && msSince(now, s_wifiRem[i].seenMs) < 60000) c++;
  }
  if (s_lock) xSemaphoreGive(s_lock);
  return c;
}

int swarmGetNodeViews(SwarmNodeView* out, int maxOut, uint32_t now) {
  loadPrefs();
  int n = min(maxOut, SWARM_MAX_NODES);
  for (int i = 0; i < n; i++) {
    const SwarmNodeCfg& s = s_nodes[i];
    SwarmNodeView& d = out[i];
    d.id = s.id;
    d.paired = s.paired;
    d.online = (i == 0) || (s.seenMs && msSince(now, s.seenMs) < 10000);
    d.legacyTgn1 = s.legacyTgn1;
    d.hwType = s.hwType;
    d.roleMask = s.roleMask;
    d.x = s.x; d.y = s.y; d.z = s.z;
    d.offsetDb = s.offsetDb;
    d.batPct = s.batPct;
    d.flags = s.flags;
    d.linkRssi = s.linkRssi;
    d.pkts = s.pkts;
    d.agoSec = (i == 0) ? 0 : (s.seenMs ? msSince(now, s.seenMs) / 1000 : 999);
    strlcpy(d.name, s.name, sizeof(d.name));
  }
  return n;
}

int swarmGetTargets(SwarmTargetDraw* out, int maxOut) {
  int n = min(maxOut, s_nTargets);
  for (int i = 0; i < n; i++) {
    const SwarmTarget& t = s_targets[i];
    out[i].id = t.id;
    out[i].x = t.x; out[i].y = t.y; out[i].z = t.z; out[i].err = t.err;
    out[i].nodeMask = t.nodeMask;
    out[i].nodeCount = t.nodeCount;
    out[i].rawType = t.rawType;
    out[i].is3d = t.is3d;
    strlcpy(out[i].name, t.name, sizeof(out[i].name));
    strlcpy(out[i].label, t.label, sizeof(out[i].label));
    strlcpy(out[i].type, t.type, sizeof(out[i].type));
  }
  return n;
}

uint16_t swarmMatchedCount() { return s_matchedCnt; }
int      swarmTotalTargets() { return s_nTargets; }
const char* swarmCalToast(uint32_t now) {
  return (s_calToastMs && msSince(now, s_calToastMs) < 2800) ? s_calMsg : nullptr;
}

void swarmLocJson(String& o) {
  loadPrefs();
  uint32_t now = millis();
  const SwarmNodeCfg& n1 = s_nodes[1];
  bool ear1Live = n1.seenMs && msSince(now, n1.seenMs) < 10000;
  int n = min(s_nTargets, 40);
  o.reserve(512 + n * 100);

  o = "{\"on\":"; o += s_on ? 1 : 0;
  o += ",\"base\":"; o += String(s_baseM, 1);
  o += ",\"ofs\":"; o += (int)lroundf(-n1.offsetDb);
  o += ",\"nExp\":"; o += String(s_pathLossN, 2);
  o += ",\"anchor\":"; o += s_anchorId;
  o += ",\"pair\":"; o += swarmPairRemSec(now);
  o += ",\"wifi5g\":"; o += swarmWifi5gCount(now);
  o += ",\"ear\":{\"ok\":"; o += ear1Live ? 1 : 0;
  o += ",\"bat\":"; o += n1.batPct;
  o += ",\"usb\":"; o += (n1.flags & 1) ? 1 : 0;
  o += ",\"rssi\":"; o += n1.linkRssi;
  o += ",\"pkts\":"; o += n1.pkts;
  o += ",\"ago\":"; o += n1.seenMs ? msSince(now, n1.seenMs) / 1000 : 999;
  o += "},\"nodes\":[";

  SwarmNodeView nv[SWARM_MAX_NODES];
  swarmGetNodeViews(nv, SWARM_MAX_NODES, now);
  for (int i = 0; i < SWARM_MAX_NODES; i++) {
    if (i) o += ',';
    const SwarmNodeView& nd = nv[i];
    o += "{\"id\":"; o += nd.id;
    o += ",\"on\":"; o += nd.online ? 1 : 0;
    o += ",\"paired\":"; o += nd.paired ? 1 : 0;
    o += ",\"hw\":"; o += nd.hwType;
    o += ",\"role\":"; o += nd.roleMask;
    o += ",\"x\":"; o += String(nd.x, 2);
    o += ",\"y\":"; o += String(nd.y, 2);
    o += ",\"z\":"; o += String(nd.z, 2);
    o += ",\"ofs\":"; o += String(nd.offsetDb, 1);
    o += ",\"bat\":"; o += nd.batPct;
    o += ",\"rssi\":"; o += nd.linkRssi;
    o += ",\"pkts\":"; o += nd.pkts;
    o += ",\"nm\":"; jsonStr(o, nd.name);
    o += '}';
  }
  o += "],\"matched\":"; o += s_matchedCnt;
  o += ",\"d\":[";
  for (int i = 0; i < n; i++) {
    const SwarmTarget& d = s_targets[i];
    if (i) o += ',';
    int r1 = (d.nodeMask & 1) ? d.rDisp[0] : -110;
    int r2 = (d.nodeMask & 2) ? d.rDisp[1] : -110;
    // Backward-compatible 0..10 + extended 11..13: [id, mask, r1, r2, x, z, err, type, vend, name, label, y, nodeCount, is3d]
    o += '['; o += d.id; o += ','; o += d.nodeMask; o += ',';
    o += r1; o += ','; o += r2; o += ',';
    o += String(d.x, 2); o += ','; o += String(d.z, 2); o += ','; o += String(d.err, 2); o += ',';
    jsonStr(o, d.type); o += ','; jsonStr(o, d.vendor); o += ',';
    jsonStr(o, d.name); o += ','; jsonStr(o, d.label); o += ',';
    o += String(d.y, 2); o += ','; o += d.nodeCount; o += ','; o += d.is3d ? 1 : 0;
    o += ']';
  }
  o += "]}";
}

void swarmStateJson(String& o, bool includePsk) {
  swarmLocJson(o);
  if (!includePsk) return;
  if (o.endsWith("}")) o.remove(o.length() - 1);
  char hex[33];
  for (int i = 0; i < 16; i++) snprintf(hex + i * 2, 3, "%02x", s_psk[i]);
  hex[32] = 0;
  uint8_t mac[6];
  WiFi.macAddress(mac);
  char macStr[18];
  snprintf(macStr, sizeof(macStr), "%02X:%02X:%02X:%02X:%02X:%02X",
           mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  o += ",\"psk\":\""; o += hex;
  o += "\",\"coordMac\":\""; o += macStr;
  o += "\"}";
}

static const char* remEncStr(uint8_t e) {
  switch (e) {
    case 0: return "open";
    case 1: return "WEP";
    case 2: return "WPA";
    case 3: case 4: return "WPA2";
    case 5: case 6: return "WPA3";
    default: return "WPA2";
  }
}

int swarmAppendWifiJson(String& o, bool& needComma) {
  uint32_t now = millis();
  if (!s_wifiRem || s_nWifiRem <= 0) return 0;
  if (s_lock && xSemaphoreTake(s_lock, pdMS_TO_TICKS(5)) != pdTRUE) return 0;
  int added = 0;
  for (int i = 0; i < s_nWifiRem; i++) {
    const RemoteWifiAp& ap = s_wifiRem[i];
    if (msSince(now, ap.seenMs) >= 60000) continue;
    if (needComma) o += ',';
    needComma = true;
    char mac[18];
    snprintf(mac, sizeof(mac), "%02X:%02X:%02X:%02X:%02X:%02X",
             ap.bssid[0], ap.bssid[1], ap.bssid[2], ap.bssid[3], ap.bssid[4], ap.bssid[5]);
    o += "{\"s\":"; jsonStr(o, ap.ssid);
    o += ",\"b\":\""; o += mac; o += '"';
    o += ",\"v\":\"\"";
    o += ",\"r\":"; o += ap.rssi;
    o += ",\"c\":"; o += ap.ch;
    o += ",\"e\":\""; o += remEncStr(ap.enc); o += '"';
    o += ",\"band\":"; o += (ap.band == 1) ? 5 : 2;
    o += ",\"src\":"; o += ap.srcNode;
    o += '}';
    added++;
  }
  if (s_lock) xSemaphoreGive(s_lock);
  return added;
}
