// ============================================================
//  web.cpp — Web section: own Wi-Fi AP, catch-all DNS, background channel
//  Wi-Fi scanner, HTTP static routes, and radio arbitration.
//  REST API -> web_api.cpp | SSE & USB "@..." -> web_sse.cpp | OTA -> web_ota.cpp.
// ============================================================
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <qrcode.h>
#include <Preferences.h>
#include <esp_random.h>
#include <esp_wifi.h>
#include "core/jsonutil.h"
#include "core/timeutil.h"
#include "core/lang.h"
#include "core/crumb.h"
#include "core/display.h"
#include "core/leds.h"
#include "core/radio_sched.h"
#include "core/event_bus.h"
#include "web/web.h"
#include "web/web_internal.h"
#include "web/web_page.h"
#include "web/webui_fs.h"
#include "ble/ble.h"
#include "wifi/wifi.h"
#include "wifi/wifi_model.h"
#include "subghz/subghz.h"
#include "subghz/subghz_model.h"
#include "audio/audio.h"
#include "gallery/weather.h"
#include "probe/ir.h"
#include "probe/nfc.h"
#include "locator/locator.h"
#include "swarm/swarm.h"
#include "intel/intel.h"

static WebServer* s_srv = nullptr;
static DNSServer  s_dns;
static bool       s_on = false, s_ok = false;
static char       s_ssid[24], s_pass[12];
static uint32_t   s_reqs = 0, s_scanMs = 0;
static bool       s_scanned = false;
static String     s_wifiJson = "{\"scanned\":false,\"nets\":[]}";
static uint32_t   s_wifiGen = 0;              // bumped on every new scan result (tablet stream)
static uint8_t    s_qr[45 * 45];
static int        s_qrN = 0;
static int        s_netCount = 0;
static uint32_t   s_subMs = 0, s_sndMs = 0;     // last time the Sub-GHz / Sound tabs were polled
static bool       s_subOn = false, s_sndOn = false;
static uint32_t   s_irMs = 0, s_nfcMs = 0, s_locMs = 0;      // IR, NFC and Locator 2x for the tablet (while subscribed)
static bool       s_irOn = false, s_nfcOn = false, s_locOn = false;
static const char* s_tab = "";
static uint8_t     s_apCh = 6;                  // current SoftAP channel
static bool        s_diagPausedAp = false;      // SoftAP temporarily paused during USB-only diagnostics

WebServer*    webServer()         { return s_srv; }
const char*   webSsid()           { return s_ssid; }
const char*   webPass()           { return s_pass; }
uint32_t      webReqs()           { return s_reqs; }
void          webBumpReqs()       { s_reqs++; }
void          webResetBleWanted() { radioSchedTick(millis()); }
bool          webIsOn()           { return s_on; }
bool          webIsOk()           { return s_ok; }
int           webNetCount()       { return s_netCount; }
const String& webWifiJson()       { return s_wifiJson; }
uint32_t      webWifiGen()        { return s_wifiGen; }
uint32_t      webScanMs()         { return s_scanMs; }
bool          webSubOn()          { return s_subOn; }
bool          webSndOn()          { return s_sndOn; }
bool          webIrOn()           { return s_irOn; }
bool          webNfcOn()          { return s_nfcOn; }
void          webTouchSub(int mode, int band) { s_subMs = millis(); s_subOn = subWebUse(mode, band); }
void          webTouchSens(int band)          { s_subMs = millis(); s_subOn = subWebUse(G_SENSORS, band); }
void          webTouchSnd()                   { s_sndMs = millis(); s_sndOn = audioWebUse(); }
void          webTouchLoc()                   { s_locMs = millis(); s_locOn = locWebUse(); }
uint8_t       webApChannel()                  { return s_apCh; }

static bool parseMacStr(const char* s, uint8_t out[6]) {
  if (!s) return false;
  unsigned int v[6];
  if (sscanf(s, "%2x:%2x:%2x:%2x:%2x:%2x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) return false;
  for (int i = 0; i < 6; i++) out[i] = (uint8_t)v[i];
  return true;
}

static void webDiagRestoreAp() {
  if (!s_diagPausedAp) return;
  s_diagPausedAp = false;
  if (s_on) {
    WiFi.mode(WIFI_AP_STA);
    s_ok = WiFi.softAP(s_ssid, s_pass, s_apCh, 0, 4);
  }
}

bool webDiagStart(const char* bssidStr, const char* ssid, int ch, int bw, String& err) {
  if (!s_on) { err = "web off"; return false; }
  uint8_t bssid[6];
  if (!parseMacStr(bssidStr, bssid)) { err = "bad bssid"; return false; }
  if (ch < 1 || ch > CH_MAX) { err = "bad channel"; return false; }

  // Stop any running background Wi-Fi scan and hand 2.4 GHz radio exclusively to diagnostics
  esp_wifi_scan_stop();
  WiFi.scanDelete();

  bool hasWifiCli = s_ok && (WiFi.softAPgetStationNum() > 0);
  radioLease(RC_WEB_SSE, R_WIFI_PROM | (hasWifiCli ? R_WIFI_AP : 0), RP_REALTIME);
  radioSchedTick(millis());
  if (!hasWifiCli) {
    // USB-only (or no Wi-Fi clients): pause SoftAP for 100% pure passive fixed-channel capture
    if (s_ok) {
      WiFi.softAPdisconnect(false);
      WiFi.mode(WIFI_STA);
      s_diagPausedAp = true;
    }
    return wifiDiagStart(bssid, ssid, (uint8_t)ch, (uint8_t)bw, nullptr, false);
  }

  // Wi-Fi client connected to SoftAP: lock SoftAP to target channel and exclude our own AP MAC
  if ((uint8_t)ch != s_apCh) {
    wifi_config_t cfg;
    if (esp_wifi_get_config(WIFI_IF_AP, &cfg) == ESP_OK) {
      cfg.ap.channel = (uint8_t)ch;
      if (esp_wifi_set_config(WIFI_IF_AP, &cfg) == ESP_OK) s_apCh = (uint8_t)ch;
    }
  }
  uint8_t apMac[6];
  WiFi.softAPmacAddress(apMac);
  return wifiDiagStart(bssid, ssid, (uint8_t)ch, (uint8_t)bw, apMac, true);
}

void webDiagStop() {
  wifiDiagStop();
  webDiagRestoreAp();
  radioLease(RC_WEB_SSE, R_WIFI_AP, RP_NORMAL);
  radioSchedTick(millis());
}
int            webTabletRead(size_t offset, uint8_t* out, size_t len) { return webuiFsReadTablet(offset, out, len); }
void           webTabletClose()               { webuiFsCloseTablet(); }
size_t         webTabletGzLen()               { return webuiTabletGzLen(); }
const char*    webTabletSha()                 { return webuiTabletSha(); }

static void qrStore(esp_qrcode_handle_t q) {
  int n = esp_qrcode_get_size(q);
  if (n > 45) { s_qrN = 0; return; }
  s_qrN = n;
  for (int y = 0; y < n; y++) for (int x = 0; x < n; x++) s_qr[y * n + x] = esp_qrcode_get_module(q, x, y) ? 1 : 0;
}

static void makeNames() {
  uint8_t m[6]; WiFi.macAddress(m);
  snprintf(s_ssid, sizeof(s_ssid), "TENGEN-%02X%02X", m[4], m[5]);
  // Random 8-digit WPA2 password generated once per device and stored in NVS
  // (not derivable from the public MAC broadcast in Wi-Fi beacons).
  Preferences p;
  p.begin("web", false);
  String saved = p.getString("pass", "");
  if (saved.length() == 8) {
    strlcpy(s_pass, saved.c_str(), sizeof(s_pass));
  } else {
    snprintf(s_pass, sizeof(s_pass), "%08lu", (unsigned long)(esp_random() % 100000000UL));
    p.putString("pass", s_pass);
  }
  p.end();
  char wifiQr[80];
  snprintf(wifiQr, sizeof(wifiQr), "WIFI:T:WPA;S:%s;P:%s;;", s_ssid, s_pass);
  esp_qrcode_config_t cfg = { qrStore, 6, ESP_QRCODE_ECC_LOW };
  esp_qrcode_generate(&cfg, wifiQr);
}

static const char* encStr(wifi_auth_mode_t e) {
  switch (e) {
    case WIFI_AUTH_OPEN: return "open";
    case WIFI_AUTH_WEP: return "WEP";
    case WIFI_AUTH_WPA_PSK: return "WPA";
    case WIFI_AUTH_WPA2_PSK: case WIFI_AUTH_WPA_WPA2_PSK: return "WPA2";
    case WIFI_AUTH_WPA3_PSK: case WIFI_AUTH_WPA2_WPA3_PSK: return "WPA3";
    case WIFI_AUTH_WPA2_ENTERPRISE: return "WPA2-ENT";
    default: return "?";
  }
}

// Network scan one channel at a time: scanning all 13 channels at once (~1.2 s) pulled the
// radio off the AP channel and clients dropped. Now every SCAN_STEP_MS we listen to one channel
// for ~90 ms; a full round takes ~20 s; results are kept and expire after NET_FORGET_MS.
#define NET_MAX 64
static const uint32_t SCAN_STEP_MS = 1500, NET_FORGET_MS = 60000;
struct NetRec { uint8_t b[6]; char ssid[33]; int8_t r; uint8_t ch, enc, gen, wps; int8_t sec; bool hs; uint32_t t; };
static NetRec   s_nets[NET_MAX];
static int      s_nNets = 0;
static uint8_t  s_scanCh = 1;

static bool webLooksHotspot(const char* ssid, const char* vendor) {
  char low[33]; size_t i = 0;
  for (; i < 32 && ssid[i]; i++) low[i] = (char)tolower((unsigned char)ssid[i]);
  low[i] = 0;
  static const char* const kw[] = { "iphone", "ipad", "androidap", "android", "galaxy", "redmi",
    "poco", "honor", "realme", "oneplus", "pixel", "hotspot", "huawei", "xiaomi", "nothing", "moto ", nullptr };
  for (int k = 0; kw[k]; k++) if (strstr(low, kw[k])) return true;
  if (vendor && (!strncmp(vendor, "Apple", 5) || !strncmp(vendor, "Samsung", 7) ||
                 !strncmp(vendor, "Xiaomi", 6) || !strncmp(vendor, "OnePlus", 7))) return true;
  return false;
}

static void netsJson() {
  uint32_t now = millis();
  int w = 0;                                       // drop long-unheard networks
  for (int i = 0; i < s_nNets; i++) if (now - s_nets[i].t < NET_FORGET_MS) s_nets[w++] = s_nets[i];
  s_nNets = w;
  String o; o.reserve(64 + s_nNets * 120);
  o += "{\"scanned\":true,\"nets\":[";
  for (int i = 0; i < s_nNets; i++) {
    const NetRec& n = s_nets[i];
    if (i) o += ',';
    char mac[18]; snprintf(mac, sizeof(mac), "%02X:%02X:%02X:%02X:%02X:%02X", n.b[0], n.b[1], n.b[2], n.b[3], n.b[4], n.b[5]);
    const char* v = ouiName(n.b);                  // vendor from the address prefix
    o += "{\"s\":"; jsonStr(o, n.ssid);
    o += ",\"b\":\""; o += mac; o += '"';
    o += ",\"v\":"; jsonStr(o, v ? v : "");
    o += ",\"r\":"; o += n.r;
    o += ",\"c\":"; o += n.ch;
    o += ",\"e\":\""; o += encStr((wifi_auth_mode_t)n.enc); o += '"';
    if (n.gen) { o += ",\"g\":"; o += n.gen; }
    if (n.sec) { o += ",\"w\":40"; }
    if (n.hs)  { o += ",\"hs\":1"; }
    if (n.wps) { o += ",\"wps\":1"; }
    o += '}';
  }
  bool needComma = s_nNets > 0;
  int extraWifi = swarmAppendWifiJson(o, needComma);
  o += "]}";
  s_wifiJson = o;
  s_netCount = s_nNets + extraWifi;
  s_wifiGen++;
  s_scanned = true;
}

static void scanCollect() {
  int n = WiFi.scanComplete();
  if (n < 0) return;                              // still running (or never started)
  uint32_t now = millis();
  for (int i = 0; i < n; i++) {
    wifi_ap_record_t* rec = (wifi_ap_record_t*)WiFi.getScanInfoByIndex(i);
    uint8_t* b = rec ? rec->bssid : WiFi.BSSID(i);
    if (!b) continue;
    int k = 0;
    while (k < s_nNets && memcmp(s_nets[k].b, b, 6)) k++;
    if (k == s_nNets) { if (s_nNets >= NET_MAX) continue; memset(&s_nets[k], 0, sizeof(NetRec)); s_nNets++; memcpy(s_nets[k].b, b, 6); }
    NetRec& r = s_nets[k];
    if (rec) {
      strncpy(r.ssid, (const char*)rec->ssid, 32); r.ssid[32] = 0;
      r.r = rec->rssi; r.ch = rec->primary; r.enc = (uint8_t)rec->authmode;
      r.gen = rec->phy_11ax ? 6 : rec->phy_11n ? 4 : rec->phy_11g ? 3 : 1;
      r.sec = rec->second == WIFI_SECOND_CHAN_ABOVE ? 1 : rec->second == WIFI_SECOND_CHAN_BELOW ? -1 : 0;
      r.wps = rec->wps ? 1 : 0;
    } else {
      strlcpy(r.ssid, WiFi.SSID(i).c_str(), sizeof(r.ssid));
      r.r = WiFi.RSSI(i); r.ch = WiFi.channel(i); r.enc = (uint8_t)WiFi.encryptionType(i);
    }
    r.hs = webLooksHotspot(r.ssid, ouiName(r.b));
    r.t = now;
  }
  WiFi.scanDelete();
  netsJson();
  if (s_nNets > 0) {
    IntelWifiAp iw[48];
    int iwN = min(s_nNets, 48);
    for (int i = 0; i < iwN; i++) {
      memcpy(iw[i].bssid, s_nets[i].b, 6);
      strlcpy(iw[i].ssid, s_nets[i].ssid, sizeof(iw[i].ssid));
      iw[i].rssi = s_nets[i].r;
      iw[i].enc = s_nets[i].enc;
      iw[i].hotspot = s_nets[i].hs;
    }
    intelFeedWifi(iw, iwN);
  }
}

// which tab is open on the phone: the page sends it in every request (?tab=)
static void noteTab() {
  if (!s_srv->hasArg("tab")) return;
  static const char* const T[][2] = { { "ov", "overview" }, { "ble", "bluetooth" }, { "wifi", "wi-fi" },
                                      { "sub", "sub-ghz" }, { "snd", "sound" }, { "sys", "system" },
                                      { "upd", "update" } };
  String t = s_srv->arg("tab");
  for (auto& p : T) if (t == p[0]) { s_tab = p[1]; return; }
}
static bool tabIs(const char* a) { return strcmp(s_tab, a) == 0; }

static bool originMatches(const char* orig, const char* base) {
  size_t n = strlen(base);
  return strncmp(orig, base, n) == 0 && (orig[n] == 0 || orig[n] == ':');
}

bool webOriginAllowed(const char* orig) {
  if (!orig || !orig[0]) return false;
  if (strcmp(orig, "null") == 0) return true;
  static const char* const ALLOWED[] = {
    "http://192.168.4.1",
    "http://localhost",
    "https://localhost",
    "http://127.0.0.1",
    "https://127.0.0.1",
    "capacitor://localhost",
  };
  for (const char* p : ALLOWED) if (originMatches(orig, p)) return true;
  return false;
}

void webSendJson(const String& s) {
  noteTab();
  s_reqs++;
  // otherwise header and data go as two segments and the phone waits ~0.2-0.5 s
  // for the second (Nagle + delayed ACK)
  s_srv->client().setNoDelay(true);
  s_srv->sendHeader("Cache-Control", "no-store");
  String orig = s_srv->header("Origin");
  if (webOriginAllowed(orig.c_str())) {
    s_srv->sendHeader("Access-Control-Allow-Origin", orig);
    s_srv->sendHeader("Vary", "Origin");
  }
  s_srv->send(200, "application/json", s);
}

static void webStart() {
  if (s_on) return;
  if (!webuiFsReady()) webuiFsBegin();
  wifiRadioOff();                                  // the Wi-Fi section may have left the radio in its own mode
  radioLease(RC_WEB_SSE, R_WIFI_AP, RP_NORMAL);
  radioSchedTick(millis());
  WiFi.mode(WIFI_AP_STA);
  makeNames();                                     // MAC is known once Wi-Fi is on
  s_apCh = 6;
  s_diagPausedAp = false;
  s_ok = WiFi.softAP(s_ssid, s_pass, s_apCh, 0, 4);
  if (!s_ok) { s_on = true; return; }
  IPAddress ip = WiFi.softAPIP();
  s_dns.setErrorReplyCode(DNSReplyCode::NoError);
  s_dns.start(53, "*", ip);                        // any address -> this device (the page opens by itself)
  s_srv = new WebServer(80);
  const char* hdrs[] = { "If-None-Match", "Content-Length", "Origin",
                         "Upgrade", "Connection", "Sec-WebSocket-Key", "Sec-WebSocket-Version" };
  s_srv->collectHeaders(hdrs, 7);
  // entry: "/" serves modular Vite WebApp (/index.html.gz);
  // "/lite" is the compiled-in light phone page; "/full" and "/tablet" serve single-file /tablet.html.gz.
  static auto sendModularApp = [] {
    if (!webuiFsReady() || !webuiFsServeRoute(s_srv, "/index.html", false)) {
      webuiFsSendRecovery(s_srv);
    }
  };
  static auto sendFullApp = [] {
    if (!webuiFsReady() || !webuiFsServeRoute(s_srv, "/tablet.html", false)) {
      webuiFsSendRecovery(s_srv);
    }
  };
  s_srv->on("/", [] { sendModularApp(); });
  s_srv->on("/full", [] { sendFullApp(); });
  s_srv->on("/tablet", [] { sendFullApp(); });
  // phone page: language follows the device (<html lang> set when served)
  static auto sendLite = [] {
    s_reqs++;
    size_t a = strlen_P(WEB_PAGE_HEAD), b = strlen_P(WEB_PAGE);
    s_srv->setContentLength(a + 2 + b);
    s_srv->send(200, "text/html", "");
    s_srv->sendContent_P(WEB_PAGE_HEAD, a);
    s_srv->sendContent(LANG_CODE);
    s_srv->sendContent_P(WEB_PAGE, b);
  };
  s_srv->on("/lite", [] { sendLite(); });
  s_srv->on("/phone", [] { sendLite(); });
  s_srv->on("/ws", HTTP_GET, [] { webWsUpgrade(); });
  webApiRegister(s_srv);
  s_srv->on("/update", HTTP_POST, otaDone, otaUpload);
  s_srv->on("/update-webui", HTTP_POST, otaWebuiDone, otaWebuiUpload);
  s_srv->onNotFound([] {
    String uri = s_srv->uri();
    if (uri.startsWith("/assets/")) {
      if (!webuiFsReady() || !webuiFsServeAsset(s_srv, uri.c_str())) {
        s_srv->send(404, "text/plain", "not found");
      }
      return;
    }
    // phone connectivity checks -> redirect to the page
    s_srv->sendHeader("Location", "http://192.168.4.1/", true);
    s_srv->send(302, "text/plain", "");
  });
  s_srv->begin();
  webSseStart();
  s_scanMs = millis();                             // first channel in a couple of seconds
  s_on = true;
}

static void webStop() {
  if (!s_on) return;
  wifiDiagStop();
  s_diagPausedAp = false;
  otaFreeHead();
  if (s_srv) { s_srv->stop(); delete s_srv; s_srv = nullptr; }
  webSseStop();
  s_dns.stop();
  WiFi.scanDelete();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_OFF);
  radioRelease(RC_WEB_SSE);
  radioRelease(RC_OTA);
  radioSchedTick(millis());
  if (s_subOn) { subWebStop(); s_subOn = false; }
  if (s_sndOn) { audioWebStop(); s_sndOn = false; }
  if (s_irOn) { irStop(); s_irOn = false; }
  if (s_nfcOn) { nfcStop(); s_nfcOn = false; }
  if (s_locOn) { locWebStop(); s_locOn = false; }
  s_nNets = 0; s_netCount = 0; s_scanned = false;
  s_wifiJson = "{\"scanned\":false,\"nets\":[]}";
  s_on = false;
  s_tab = "";
}

static void webTick(uint32_t now) {
  crumb("web tick");
  if (!s_on) return;
  if (s_ok && !s_diagPausedAp) {                   // AP is up (USB works without it)
    s_dns.processNextRequest();
    crumb("web http"); s_srv->handleClient();
    if (!wifiDiagActive()) scanCollect();
  }
  if (wifiDiagActive()) {
    wifiDiagTick(now);
    if (!wifiDiagActive()) {
      webDiagRestoreAp();
      radioLease(RC_WEB_SSE, R_WIFI_AP, RP_NORMAL);
      radioSchedTick(now);
    }
  }
  crumb("web sse"); webSseTick(millis());
  WebSseDemand d = webSseGetDemand();
  int subM = d.subM, subB = d.subB;
  bool sBle = d.ble, sWifi = d.wifi, sSnd = d.snd;
  // tablet radio weather: Bluetooth + CC1101 433.92 monitor + microphone (Wi-Fi left alone, it would interfere)
  if (d.n && d.wx) {
    sBle = true; sSnd = true;
    if (subM < 0) { subM = 1; subB = 1; }             // nobody watches Sub-GHz separately: monitor (mode 1) on 433.92 (band 1)
  }
  // 433 sensors: CC1101 in packet-decoding mode (the monitor decodes too, leave it alone)
  if (d.n && d.sens && subM != G_MONITOR && subM != G_SENSORS) { if (subM < 0) subB = 1; subM = G_SENSORS; }
  if (d.n && sSnd) { s_sndMs = millis(); if (!s_sndOn) s_sndOn = audioWebUse(); }   // tablet watches sound
  if (d.n && subM >= 0) { s_subMs = millis(); s_subOn = subWebUse(subM, subB); }    // tablet watches Sub-GHz
  // only what the open tab needs runs, the rest stays silent
  bool wantBle = tabIs("overview") || tabIs("bluetooth");
  if (d.n) wantBle = sBle;                          // tablet connected: its subscriptions decide
  if (wifiDiagActive()) wantBle = false;            // keep 2.4 GHz radio dedicated to Wi-Fi diagnostics
  if (d.n && d.wx) wxUpdate(millis());              // recompute weather once a second (sources enabled above)
  bool wantScan = tabIs("overview") || tabIs("wi-fi");
  if (d.n) wantScan = sWifi;
  if (wifiDiagActive()) wantScan = false;           // locked on target channel during diagnostics
  // CC1101 and mic run only while the phone views their tab
  // re-read the time: the request may arrive after now was taken, and now - s_sndMs would wrap
  // to a huge number (the mic switched off at once)
  uint32_t t = millis();
  if (s_subOn) { if ((int32_t)(t - s_subMs) > 4000) { s_subOn = false; } else subWebTick(t); }
  if (s_sndOn) { if ((int32_t)(t - s_sndMs) > 4000) { audioWebStop(); s_sndOn = false; } else audioWebTick(t); }
  // IR, NFC and Locator 2x: run while a tablet is subscribed (+4 s), then sleep
  if (d.ir)  { s_irMs = t;  if (!s_irOn)  { irStart();  s_irOn = true; } }
  if (d.nfc) { s_nfcMs = t; if (!s_nfcOn) { nfcStart(); s_nfcOn = true; } }
  if (d.loc) { s_locMs = t; if (!s_locOn) { s_locOn = locWebUse(); } }
  if (s_irOn)  { if ((int32_t)(t - s_irMs) > 4000)  { irStop();     s_irOn = false; }  else { crumb("web ir");  irTick(t); } }
  if (s_nfcOn) { if ((int32_t)(t - s_nfcMs) > 4000) { nfcStop();    s_nfcOn = false; } else { crumb("web nfc"); nfcTick(t); } }
  if (s_locOn) {
    if ((int32_t)(t - s_locMs) > 4000) { locWebStop(); s_locOn = false; }
    else { crumb("web loc"); locTick(t); wantScan = false; } // pause 13-ch Wi-Fi hopping so Channel 6 ESP-NOW has 0% loss
  }
  uint16_t leaseMask = R_WIFI_AP;
  if (wantBle)          leaseMask |= R_BLE;
  if (wantScan)         leaseMask |= R_WIFI_SCAN;
  if (s_subOn)          leaseMask |= (subWebIs24G() ? R_NRF24 : R_SUBGHZ);
  if (s_sndOn)          leaseMask |= R_MIC;
  if (s_irOn)           leaseMask |= R_IR;
  if (s_nfcOn)          leaseMask |= R_NFC;
  if (s_locOn)          leaseMask |= R_ESPNOW;
  if (wifiDiagActive()) leaseMask = R_WIFI_PROM | (s_diagPausedAp ? 0 : R_WIFI_AP);
  radioLease(RC_WEB_SSE, leaseMask, (wifiDiagActive() || s_locOn) ? RP_REALTIME : RP_NORMAL);
  RadioGrant g = radioSchedTick(t);
  if (!s_subOn) subWebStop();
  if (s_ok && !g.exclusive && (g.activeMask & R_WIFI_SCAN) && radioSched().consumeWifiHopEdge()
      && WiFi.scanComplete() != WIFI_SCAN_RUNNING) {   // one channel at a time so the AP does not vanish
    s_scanMs = now;
    WiFi.scanNetworks(true, true, false, 90, s_scanCh);   // async, 90 ms per channel
    s_scanCh = s_scanCh >= 13 ? 1 : s_scanCh + 1;
  }
}

// screen: link animation while a tablet is connected; wheel or press shows QR and password
// (to connect someone else or recall the password), animation returns after 30 s idle
static bool     s_showInfo = false;
static uint32_t s_infoMs = 0;
static void webDraw(uint32_t now) {
  WebView v = { s_ssid, s_pass, "192.168.4.1", s_ok ? (int)WiFi.softAPgetStationNum() : 0, s_reqs, s_ok, s_tab };
  char st[72] = "";
  uint32_t bytes = 0;
  int tablets = webSseDrawInfo(st, sizeof(st), bytes);
  if (s_showInfo && msSince(now, s_infoMs) > 30000) s_showInfo = false;
  if (!tablets || s_showInfo) { drawWebScreen(v, s_qr, s_qrN); return; }
  // speed: bytes over the last second (smoothed)
  static uint32_t lastBytes = 0, lastMs = 0; static float bps = 0;
  if (!lastMs) { lastMs = now; lastBytes = bytes; }
  uint32_t dt = msSince(now, lastMs);
  if (dt >= 250) { bps = bps * 0.6f + 0.4f * (bytes - lastBytes) * 1000.0f / dt; lastBytes = bytes; lastMs = now; }
  WebLink l = { tablets, st, (uint32_t)bps, bytes };
  drawWebLink(l, now);
}

static void webSubtitle(char* out, size_t n) {
  if (s_on && s_ok) snprintf(out, n, L("%d online", "%d на связи"), (int)WiFi.softAPgetStationNum());
  else              snprintf(out, n, "%s", L("apps & phone", "приложения"));
}
static void webEnter() { webStart(); }
static void webLeave() { webStop(); ledsOff(); }
static void webClick() { s_showInfo = !s_showInfo; s_infoMs = millis(); }
static void webRotate(int) { s_showInfo = !s_showInfo; s_infoMs = millis(); }

const Section webSection = {
  LP("Web", "Веб"), 90, 200, 230, iconPhone, webSubtitle,
  webEnter, webLeave,
  0, nullptr, nullptr, nullptr, nullptr,
  webClick, webRotate, nullptr, webTick, webDraw,
};
