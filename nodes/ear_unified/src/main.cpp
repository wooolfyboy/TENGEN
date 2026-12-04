// ============================================================
//  TENGEN Swarm Unified Ear Node (TGN2 encrypted ESP-NOW)
//  Strictly receive-only BLE + Wi-Fi (2.4 / 5 GHz on ESP32-C5)
//  Supports auto-pairing window & USB serial PSK provisioning.
// ============================================================
#include <Arduino.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_now.h>
#include <esp_random.h>
#include <Preferences.h>
#include <NimBLEDevice.h>
#include <vector>
#include <algorithm>
#include "tgn2_proto.h"

#ifndef TENGEN_CH
#define TENGEN_CH 6
#endif
#ifndef NODE_HW_TYPE
#define NODE_HW_TYPE 2
#endif
#ifndef NODE_DEFAULT_ROLE
#define NODE_DEFAULT_ROLE 1
#endif
#ifndef NODE_HAS_5G
#define NODE_HAS_5G 0
#endif

#if defined(NODE_BOARD_M5STICKC_PLUS)
#include <Wire.h>
#include <TFT_eSPI.h>
#define BTN_A_PIN 37
#define BTN_B_PIN 39
#define AXP_ADDR  0x34
static TFT_eSPI tft = TFT_eSPI();
static bool s_lcdAwake = true;

static void axpWrite(uint8_t reg, uint8_t val) {
  Wire.beginTransmission(AXP_ADDR); Wire.write(reg); Wire.write(val); Wire.endTransmission();
}
static uint8_t axpRead8(uint8_t reg) {
  Wire.beginTransmission(AXP_ADDR); Wire.write(reg); Wire.endTransmission(false);
  Wire.requestFrom((uint8_t)AXP_ADDR, (uint8_t)1);
  return Wire.available() ? Wire.read() : 0;
}
static void boardInit() {
  setCpuFrequencyMhz(80);
  pinMode(BTN_A_PIN, INPUT);
  pinMode(BTN_B_PIN, INPUT);
  Wire.begin(21, 22, 400000);
  axpWrite(0x10, 0xFF); axpWrite(0x28, 0x9C); axpWrite(0x82, 0x83);
  axpWrite(0x33, 0xC0); axpWrite(0x12, 0x0D); axpWrite(0x36, 0x5C);
  tft.init();
  tft.setRotation(1);
  tft.fillScreen(TFT_BLACK);
}
static uint8_t readBattery(bool& chg) {
  uint8_t st0 = axpRead8(0x00);
  chg = (st0 & 0x24) != 0;
  uint16_t hi = axpRead8(0x78), lo = axpRead8(0x79);
  float mv = ((hi << 4) | (lo & 0x0F)) * 1.1f;
  return (uint8_t)constrain((int)((mv - 3300.0f) * 100.0f / (4150.0f - 3300.0f)), 0, 100);
}
static void setScreen(bool on) {
  if (s_lcdAwake == on) return;
  s_lcdAwake = on;
  if (on) {
    axpWrite(0x12, axpRead8(0x12) | 0x04);
    tft.writecommand(0x11); delay(20); tft.writecommand(0x29);
  } else {
    tft.writecommand(0x28); tft.writecommand(0x10);
    axpWrite(0x12, axpRead8(0x12) & ~0x04);
  }
}
#else
static void boardInit() {
#ifdef NODE_LED_PIN
  pinMode(NODE_LED_PIN, OUTPUT);
  digitalWrite(NODE_LED_PIN, LOW);
#endif
#ifdef NODE_BTN_PIN
  pinMode(NODE_BTN_PIN, INPUT_PULLUP);
#endif
}
static uint8_t readBattery(bool& chg) { chg = true; return 100; }
static void setScreen(bool) {}
#endif

// ---------------- State & NVS Provisioning ----------------
static bool     s_paired = false;
static uint8_t  s_nodeId = 1;
static uint8_t  s_roleMask = NODE_DEFAULT_ROLE;
static uint8_t  s_coordMac[6] = {};
static uint8_t  s_psk[16] = {};
static uint16_t s_bootId = 0;
static uint32_t s_seq = 0;
static uint8_t  s_myMac[6] = {};
static char     s_nodeName[16] = "TGN-EAR";

static bool     s_active = true;
static bool     s_stealth = false;
static bool     s_espNowOk = false;
static volatile uint32_t s_ackMs = 0;
static volatile uint16_t s_matched = 0;
static volatile bool     s_pairGotAck = false;

struct SeenBle {
  uint8_t  mac[6];
  float    rssiS;
  uint8_t  type;
  int8_t   txPwr;
  uint32_t seenMs;
};
static const int MAX_SEEN = 48;
static SeenBle   s_devs[MAX_SEEN];
static int       s_nDevs = 0;
static SemaphoreHandle_t s_lock = nullptr;

static uint8_t classifyAdv(const uint8_t* p, size_t len) {
  size_t i = 0;
  while (i + 1 < len) {
    uint8_t fl = p[i];
    if (!fl || i + fl >= len) break;
    uint8_t ft = p[i + 1];
    const uint8_t* fd = p + i + 2;
    size_t dlen = fl - 1;
    if (ft == 0xFF && dlen >= 2) {
      uint16_t cid = fd[0] | (fd[1] << 8);
      if (cid == 0x004C && dlen >= 3) {
        if (fd[2] == 0x12) return 6;
        if (fd[2] == 0x07) return 2;
        return 1;
      }
      if (cid == 0x0075 || cid == 0x00E0) return 1;
    } else if ((ft == 0x02 || ft == 0x03 || ft == 0x16) && dlen >= 2) {
      uint16_t u = fd[0] | (fd[1] << 8);
      if (u == 0xFEED || u == 0xFD5A || u == 0xFEAA) return 6;
      if (u == 0xFE2C || u == 0x180D) return 2;
    }
    i += fl + 1;
  }
  return 0;
}

class EarScanCB : public NimBLEScanCallbacks {
  void onResult(const NimBLEAdvertisedDevice* d) override {
    int rssi = d->getRSSI();
    if (rssi >= 0 || rssi < -105) return;
    const uint8_t* mac = d->getAddress().getVal();
    const std::vector<uint8_t>& pl = d->getPayload();
    uint8_t type = classifyAdv(pl.data(), pl.size());
    int8_t txPwr = d->haveTXPower() ? (int8_t)d->getTXPower() : 127;

    if (!s_lock || xSemaphoreTake(s_lock, pdMS_TO_TICKS(10)) != pdTRUE) return;
    uint32_t now = millis();
    int idx = -1;
    for (int i = 0; i < s_nDevs; i++) {
      if (memcmp(s_devs[i].mac, mac, 6) == 0) { idx = i; break; }
    }
    if (idx >= 0) {
      float m = (float)rssi;
      float a = (m >= s_devs[idx].rssiS) ? 0.38f : (m < s_devs[idx].rssiS - 7.0f ? 0.08f : 0.22f);
      s_devs[idx].rssiS += (m - s_devs[idx].rssiS) * a;
      if (type) s_devs[idx].type = type;
      if (txPwr != 127) s_devs[idx].txPwr = txPwr;
      s_devs[idx].seenMs = now;
    } else if (s_nDevs < MAX_SEEN) {
      SeenBle& nd = s_devs[s_nDevs++];
      memcpy(nd.mac, mac, 6);
      nd.rssiS = (float)rssi;
      nd.type = type;
      nd.txPwr = txPwr;
      nd.seenMs = now;
    }
    xSemaphoreGive(s_lock);
  }
};
static EarScanCB s_scanCb;

static void loadCfg() {
  Preferences p;
  if (p.begin("tgn2ear", true)) {
    s_paired = p.getBool("paired", false);
    s_nodeId = p.getUChar("id", 1);
    s_roleMask = p.getUChar("role", NODE_DEFAULT_ROLE);
    if (p.getBytesLength("cmac") == 6) p.getBytes("cmac", s_coordMac, 6);
    if (p.getBytesLength("psk") == 16) p.getBytes("psk", s_psk, 16);
    p.end();
  }
}

static void saveCfg() {
  Preferences p;
  if (p.begin("tgn2ear", false)) {
    p.putBool("paired", s_paired);
    p.putUChar("id", s_nodeId);
    p.putUChar("role", s_roleMask);
    p.putBytes("cmac", s_coordMac, 6);
    p.putBytes("psk", s_psk, 16);
    p.end();
  }
}

static void addEncryptedCoordPeer() {
  if (!s_espNowOk || !s_paired) return;
  esp_now_set_pmk(s_psk);
  esp_now_peer_info_t peer{};
  memcpy(peer.peer_addr, s_coordMac, 6);
  peer.channel = 0;
  peer.encrypt = true;
  memcpy(peer.lmk, s_psk, 16);
  if (esp_now_is_peer_exist(s_coordMac)) esp_now_del_peer(s_coordMac);
  esp_now_add_peer(&peer);
}

#if ESP_IDF_VERSION_MAJOR >= 5
static void onEspNowRecv(const esp_now_recv_info_t* info, const uint8_t* data, int len) {
  const uint8_t* mac = info ? info->src_addr : nullptr;
#else
static void onEspNowRecv(const uint8_t* mac, const uint8_t* data, int len) {
#endif
  if (!data || len < (int)sizeof(Tgn2Hdr) || memcmp(data, "TGN2", 4) != 0) return;
  const Tgn2Hdr* h = (const Tgn2Hdr*)data;
  if (h->kind == TGN2_PAIR_ACK && len >= (int)sizeof(Tgn2PairAck)) {
    const Tgn2PairAck* ack = (const Tgn2PairAck*)data;
    if (memcmp(ack->targetMac, s_myMac, 6) == 0 && mac) {
      memcpy(s_coordMac, mac, 6);
      memcpy(s_psk, ack->psk, 16);
      s_nodeId = ack->assignedId;
      if (ack->roleMask) s_roleMask = ack->roleMask;
      s_paired = true;
      s_pairGotAck = true;
      s_ackMs = millis();
    }
    return;
  }
  if (h->kind == TGN2_HEARTBEAT && len >= (int)sizeof(Tgn2Heartbeat)) {
    const Tgn2Heartbeat* hb = (const Tgn2Heartbeat*)data;
    s_ackMs = millis();
    s_matched = hb->matched;
    if (hb->assignedRole) s_roleMask = hb->assignedRole;
  }
}

static void lockChannel6() {
  esp_wifi_set_promiscuous(true);
  esp_wifi_set_channel(TENGEN_CH, WIFI_SECOND_CHAN_NONE);
  esp_wifi_set_promiscuous(false);
}

static void radiosStart() {
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  WiFi.macAddress(s_myMac);
  snprintf(s_nodeName, sizeof(s_nodeName), "EAR-%02X%02X", s_myMac[4], s_myMac[5]);
  lockChannel6();
  esp_wifi_set_ps(WIFI_PS_NONE);
  esp_wifi_set_max_tx_power(78);

  if (esp_now_init() == ESP_OK) {
    s_espNowOk = true;
    esp_now_register_recv_cb(onEspNowRecv);
    esp_now_peer_info_t bpeer{};
    memset(bpeer.peer_addr, 0xFF, 6);
    bpeer.channel = 0;
    bpeer.encrypt = false;
    esp_now_add_peer(&bpeer);
    if (s_paired) addEncryptedCoordPeer();
  }

  if (s_roleMask & ROLE_BLE) {
    NimBLEScan* scan = NimBLEDevice::getScan();
    scan->setScanCallbacks(&s_scanCb, true);
    scan->setActiveScan(false);
    scan->setInterval(96);
    scan->setWindow(38);
    scan->setMaxResults(0);
    scan->start(0, false);
  }
}

static void sendPairReq() {
  if (!s_espNowOk) return;
  bool chg = false;
  Tgn2PairReq req{};
  memcpy(req.hdr.magic, "TGN2", 4);
  req.hdr.kind = TGN2_PAIR_REQ;
  req.hdr.nodeId = s_nodeId;
  req.hdr.bootId = s_bootId;
  req.hdr.seq = ++s_seq;
  req.hwType = NODE_HW_TYPE;
  req.roleMask = s_roleMask;
  req.batPct = readBattery(chg);
  req.flags = chg ? 1 : 0;
  strlcpy(req.name, s_nodeName, sizeof(req.name));
  uint8_t bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
  esp_now_send(bcast, (const uint8_t*)&req, sizeof(req));
}

static void sendBleObs(uint32_t now) {
  if (!s_espNowOk || !s_paired || !(s_roleMask & ROLE_BLE)) return;
  bool chg = false;
  Tgn2BlePacket pkt{};
  memcpy(pkt.hdr.magic, "TGN2", 4);
  pkt.hdr.kind = TGN2_BLE_OBS;
  pkt.hdr.nodeId = s_nodeId;
  pkt.hdr.bootId = s_bootId;
  pkt.hdr.seq = ++s_seq;
  pkt.batPct = readBattery(chg);
  pkt.flags = chg ? 1 : 0;

  if (s_lock && xSemaphoreTake(s_lock, pdMS_TO_TICKS(15)) == pdTRUE) {
    int w = 0;
    for (int i = 0; i < s_nDevs; i++) {
      if ((int32_t)(now - s_devs[i].seenMs) < 12000) s_devs[w++] = s_devs[i];
    }
    s_nDevs = w;
    std::sort(s_devs, s_devs + s_nDevs, [](const SeenBle& a, const SeenBle& b) { return a.rssiS > b.rssiS; });
    int cnt = min(s_nDevs, 25);
    pkt.count = (uint8_t)cnt;
    for (int i = 0; i < cnt; i++) {
      memcpy(pkt.entries[i].mac, s_devs[i].mac, 6);
      pkt.entries[i].rssi = (int8_t)constrain((int)lroundf(s_devs[i].rssiS), -127, -1);
      pkt.entries[i].type = s_devs[i].type;
      pkt.entries[i].txPwr = s_devs[i].txPwr;
    }
    xSemaphoreGive(s_lock);
  }

  size_t len = 16 + pkt.count * sizeof(Tgn2BleEntry);
  esp_now_send(s_coordMac, (const uint8_t*)&pkt, len);
}

static void runWifiOffloadScan() {
  if (!s_espNowOk || !s_paired) return;
  if (!(s_roleMask & (ROLE_WIFI_24 | ROLE_WIFI_5G))) return;

  // Passive scan (RX-only) — includes 5 GHz channels automatically on ESP32-C5
  int n = WiFi.scanNetworks(false, true, true, 80);
  lockChannel6();
  if (n <= 0) { WiFi.scanDelete(); return; }

  bool chg = false;
  uint8_t bat = readBattery(chg);
  Tgn2WifiPacket pkt{};
  int batch = 0;

  auto flushBatch = [&]() {
    if (batch <= 0) return;
    memcpy(pkt.hdr.magic, "TGN2", 4);
    pkt.hdr.kind = TGN2_WIFI_OBS;
    pkt.hdr.nodeId = s_nodeId;
    pkt.hdr.bootId = s_bootId;
    pkt.hdr.seq = ++s_seq;
    pkt.batPct = bat;
    pkt.flags = chg ? 1 : 0;
    pkt.count = (uint8_t)batch;
    size_t len = 16 + (size_t)batch * sizeof(Tgn2WifiEntry);
    esp_now_send(s_coordMac, (const uint8_t*)&pkt, len);
    batch = 0;
    delay(8);
  };

  for (int i = 0; i < n; i++) {
    int ch = WiFi.channel(i);
    uint8_t band = (ch > 14) ? 1 : 0;
    if (band == 0 && !(s_roleMask & ROLE_WIFI_24)) continue;
    if (band == 1 && !(s_roleMask & ROLE_WIFI_5G)) continue;
    uint8_t* b = WiFi.BSSID(i);
    if (!b) continue;
    Tgn2WifiEntry& e = pkt.entries[batch++];
    memcpy(e.bssid, b, 6);
    strlcpy(e.ssid, WiFi.SSID(i).c_str(), sizeof(e.ssid));
    e.rssi = (int8_t)constrain(WiFi.RSSI(i), -120, -10);
    e.ch = (uint8_t)ch;
    e.enc = (uint8_t)WiFi.encryptionType(i);
    e.band = band;
    if (batch >= 6) flushBatch();
  }
  flushBatch();
  WiFi.scanDelete();
}

static bool hexBytes(const char* hex, uint8_t* out, size_t n) {
  if (!hex || strlen(hex) < n * 2) return false;
  for (size_t i = 0; i < n; i++) {
    char b[3] = { hex[i * 2], hex[i * 2 + 1], 0 };
    char* end = nullptr;
    long v = strtol(b, &end, 16);
    if (end == b) return false;
    out[i] = (uint8_t)v;
  }
  return true;
}

static void handleSerialProv() {
  static char line[128];
  static size_t pos = 0;
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\r' || c == '\n') {
      line[pos] = 0;
      pos = 0;
      if (!strncmp(line, "UNPAIR", 6)) {
        s_paired = false;
        saveCfg();
        Serial.println("OK UNPAIRED");
      } else if (!strncmp(line, "PSK ", 4)) {
        // PSK <32hex> <AA:BB:CC:DD:EE:FF> <nodeId> [roleMask]
        char pskHex[40] = {}, macStr[24] = {};
        int nid = 1, role = NODE_DEFAULT_ROLE;
        if (sscanf(line + 4, "%32s %17s %d %d", pskHex, macStr, &nid, &role) >= 3) {
          unsigned int m[6];
          uint8_t newPsk[16];
          if (hexBytes(pskHex, newPsk, 16) &&
              sscanf(macStr, "%2x:%2x:%2x:%2x:%2x:%2x", &m[0], &m[1], &m[2], &m[3], &m[4], &m[5]) == 6) {
            memcpy(s_psk, newPsk, 16);
            for (int i = 0; i < 6; i++) s_coordMac[i] = (uint8_t)m[i];
            s_nodeId = (uint8_t)constrain(nid, 1, 5);
            s_roleMask = (uint8_t)role;
            s_paired = true;
            saveCfg();
            addEncryptedCoordPeer();
            Serial.printf("OK PROVISIONED ID=%u ROLE=%u\n", (unsigned)s_nodeId, (unsigned)s_roleMask);
          }
        }
      }
    } else if (pos < sizeof(line) - 1) {
      line[pos++] = c;
    }
  }
}

static void drawStatus(uint32_t now) {
#if defined(NODE_BOARD_M5STICKC_PLUS)
  if (!s_lcdAwake) return;
  bool chg = false;
  uint8_t bat = readBattery(chg);
  bool linked = s_ackMs && (int32_t)(now - s_ackMs) < 6000;
  tft.fillScreen(TFT_BLACK);
  tft.setTextColor(linked ? TFT_CYAN : TFT_ORANGE, TFT_BLACK);
  tft.drawString(s_paired ? (linked ? "SWARM ON" : "WAIT CORE") : "PAIRING", 12, 16, 4);
  char buf[32];
  snprintf(buf, sizeof(buf), "ID#%u  BAT:%u%%", (unsigned)s_nodeId, (unsigned)bat);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.drawString(buf, 12, 62, 2);
  snprintf(buf, sizeof(buf), "BLE:%d  MATCH:%u", s_nDevs, (unsigned)s_matched);
  tft.drawString(buf, 12, 90, 2);
#elif defined(NODE_LED_PIN)
  bool linked = s_ackMs && (int32_t)(now - s_ackMs) < 6000;
  digitalWrite(NODE_LED_PIN, (s_paired && linked) ? HIGH : ((now / 350) & 1));
#endif
}

void setup() {
  Serial.begin(115200);
  boardInit();
  s_lock = xSemaphoreCreateMutex();
  s_bootId = (uint16_t)(esp_random() & 0xFFFFu);
  loadCfg();

  NimBLEDevice::init("");
  NimBLEDevice::setPower(ESP_PWR_LVL_N0);
  radiosStart();
}

void loop() {
  static uint32_t lastBleTx = 0, lastWifiScan = 0, lastPairTx = 0, lastDraw = 0;
  uint32_t now = millis();

  handleSerialProv();

  if (s_pairGotAck) {
    s_pairGotAck = false;
    saveCfg();
    addEncryptedCoordPeer();
    Serial.printf("PAIRED ID=%u\n", (unsigned)s_nodeId);
  }

  if (!s_paired) {
    if (now - lastPairTx >= 1200) {
      lastPairTx = now;
      sendPairReq();
    }
  } else {
    if ((s_roleMask & ROLE_BLE) && now - lastBleTx >= 900) {
      lastBleTx = now;
      sendBleObs(now);
    }
    if ((s_roleMask & (ROLE_WIFI_24 | ROLE_WIFI_5G)) && now - lastWifiScan >= 5000) {
      lastWifiScan = now;
      runWifiOffloadScan();
    }
  }

  if (now - lastDraw >= 1500) {
    lastDraw = now;
    drawStatus(now);
  }
  delay(20);
}
