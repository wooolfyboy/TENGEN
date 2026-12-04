// ============================================================
//  repeater.cpp — Wi-Fi Repeater / NAT Router engine (ESP32-S3)
//
//  AP+STA simultaneous mode on 2.4 GHz using ESP-IDF / Arduino-ESP32 3.x
//  native lwIP NAPT (esp_netif_napt_enable via WiFi.AP.enableNAPT) and
//  DHCP DNS forwarding (WiFi.AP.config -> OFFER_DNS).
//
//  Single-radio rule: AP automatically follows STA's channel; scanning is
//  never performed in the background while relaying traffic.
// ============================================================
#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_coexist.h>
#include <esp_heap_caps.h>
#include <esp_netif_net_stack.h>
#include <lwip/netif.h>
#include <lwip/pbuf.h>
#include <lwip/tcpip.h>
#include <Preferences.h>
#include <atomic>
#include <string.h>
#include "wifi/repeater.h"
#include "wifi/repeater_model.h"
#include "wifi/wifi.h"
#include "ble/ble.h"
#include "core/lang.h"
#include "core/timeutil.h"
#include "core/display.h"
#include "core/leds.h"
#include "core/menu.h"
#include "core/radio_sched.h"

RepConfig  g_repCfg  = {};
RepRuntime g_rep     = {};
RepEditor  g_repEd   = {};

RepScanNet g_repScan[REP_SCAN_MAX];
int        g_repScanN      = 0;
int        g_repScanSel    = 0;
int        g_repScanTop    = 0;
bool       g_repScanning   = false;
bool       g_repScanned    = false;
bool       g_repScanPrompt = false;

int        g_repCfgSel     = 0;
bool       g_repDirty      = true;

// Zero-copy lwIP AP netif byte counters for live DL/UL throughput diagnostics
static struct netif*     s_hookedNetif = nullptr;
static netif_input_fn    s_origInput   = nullptr;
static netif_linkoutput_fn s_origOut   = nullptr;
static std::atomic<uint32_t> s_dlBytes{0};
static std::atomic<uint32_t> s_ulBytes{0};
static uint32_t s_lastDlBytes = 0, s_lastUlBytes = 0, s_lastRateMs = 0;

static err_t repNetifInput(struct pbuf *p, struct netif *inp) {
  if (p) s_ulBytes.fetch_add(p->tot_len, std::memory_order_relaxed);
  return s_origInput(p, inp);
}

static err_t repNetifLinkOut(struct netif *netif, struct pbuf *p) {
  if (p) s_dlBytes.fetch_add(p->tot_len, std::memory_order_relaxed);
  return s_origOut(netif, p);
}

static void removeNetifHook() {
  if (!s_hookedNetif) return;
  LOCK_TCPIP_CORE();
  if (s_hookedNetif->input == repNetifInput && s_origInput) s_hookedNetif->input = s_origInput;
  if (s_hookedNetif->linkoutput == repNetifLinkOut && s_origOut) s_hookedNetif->linkoutput = s_origOut;
  s_hookedNetif = nullptr;
  s_origInput = nullptr;
  s_origOut = nullptr;
  UNLOCK_TCPIP_CORE();
}

static void installNetifHook() {
  removeNetifHook();
  esp_netif_t* ap = WiFi.AP.netif();
  if (!ap) return;
  struct netif* n = (struct netif*)esp_netif_get_netif_impl(ap);
  if (!n || !n->input || !n->linkoutput) return;
  LOCK_TCPIP_CORE();
  s_origInput = n->input;
  s_origOut   = n->linkoutput;
  n->input      = repNetifInput;
  n->linkoutput = repNetifLinkOut;
  s_hookedNetif = n;
  UNLOCK_TCPIP_CORE();
  s_dlBytes.store(0, std::memory_order_relaxed);
  s_ulBytes.store(0, std::memory_order_relaxed);
  s_lastDlBytes = 0;
  s_lastUlBytes = 0;
  s_lastRateMs  = millis();
}

static void applyWifiPerfSettings() {
  // Enforce WIFI_PS_NONE (no modem sleep) for lowest latency & highest NAPT throughput
  WiFi.setSleep(WIFI_PS_NONE);
  esp_wifi_set_ps(WIFI_PS_NONE);
  wifi_ps_type_t ps = WIFI_PS_MIN_MODEM;
  g_rep.psNone = (esp_wifi_get_ps(&ps) == ESP_OK && ps == WIFI_PS_NONE);
  // Ensure 802.11n (HT/AMPDU) is enabled on both STA and AP interfaces
  const uint8_t proto = WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N;
  esp_wifi_set_protocol(WIFI_IF_STA, proto);
  esp_wifi_set_protocol(WIFI_IF_AP,  proto);
}

static int s_screen = R_STATUS;
static uint8_t s_hintCh = 0;            // known channel from scan for selected SSID
static bool s_scanRadioOn = false;      // STA enabled purely for scanning

// Event flags written from Arduino Network event task, consumed in repeaterBgTick()
static network_event_handle_t s_evHandle = 0;
static std::atomic<bool> s_evGotIp{false};
static std::atomic<bool> s_evLostIp{false};
static std::atomic<bool> s_evDisconn{false};
static std::atomic<bool> s_evCliChg{false};

// Timers for non-blocking state machine
static uint32_t s_reconnAt    = 0;
static uint32_t s_connStartMs = 0;
static uint32_t s_rssiPollMs  = 0;
static IPAddress s_curApIp(192, 168, 24, 1);
static IPAddress s_curApDns(8, 8, 8, 8);

// ============================================================
//  NVS persistence ("repeater" namespace)
// ============================================================
static void cfgLoad() {
  memset(&g_repCfg, 0, sizeof(g_repCfg));
  Preferences p;
  if (p.begin("repeater", true)) {
    String s;
    s = p.getString("sta_ssid", ""); strlcpy(g_repCfg.staSsid, s.c_str(), sizeof(g_repCfg.staSsid));
    s = p.getString("sta_pass", ""); strlcpy(g_repCfg.staPass, s.c_str(), sizeof(g_repCfg.staPass));
    s = p.getString("ap_ssid",  ""); strlcpy(g_repCfg.apSsid,  s.c_str(), sizeof(g_repCfg.apSsid));
    s = p.getString("ap_pass",  ""); strlcpy(g_repCfg.apPass,  s.c_str(), sizeof(g_repCfg.apPass));
    p.end();
  }
  if (!g_repCfg.apSsid[0]) {
    strlcpy(g_repCfg.apSsid, "TENGEN-EXT", sizeof(g_repCfg.apSsid));
    strlcpy(g_repCfg.apPass, "12345678",   sizeof(g_repCfg.apPass));
  }
}

static void cfgSave() {
  Preferences p;
  if (!p.begin("repeater", false)) return;
  p.putString("sta_ssid", g_repCfg.staSsid);
  p.putString("sta_pass", g_repCfg.staPass);
  p.putString("ap_ssid",  g_repCfg.apSsid);
  p.putString("ap_pass",  g_repCfg.apPass);
  p.end();
}

void repeaterBegin() {
  cfgLoad();
  memset(&g_rep, 0, sizeof(g_rep));
  g_rep.state = REP_OFF;
  g_rep.rssi  = -127;
}

bool repeaterIsRunning() {
  return g_rep.running;
}

// ============================================================
//  Network event callback (runs on NetworkEvents task)
// ============================================================
static void onNetEvent(arduino_event_id_t event, arduino_event_info_t info) {
  (void)info;
  if (!g_rep.running) return;
  switch (event) {
    case ARDUINO_EVENT_WIFI_STA_GOT_IP:
      s_evGotIp.store(true, std::memory_order_release);
      break;
    case ARDUINO_EVENT_WIFI_STA_LOST_IP:
      s_evLostIp.store(true, std::memory_order_release);
      break;
    case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
      s_evDisconn.store(true, std::memory_order_release);
      break;
    case ARDUINO_EVENT_WIFI_AP_STACONNECTED:
    case ARDUINO_EVENT_WIFI_AP_STADISCONNECTED:
    case ARDUINO_EVENT_WIFI_AP_STAIPASSIGNED:
      s_evCliChg.store(true, std::memory_order_release);
      break;
    default:
      break;
  }
}

// ============================================================
//  Start / Stop NAT Repeater
// ============================================================
static void stopScanRadioIfIdle() {
  if (g_repScanning) {
    esp_wifi_scan_stop();
    WiFi.scanDelete();
    g_repScanning = false;
  }
  if (s_scanRadioOn && !g_rep.running) {
    WiFi.mode(WIFI_OFF);
    s_scanRadioOn = false;
  }
}

static void ipToStr(IPAddress ip, char* out, size_t n) {
  snprintf(out, n, "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
}

static bool repeaterStart() {
  if (g_rep.running) repeaterStop();
  if (!g_repCfg.staSsid[0]) {
    g_rep.state = REP_ERROR;
    strlcpy(g_rep.statusMsg, L("Select Wi-Fi first", "Сначала выберите сеть"), sizeof(g_rep.statusMsg));
    return false;
  }

  // Stop conflicting 2.4 GHz users cleanly via exclusive Repeater lease
  stopScanRadioIfIdle();
  radioLease(RC_REPEATER, R_WIFI_AP | R_WIFI_SCAN, RP_EXCLUSIVE);
  radioSchedTick(millis());
  wifiScannerOff();

  // Reset runtime telemetry
  memset(&g_rep, 0, sizeof(g_rep));
  g_rep.rssi = -127;
  g_rep.running = true;
  g_rep.state = REP_CONNECTING;
  strlcpy(g_rep.statusMsg, L("Starting AP+STA...", "Запуск AP+STA..."), sizeof(g_rep.statusMsg));

  s_evGotIp.store(false, std::memory_order_relaxed);
  s_evLostIp.store(false, std::memory_order_relaxed);
  s_evDisconn.store(false, std::memory_order_relaxed);
  s_evCliChg.store(false, std::memory_order_relaxed);

  if (s_evHandle) { Network.removeEvent(s_evHandle); s_evHandle = 0; }
  s_evHandle = Network.onEvent(onNetEvent);

  WiFi.persistent(false);
  WiFi.setAutoReconnect(false);
  // Reset Wi-Fi driver and enable static RX buffers (8 vs Arduino's 4) to prevent
  // AMPDU RX DMA starvation under simultaneous AP+STA traffic (CONFIG_ESP_WIFI_RX_BA_WIN=6).
  WiFi.mode(WIFI_OFF);
  WiFi.useStaticBuffers(true);
  esp_coex_preference_set(ESP_COEX_PREFER_WIFI);
  WiFi.mode(WIFI_AP_STA);
  WiFi.setSleep(WIFI_PS_NONE);

  // Configure AP subnet (192.168.24.1/24 avoids common 192.168.0/1/4 router subnets)
  s_curApIp  = IPAddress(192, 168, 24, 1);
  s_curApDns = IPAddress(8, 8, 8, 8);
  IPAddress apMask(255, 255, 255, 0);
  IPAddress apLease(192, 168, 24, 2);

  if (!WiFi.AP.begin()) {
    repeaterStop();
    g_rep.state = REP_ERROR;
    strlcpy(g_rep.statusMsg, L("AP init failed", "Ошибка запуска AP"), sizeof(g_rep.statusMsg));
    return false;
  }
  WiFi.AP.config(s_curApIp, s_curApIp, apMask, apLease, s_curApDns);

  const char* apPass = (strlen(g_repCfg.apPass) >= 8) ? g_repCfg.apPass : nullptr;
  int startCh = (s_hintCh >= 1 && s_hintCh <= 13) ? s_hintCh : 1;
  if (!WiFi.AP.create(g_repCfg.apSsid, apPass, startCh, 0, 4)) {
    repeaterStop();
    g_rep.state = REP_ERROR;
    strlcpy(g_rep.statusMsg, L("AP create failed", "Ошибка создания AP"), sizeof(g_rep.statusMsg));
    return false;
  }

  g_rep.apUp = true;
  g_rep.channel = (uint8_t)startCh;
  ipToStr(s_curApIp,  g_rep.apIp,  sizeof(g_rep.apIp));
  ipToStr(s_curApDns, g_rep.dnsIp, sizeof(g_rep.dnsIp));

  // Connect STA to upstream router (non-blocking)
  const char* staPass = g_repCfg.staPass[0] ? g_repCfg.staPass : nullptr;
  WiFi.begin(g_repCfg.staSsid, staPass);
  applyWifiPerfSettings();
  s_connStartMs = millis();
  s_reconnAt = 0;
  s_rssiPollMs = 0;
  g_rep.freeRamKb = (uint16_t)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024);
  g_repDirty = true;
  strlcpy(g_rep.statusMsg, L("Connecting STA...", "Подключение..."), sizeof(g_rep.statusMsg));
  return true;
}

void repeaterStop() {
  if (g_repScanning) {
    esp_wifi_scan_stop();
    WiFi.scanDelete();
    g_repScanning = false;
  }
  if (!g_rep.running && !s_scanRadioOn) {
    radioRelease(RC_REPEATER);
    if (s_evHandle) { Network.removeEvent(s_evHandle); s_evHandle = 0; }
    return;
  }
  removeNetifHook();
  if (g_rep.naptOn) {
    WiFi.AP.enableNAPT(false);
    g_rep.naptOn = false;
  }
  if (s_evHandle) {
    Network.removeEvent(s_evHandle);
    s_evHandle = 0;
  }
  WiFi.disconnect(false, false);
  if (g_rep.apUp) {
    WiFi.softAPdisconnect(true);
  }
  WiFi.mode(WIFI_OFF);
  WiFi.useStaticBuffers(false);
  esp_coex_preference_set(ESP_COEX_PREFER_BALANCE);
  s_scanRadioOn = false;
  radioRelease(RC_REPEATER);
  radioSchedTick(millis());

  s_evGotIp.store(false, std::memory_order_relaxed);
  s_evLostIp.store(false, std::memory_order_relaxed);
  s_evDisconn.store(false, std::memory_order_relaxed);
  s_evCliChg.store(false, std::memory_order_relaxed);

  g_rep.running   = false;
  g_rep.apUp      = false;
  g_rep.naptOn    = false;
  g_rep.psNone    = false;
  g_rep.state     = REP_OFF;
  g_rep.rssi      = -127;
  g_rep.sparkN    = 0;
  g_rep.clients   = 0;
  g_rep.channel   = 0;
  g_rep.dlMbps    = 0.0f;
  g_rep.ulMbps    = 0.0f;
  g_rep.staIp[0]  = 0;
  g_rep.apIp[0]   = 0;
  g_rep.dnsIp[0]  = 0;
  g_rep.upSinceMs = 0;
  g_rep.statusMsg[0] = 0;
  g_repDirty = true;
}

// ============================================================
//  Apply NAPT + Upstream DNS + Subnet collision check on GOT_IP
// ============================================================
static void handleGotIp(uint32_t now) {
  IPAddress staIp = WiFi.localIP();
  IPAddress upDns = WiFi.dnsIP(0);

  // Choose AP subnet that never collides with upstream STA subnet
  IPAddress wantApIp(192, 168, 24, 1);
  IPAddress wantLease(192, 168, 24, 2);
  if (staIp[0] == 192 && staIp[1] == 168 && staIp[2] == 24) {
    wantApIp  = IPAddress(192, 168, 25, 1);
    wantLease = IPAddress(192, 168, 25, 2);
  }

  // Forward upstream DNS if valid & reachable, else fallback to 8.8.8.8
  IPAddress wantDns(8, 8, 8, 8);
  bool dnsValid = ((uint32_t)upDns != 0) && (upDns[0] != 127) &&
                  !(upDns[0] == wantApIp[0] && upDns[1] == wantApIp[1] && upDns[2] == wantApIp[2]);
  if (dnsValid) wantDns = upDns;

  if (wantApIp != s_curApIp || wantDns != s_curApDns) {
    IPAddress apMask(255, 255, 255, 0);
    WiFi.AP.config(wantApIp, wantApIp, apMask, wantLease, wantDns);
    s_curApIp  = wantApIp;
    s_curApDns = wantDns;
  }

  g_rep.naptOn = WiFi.AP.enableNAPT(true);
  applyWifiPerfSettings();
  installNetifHook();
  g_rep.state  = g_rep.naptOn ? REP_ONLINE : REP_ERROR;
  g_rep.upSinceMs = now;
  g_rep.channel = (uint8_t)WiFi.channel();
  g_rep.clients = WiFi.AP.stationCount();
  g_rep.rssi    = (int8_t)WiFi.RSSI();
  g_rep.freeRamKb = (uint16_t)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024);

  ipToStr(staIp,      g_rep.staIp, sizeof(g_rep.staIp));
  ipToStr(s_curApIp,  g_rep.apIp,  sizeof(g_rep.apIp));
  ipToStr(s_curApDns, g_rep.dnsIp, sizeof(g_rep.dnsIp));

  if (g_rep.naptOn) {
    strlcpy(g_rep.statusMsg, L("NAT active", "NAT активен"), sizeof(g_rep.statusMsg));
  } else {
    strlcpy(g_rep.statusMsg, L("NAPT enable failed", "Ошибка NAPT"), sizeof(g_rep.statusMsg));
  }
  s_reconnAt = 0;
  s_rssiPollMs = 0;
  g_repDirty = true;
}

static void handleLostLink(uint32_t now) {
  removeNetifHook();
  if (g_rep.naptOn) {
    WiFi.AP.enableNAPT(false);
    g_rep.naptOn = false;
  }
  g_rep.staIp[0] = 0;
  g_rep.rssi = -127;
  g_rep.dlMbps = 0.0f;
  g_rep.ulMbps = 0.0f;
  g_rep.state = REP_RECONNECTING;
  uint32_t backoff = g_rep.reconnects < 2 ? 3000 : (g_rep.reconnects < 5 ? 5000 : 10000);
  s_reconnAt = now + backoff;
  snprintf(g_rep.statusMsg, sizeof(g_rep.statusMsg), L("Retry #%lu...", "Повтор #%lu..."),
           (unsigned long)(g_rep.reconnects + 1));
  g_repDirty = true;
}

// Called from main loop() every pass — ultra-fast O(1) when idle
void repeaterBgTick(uint32_t now) {
  if (!g_rep.running) return;

  if (s_evGotIp.exchange(false, std::memory_order_acq_rel)) {
    s_evDisconn.store(false, std::memory_order_relaxed);
    s_evLostIp.store(false, std::memory_order_relaxed);
    handleGotIp(now);
  }
  if (s_evLostIp.exchange(false, std::memory_order_acq_rel) ||
      s_evDisconn.exchange(false, std::memory_order_acq_rel)) {
    if (g_rep.state == REP_ONLINE || g_rep.state == REP_CONNECTING) {
      handleLostLink(now);
    }
  }
  if (s_evCliChg.exchange(false, std::memory_order_acq_rel)) {
    g_rep.clients = WiFi.AP.stationCount();
    g_repDirty = true;
  }

  // Connection attempt timeout (15 s) if driver didn't emit DISCONNECTED
  if (g_rep.state == REP_CONNECTING && msSince(now, s_connStartMs) > 15000) {
    handleLostLink(now);
  }

  // Non-blocking auto-reconnect timer
  if (g_rep.state == REP_RECONNECTING && s_reconnAt && (int32_t)(now - s_reconnAt) >= 0) {
    s_reconnAt = 0;
    g_rep.reconnects++;
    g_rep.state = REP_CONNECTING;
    s_connStartMs = now;
    const char* staPass = g_repCfg.staPass[0] ? g_repCfg.staPass : nullptr;
    WiFi.disconnect(false, false);
    WiFi.begin(g_repCfg.staSsid, staPass);
    snprintf(g_rep.statusMsg, sizeof(g_rep.statusMsg), L("Reconnecting #%lu", "Переподкл. #%lu"),
             (unsigned long)g_rep.reconnects);
  }

  // Real-time RSSI, throughput, and free internal RAM refresh every 500 ms
  if (msSince(now, s_rssiPollMs) >= 500) {
    s_rssiPollMs = now;
    g_rep.freeRamKb = (uint16_t)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024);
    uint32_t dt = msSince(now, s_lastRateMs);
    if (dt >= 250 && g_rep.state == REP_ONLINE) {
      uint32_t dl = s_dlBytes.load(std::memory_order_relaxed);
      uint32_t ul = s_ulBytes.load(std::memory_order_relaxed);
      float instDl = (float)(dl - s_lastDlBytes) * 8.0f / (dt * 1000.0f);  // Mbps
      float instUl = (float)(ul - s_lastUlBytes) * 8.0f / (dt * 1000.0f);  // Mbps
      g_rep.dlMbps = g_rep.dlMbps * 0.35f + instDl * 0.65f;
      g_rep.ulMbps = g_rep.ulMbps * 0.35f + instUl * 0.65f;
      s_lastDlBytes = dl;
      s_lastUlBytes = ul;
      s_lastRateMs  = now;
    } else if (g_rep.state != REP_ONLINE) {
      g_rep.dlMbps = 0.0f;
      g_rep.ulMbps = 0.0f;
    }
    if (g_rep.state == REP_ONLINE) {
      int8_t r = (int8_t)WiFi.RSSI();
      if (r < 0 && r > -127) {
        g_rep.rssi = r;
        if (g_rep.sparkN < REP_SPARK_N) {
          g_rep.spark[g_rep.sparkN++] = r;
        } else {
          memmove(g_rep.spark, g_rep.spark + 1, REP_SPARK_N - 1);
          g_rep.spark[REP_SPARK_N - 1] = r;
        }
      }
    } else if (g_rep.sparkN > 0) {
      // record gap on sparkline during reconnect
      if (g_rep.sparkN < REP_SPARK_N) g_rep.spark[g_rep.sparkN++] = -127;
      else { memmove(g_rep.spark, g_rep.spark + 1, REP_SPARK_N - 1); g_rep.spark[REP_SPARK_N - 1] = -127; }
    }
    g_repDirty = true;
  }
}

// ============================================================
//  Async 2.4 GHz network scan (for selecting upstream AP)
// ============================================================
static void startNetworkScan() {
  if (g_rep.running) repeaterStop();
  bleRadioOff();
  wifiScannerOff();
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.disconnect(false, false);
  s_scanRadioOn = true;
  g_repScanPrompt = false;
  g_repScanN = 0;
  g_repScanSel = 0;
  g_repScanTop = 0;
  g_repScanned = false;
  if (WiFi.scanNetworks(true, false, false, 120) != WIFI_SCAN_FAILED) {
    g_repScanning = true;
  } else {
    g_repScanning = false;
    g_repScanned = true;
  }
}

static void pollNetworkScan() {
  if (!g_repScanning) return;
  int n = WiFi.scanComplete();
  if (n == WIFI_SCAN_RUNNING) return;
  g_repScanning = false;
  g_repScanned = true;
  g_repScanN = 0;
  if (n > 0) {
    for (int i = 0; i < n; i++) {
      wifi_ap_record_t* r = (wifi_ap_record_t*)WiFi.getScanInfoByIndex(i);
      if (!r || !r->ssid[0]) continue;
      char ssid[33];
      strncpy(ssid, (const char*)r->ssid, 32);
      ssid[32] = 0;
      // Deduplicate by SSID, keeping strongest BSSID
      int dup = -1;
      for (int j = 0; j < g_repScanN; j++) {
        if (strcmp(g_repScan[j].ssid, ssid) == 0) { dup = j; break; }
      }
      if (dup >= 0) {
        if (r->rssi > g_repScan[dup].rssi) {
          g_repScan[dup].rssi = r->rssi;
          g_repScan[dup].ch   = r->primary;
          g_repScan[dup].enc  = (uint8_t)r->authmode;
        }
      } else if (g_repScanN < REP_SCAN_MAX) {
        RepScanNet& it = g_repScan[g_repScanN++];
        strlcpy(it.ssid, ssid, sizeof(it.ssid));
        it.rssi = r->rssi;
        it.ch   = r->primary;
        it.enc  = (uint8_t)r->authmode;
      }
    }
    // Insertion sort by RSSI descending
    for (int i = 1; i < g_repScanN; i++) {
      RepScanNet key = g_repScan[i];
      int j = i - 1;
      while (j >= 0 && g_repScan[j].rssi < key.rssi) {
        g_repScan[j + 1] = g_repScan[j];
        j--;
      }
      g_repScan[j + 1] = key;
    }
  }
  WiFi.scanDelete();
  // Release radio after one-shot scan if repeater isn't running
  if (s_scanRadioOn && !g_rep.running) {
    WiFi.mode(WIFI_OFF);
    s_scanRadioOn = false;
  }
}

// ============================================================
//  On-screen rotary text editor (4 compact charsets + action bar)
// ============================================================
// Action indices: 0 = [OK], 1 = [DEL], 2 = [MODE], 3 = [CLR], 4.. = charset chars (4x10 grid)
// Digits 1-0 are always on the top row of every layout for fast Wi-Fi password entry.
static const char* const CS_STRS[CS_NUM] = {
  "1234567890abcdefghijklmnopqrstuvwxyz-_. ",
  "1234567890ABCDEFGHIJKLMNOPQRSTUVWXYZ-_. ",
  "1234567890!@#$%^&*()-_=+[]{};:,./?~|`'\"\\"
};

const char* repCharsetStr(RepCharset cs) {
  return CS_STRS[(uint8_t)cs % CS_NUM];
}

int repEditorKeyCount() {
  return 4 + (int)strlen(repCharsetStr(g_repEd.cs));
}

static char s_pendingStaSsid[33] = "";

static void editorOpen(RepEditTarget target, const char* title, const char* initial,
                       int maxLen, int minLen, bool wpaPass) {
  memset(&g_repEd, 0, sizeof(g_repEd));
  g_repEd.active  = true;
  g_repEd.target  = target;
  strlcpy(g_repEd.title, title, sizeof(g_repEd.title));
  strlcpy(g_repEd.buf, initial ? initial : "", sizeof(g_repEd.buf));
  g_repEd.maxLen  = maxLen;
  g_repEd.minLen  = minLen;
  g_repEd.wpaPass = wpaPass;
  g_repEd.cs      = CS_LOWER;
  g_repEd.cursor  = 4;  // start on first character
}

static void editorCommit() {
  int len = (int)strlen(g_repEd.buf);
  if (g_repEd.wpaPass) {
    if (len > 0 && len < 8) {
      strlcpy(g_repEd.err, L("Min 8 chars or empty", "Мин. 8 симв. или пусто"), sizeof(g_repEd.err));
      return;
    }
  } else if (len < g_repEd.minLen) {
    strlcpy(g_repEd.err, L("Cannot be empty", "Не может быть пустым"), sizeof(g_repEd.err));
    return;
  }

  RepEditTarget t = g_repEd.target;
  g_repEd.active = false;

  if (t == EDIT_STA_PASS) {
    if (s_pendingStaSsid[0]) {
      strlcpy(g_repCfg.staSsid, s_pendingStaSsid, sizeof(g_repCfg.staSsid));
      s_pendingStaSsid[0] = 0;
    }
    strlcpy(g_repCfg.staPass, g_repEd.buf, sizeof(g_repCfg.staPass));
    cfgSave();
    s_screen = R_STATUS;
    repeaterStart();
  } else if (t == EDIT_STA_SSID) {
    strlcpy(g_repCfg.staSsid, g_repEd.buf, sizeof(g_repCfg.staSsid));
    cfgSave();
  } else if (t == EDIT_AP_SSID) {
    strlcpy(g_repCfg.apSsid, g_repEd.buf, sizeof(g_repCfg.apSsid));
    cfgSave();
  } else if (t == EDIT_AP_PASS) {
    strlcpy(g_repCfg.apPass, g_repEd.buf, sizeof(g_repCfg.apPass));
    cfgSave();
  }
}

static void editorRotate(int dir) {
  int n = repEditorKeyCount();
  g_repEd.cursor = (g_repEd.cursor + dir + n) % n;
  g_repEd.err[0] = 0;
}

static void editorClick() {
  g_repEd.err[0] = 0;
  int c = g_repEd.cursor;
  if (c == 0) {
    editorCommit();
  } else if (c == 1) {
    int len = (int)strlen(g_repEd.buf);
    if (len > 0) g_repEd.buf[len - 1] = 0;
  } else if (c == 2) {
    g_repEd.cs = (RepCharset)(((int)g_repEd.cs + 1) % CS_NUM);
    int n = repEditorKeyCount();
    if (g_repEd.cursor >= n) g_repEd.cursor = 2;
  } else if (c == 3) {
    g_repEd.buf[0] = 0;
  } else {
    const char* s = repCharsetStr(g_repEd.cs);
    int idx = c - 4;
    int len = (int)strlen(g_repEd.buf);
    if (idx >= 0 && s[idx] && len < g_repEd.maxLen) {
      g_repEd.buf[len] = s[idx];
      g_repEd.buf[len + 1] = 0;
    }
  }
}

// ============================================================
//  Section lifecycle & input
// ============================================================
static void repEnter() {}

static void repLeave() {
  g_repEd.active = false;
  s_pendingStaSsid[0] = 0;
  stopScanRadioIfIdle();
  // NOTE: if repeater is running, it intentionally keeps relaying in background!
}

static void repOpen(int i) {
  s_screen = constrain(i, 0, R_NUM - 1);
  g_repEd.active = false;
  g_repDirty = true;
  if (s_screen == R_SCAN) {
    if (g_rep.running) {
      g_repScanPrompt = true;
    } else {
      startNetworkScan();
    }
  } else if (s_screen == R_APCFG) {
    g_repCfgSel = 0;
  }
}

static void repClose() {
  g_repEd.active = false;
  s_pendingStaSsid[0] = 0;
  stopScanRadioIfIdle();
}

static int repScreenNow() { return s_screen; }

static bool repBack() {
  if (g_repEd.active) {
    g_repEd.active = false;
    s_pendingStaSsid[0] = 0;
    return true;
  }
  return false;
}

static void repRotate(int dir) {
  if (g_repEd.active) { editorRotate(dir); return; }
  if (s_screen == R_SCAN) {
    if (g_repScanPrompt || g_repScanning || g_repScanN == 0) return;
    int total = g_repScanN + 1;  // last row = [Rescan]
    g_repScanSel = (g_repScanSel + dir + total) % total;
    if (g_repScanSel < g_repScanTop) g_repScanTop = g_repScanSel;
    if (g_repScanSel >= g_repScanTop + LIST_ROWS) g_repScanTop = g_repScanSel - LIST_ROWS + 1;
    if (g_repScanTop > total - LIST_ROWS) g_repScanTop = max(0, total - LIST_ROWS);
  } else if (s_screen == R_APCFG) {
    g_repCfgSel = (g_repCfgSel + dir + 5) % 5;
  }
}

static void repClick() {
  if (g_repEd.active) { editorClick(); return; }

  if (s_screen == R_STATUS) {
    if (g_rep.running) {
      repeaterStop();
    } else if (!g_repCfg.staSsid[0]) {
      // No upstream network chosen yet -> jump directly into Scan
      s_screen = R_SCAN;
      startNetworkScan();
    } else {
      repeaterStart();
    }
    return;
  }

  if (s_screen == R_SCAN) {
    if (g_repScanPrompt) {
      startNetworkScan();
      return;
    }
    if (g_repScanning) return;
    if (g_repScanN == 0 || g_repScanSel >= g_repScanN) {
      startNetworkScan();
      return;
    }
    const RepScanNet& net = g_repScan[g_repScanSel];
    s_hintCh = net.ch;
    if (net.enc == WIFI_AUTH_OPEN) {
      strlcpy(g_repCfg.staSsid, net.ssid, sizeof(g_repCfg.staSsid));
      g_repCfg.staPass[0] = 0;
      cfgSave();
      s_screen = R_STATUS;
      repeaterStart();
    } else {
      strlcpy(s_pendingStaSsid, net.ssid, sizeof(s_pendingStaSsid));
      const char* initPass = (strcmp(g_repCfg.staSsid, net.ssid) == 0) ? g_repCfg.staPass : "";
      editorOpen(EDIT_STA_PASS, L("Wi-Fi Password", "Пароль Wi-Fi"), initPass, 63, 0, true);
    }
    return;
  }

  if (s_screen == R_APCFG) {
    switch (g_repCfgSel) {
      case 0:
        editorOpen(EDIT_AP_SSID, L("AP SSID", "Имя точки AP"), g_repCfg.apSsid, 32, 1, false);
        break;
      case 1:
        editorOpen(EDIT_AP_PASS, L("AP Password", "Пароль AP"), g_repCfg.apPass, 63, 0, true);
        break;
      case 2:
        editorOpen(EDIT_STA_SSID, L("Router SSID", "Имя роутера"), g_repCfg.staSsid, 32, 1, false);
        break;
      case 3:
        s_pendingStaSsid[0] = 0;
        editorOpen(EDIT_STA_PASS, L("Router Pass", "Пароль роутера"), g_repCfg.staPass, 63, 0, true);
        break;
      case 4:
        cfgSave();
        s_screen = R_STATUS;
        if (g_repCfg.staSsid[0]) repeaterStart();
        break;
    }
  }
}

static void repTick(uint32_t now) {
  (void)now;
  pollNetworkScan();
}

static void repDraw(uint32_t now) {
  if (g_repEd.active) { drawRepEditor(now); return; }
  if (s_screen == R_STATUS)     drawRepStatus(now);
  else if (s_screen == R_SCAN)  drawRepScan(now);
  else                          drawRepApCfg(now);
}

static void repScreenInfo(int i, SubItem& it) {
  const char* const names[R_NUM] = {
    L("Status / NAT", "Статус / NAT"),
    L("Scan Wi-Fi", "Поиск сетей"),
    L("AP Settings", "Настройки AP")
  };
  const char* const descs[R_NUM] = {
    L("start, stop, RSSI, clients", "старт, стоп, RSSI, клиенты"),
    L("pick router & password", "выбор роутера и пароль"),
    L("AP SSID & password", "SSID и пароль точки доступа")
  };
  it.name = names[i];
  it.desc = descs[i];
  if (i == R_STATUS) {
    if (g_rep.state == REP_ONLINE)
      snprintf(it.value, sizeof(it.value), "ON · %u", g_rep.clients);
    else if (g_rep.running)
      strlcpy(it.value, "...", sizeof(it.value));
    else
      strlcpy(it.value, "OFF", sizeof(it.value));
  } else if (i == R_SCAN) {
    if (g_repCfg.staSsid[0]) fitText(g_repCfg.staSsid, it.value, sizeof(it.value), 84, 2);
    else strlcpy(it.value, L("none", "нет"), sizeof(it.value));
  } else {
    fitText(g_repCfg.apSsid, it.value, sizeof(it.value), 84, 2);
  }
}

static void repSubtitle(char* out, size_t n) {
  if (g_rep.state == REP_ONLINE) {
    snprintf(out, n, "%u %s", g_rep.clients, PL(g_rep.clients, "client", "clients", "клиент", "клиента", "клиентов"));
  } else if (g_rep.running) {
    snprintf(out, n, "NAT:%s", L("WAIT", "ЖДУ"));
  } else {
    snprintf(out, n, "%s", L("NAT router", "NAT-роутер"));
  }
}

const Section repeaterSection = {
  LP("Wi-Fi Repeater", "Wi-Fi Репитер"), 70, 210, 170, iconRepeater, repSubtitle,
  repEnter, repLeave,
  R_NUM, repScreenInfo, repScreenNow, repOpen, repClose,
  repClick, repRotate, repBack, repTick, repDraw,
};
