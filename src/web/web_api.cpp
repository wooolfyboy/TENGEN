// ============================================================
//  web_api.cpp — /api/* JSON endpoint handlers shared by
//  HTTP (Wi-Fi tablet) and USB ("@Q id /api/...?..." from desktop).
// ============================================================
#include <WiFi.h>
#include <WebServer.h>
#include <esp_ota_ops.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "web/web.h"
#include "web/web_internal.h"
#include "web/webui_fs.h"
#include "core/jsonutil.h"
#include "core/decoders.h"
#include "core/blackbox.h"
#include "core/settings.h"
#include "core/version.h"
#include "core/crumb.h"
#include "core/battery.h"
#include "core/lang.h"
#include "core/leds.h"
#include "ble/ble.h"
#include "wifi/wifi.h"
#include "subghz/subghz.h"
#include "subghz/subghz_model.h"
#include "subghz/sensors.h"
#include "audio/audio.h"
#include "pc/pc.h"
#include "gallery/astro.h"
#include "locator/locator.h"
#include "swarm/swarm.h"
#include "intel/intel.h"

struct HttpArgs : ApiArgs {
  String get(const char* k) const override { WebServer* s = webServer(); return s ? s->arg(k) : String(); }
  bool has(const char* k) const override { WebServer* s = webServer(); return s && s->hasArg(k); }
};

static const char* const API_PATHS[] = {
  "/api/ble", "/api/bledev", "/api/wifi", "/api/wifi/diag", "/api/wifi/diag/start", "/api/wifi/diag/stop",
  "/api/sub", "/api/sens", "/api/snd", "/api/loc2x", "/api/swarm", "/api/pagever", "/api/settings",
  "/api/set", "/api/label", "/api/act", "/api/pckey", "/api/loc", "/api/info", "/api/ver",
  "/api/bb/info", "/api/bb/frames", "/api/bb/events", "/api/bb/clear", "/api/bb/flush", "/api/bb/export",
  "/api/intel/state", "/api/intel/places", "/api/intel/place_rename", "/api/intel/snapshot",
  "/api/decoders", "/api/decoders/reload",
};

// true: path is known (reply in o)
bool webApiHandle(const char* path, const ApiArgs& A, String& o) {
  auto is = [&](const char* p) { return !strcmp(path, p); };
  // while the Web section is closed (PC app over USB) do not touch the radio, only settings, archive and info
  if (!webIsOn() && !(is("/api/pagever") || is("/api/settings") || is("/api/set") || is("/api/label") || is("/api/act") ||
                      is("/api/pckey") || is("/api/loc") || is("/api/info") || is("/api/ver") ||
                      is("/api/bb/info") || is("/api/bb/frames") || is("/api/bb/events") || is("/api/bb/clear") || is("/api/bb/flush") || is("/api/bb/export") ||
                      is("/api/intel/state") || is("/api/intel/places") || is("/api/intel/place_rename") || is("/api/intel/snapshot") ||
                      is("/api/decoders") || is("/api/decoders/reload"))) {
    o = "{\"ok\":false,\"err\":\"open Web on the stick\"}"; return true;
  }
  if (is("/api/intel/state"))        { intelStateJson(o); return true; }
  if (is("/api/intel/places"))       { intelPlacesJson(o); return true; }
  if (is("/api/intel/place_rename")) {
    intelRenamePlace((uint8_t)A.get("id").toInt(), A.get("n").c_str(), o);
    return true;
  }
  if (is("/api/intel/snapshot")) {
    bool clr = A.has("clear") && A.get("clear").toInt() != 0;
    intelTriggerSnapshot(clr, o);
    return true;
  }
  if (is("/api/decoders"))        { decodersStatusJson(o); return true; }
  if (is("/api/decoders/reload")) { decodersReload(); decodersStatusJson(o); return true; }
  if (is("/api/bb/info"))   { bbInfoJson(o); return true; }
  if (is("/api/bb/frames")) {
    uint32_t since = A.has("since") ? (uint32_t)strtoul(A.get("since").c_str(), nullptr, 10) : 0;
    int lim = A.has("limit") ? A.get("limit").toInt() : 240;
    bbFramesJson(o, since, lim); return true;
  }
  if (is("/api/bb/events")) {
    uint32_t since = A.has("since") ? (uint32_t)strtoul(A.get("since").c_str(), nullptr, 10) : 0;
    int lim = A.has("limit") ? A.get("limit").toInt() : 120;
    bbEventsJson(o, since, lim); return true;
  }
  if (is("/api/bb/clear"))  { bbClear(); o = "{\"ok\":true}"; return true; }
  if (is("/api/bb/flush"))  { bbFlush(); o = "{\"ok\":true}"; return true; }
  if (is("/api/bb/export")) {
    String day = A.get("day");
    String fmt = A.has("fmt") ? A.get("fmt") : String("json");
    bbExportJson(o, day.c_str(), fmt.c_str());
    return true;
  }
  if (is("/api/ble")) { bleJson(o); return true; }
  if (is("/api/bledev")) { bleDevJson((uint32_t)strtoul(A.get("id").c_str(), nullptr, 10), o); return true; }
  if (is("/api/wifi")) { o = webWifiJson(); return true; }
  if (is("/api/wifi/diag")) { wifiDiagJson(o); return true; }
  if (is("/api/wifi/diag/start")) {
    String err;
    String b = A.get("b"), s = A.get("s");
    int ch = A.get("c").toInt();
    int bw = A.has("w") ? A.get("w").toInt() : 20;
    if (!webDiagStart(b.c_str(), s.c_str(), ch, bw, err)) {
      o = "{\"ok\":false,\"err\":"; jsonStr(o, err.c_str()); o += '}';
      return true;
    }
    wifiDiagJson(o);
    return true;
  }
  if (is("/api/wifi/diag/stop")) {
    webDiagStop();
    wifiDiagJson(o);
    return true;
  }
  if (is("/api/sub")) {
    webTouchSub(A.get("m").toInt(), A.has("b") ? A.get("b").toInt() : 1);
    subJson(o); return true;
  }
  if (is("/api/sens")) {                           // sensors 433 (poll): enables packet decoding, like /api/sub?m=2
    webTouchSens(A.has("b") ? A.get("b").toInt() : 1);
    sensJson(o, millis()); return true;
  }
  if (is("/api/snd")) { webTouchSnd(); audioJson(o); return true; }
  if (is("/api/loc2x")) {
    webTouchLoc();
    if (A.get("a") == "cal") {
      uint32_t tid = A.has("id") ? (uint32_t)strtoul(A.get("id").c_str(), nullptr, 10) : 0;
      locCalibrate(o, tid);
      return true;
    }
    if (A.has("base")) locSetBase(A.get("base").toFloat());
    locJson(o);
    return true;
  }
  if (is("/api/swarm")) {
    webTouchLoc();
    String act = A.get("a");
    if (act == "pair") {
      uint32_t ms = A.has("ms") ? (uint32_t)A.get("ms").toInt() : 30000;
      swarmStartPair(ms);
      swarmStateJson(o, true);
      return true;
    }
    if (act == "node") {
      int id = A.get("id").toInt();
      float nx = A.get("x").toFloat(), ny = A.get("y").toFloat(), nz = A.get("z").toFloat();
      uint8_t role = A.has("role") ? (uint8_t)A.get("role").toInt() : 0;
      String nm = A.get("n");
      if (!swarmSetNode(id, nx, ny, nz, role, nm.c_str())) {
        o = "{\"ok\":false,\"err\":\"bad node id\"}";
        return true;
      }
      swarmStateJson(o, false);
      return true;
    }
    if (act == "unpair") {
      int id = A.get("id").toInt();
      if (!swarmUnpairNode(id)) { o = "{\"ok\":false,\"err\":\"bad node id\"}"; return true; }
      swarmStateJson(o, false);
      return true;
    }
    if (act == "cal") {
      uint32_t tid = A.has("id") ? (uint32_t)strtoul(A.get("id").c_str(), nullptr, 10) : 0;
      bool hasRef = A.has("rx") && A.has("rz");
      float rx = A.get("rx").toFloat();
      float ry = A.has("ry") ? A.get("ry").toFloat() : 0.8f;
      float rz = A.get("rz").toFloat();
      swarmCalibrate(o, tid, hasRef, rx, ry, rz);
      return true;
    }
    if (act == "psk") {
      swarmStateJson(o, true);
      return true;
    }
    swarmStateJson(o, false);
    return true;
  }
  // tablet app version: the app compares it and fetches /full if the device has a newer one
  if (is("/api/pagever")) { o = "{\"sha\":\""; o += webTabletSha(); o += "\",\"gz\":"; o += (unsigned)webTabletGzLen(); o += '}'; return true; }
  // tablet as a remote: device settings, device labels, actions
  if (is("/api/settings")) { settingsJson(o); return true; }
  if (is("/api/set")) {
    String k = A.get("k"), v = A.get("v");
    { char c[48]; snprintf(c, sizeof c, "api set %s=%s", k.c_str(), v.c_str()); crumb(c); }
    settingsSetKey(k.c_str(), v.c_str(), o); return true;
  }
  if (is("/api/label")) {
    bool stable = false;
    bool ok = bleLabelSet((uint32_t)strtoul(A.get("id").c_str(), nullptr, 10), A.get("n").c_str(), stable);
    o = ok ? (stable ? "{\"ok\":true,\"stable\":true}" : "{\"ok\":true,\"stable\":false}") : "{\"ok\":false,\"err\":\"device not found\"}";
    return true;
  }
  if (is("/api/act")) {
    String a = A.get("a"); int v = A.get("v").toInt(); bool ok = true;
    if (a == "screen") { g_screenOff = !v; applyBrightness(); }   // turn the device screen off / on (work continues)
    else if (a == "leds" && !v) ledsOff();
    else ok = false;
    o = ok ? "{\"ok\":true}" : "{\"ok\":false,\"err\":\"unknown action\"}"; return true;
  }
  // music remote: send a media key to the laptop over USB
  if (is("/api/pckey")) { o = pcKey(A.get("k").c_str()) ? "{\"ok\":true}" : "{\"ok\":false}"; return true; }
  // the tablet app sends its GPS: the device's sky and globe are computed from there
  if (is("/api/loc")) {
    float lat = A.get("lat").toFloat(), lon = A.get("lon").toFloat();
    bool ok = A.has("lat") && A.has("lon") && fabsf(lat) <= 90 && fabsf(lon) <= 180 && (lat != 0 || lon != 0);
    if (ok) { setGpsCity(lat, lon); intelFeedGps(lat, lon); }
    o = ok ? "{\"ok\":true}" : "{\"ok\":false}"; return true;
  }
  if (is("/api/info")) {
    o.reserve(400);
    o = "{\"up\":"; o += millis() / 1000;
    o += ",\"bat\":{\"ok\":"; o += g_bat.ok ? "true" : "false";
    o += ",\"soc\":"; o += g_bat.soc; o += ",\"mv\":"; o += g_bat.mv; o += ",\"ma\":"; o += g_bat.ma;
    o += ",\"t\":"; o += String(g_bat.tempC, 1); o += ",\"tte\":"; o += g_bat.tte; o += ",\"ttf\":"; o += g_bat.ttf;
    o += ",\"rem\":"; o += g_bat.remain; o += ",\"full\":"; o += g_bat.full;
    o += ",\"usb\":"; o += g_bat.bus ? "true" : "false"; o += ",\"chg\":"; o += g_bat.chg; o += '}';
    o += ",\"chip\":"; o += String(temperatureRead(), 1);
    o += ",\"heap\":"; o += ESP.getFreeHeap() / 1024; o += ",\"psram\":"; o += ESP.getFreePsram() / 1024;
    o += ",\"cli\":"; o += webIsOn() && webIsOk() ? (int)WiFi.softAPgetStationNum() : 0;
    o += ",\"nets\":"; o += webNetCount();
    o += ",\"build\":\"" __DATE__ " " __TIME__ "\"";
    o += ",\"theme\":\""; o += g_theme == THEME_KURENAI ? "kurenai" : "denko"; o += '"';
    o += ",\"ver\":\"" FW_VERSION "\",\"lang\":\""; o += LANG_CODE; o += '"';
    o += ",\"rst\":"; jsonStr(o, crumbLastReason()); o += ",\"rstStep\":"; jsonStr(o, crumbLastStep());
    o += ",\"ssid\":\""; o += webSsid(); o += "\"}";
    return true;
  }
  if (is("/api/ver")) {
    const esp_partition_t* run = esp_ota_get_running_partition();
    o = "{\"build\":\"" __DATE__ " " __TIME__ "\",\"slot\":\""; o += run ? run->label : "?";
    o += "\",\"max\":"; o += (uint32_t)ESP.getFreeSketchSpace();
    o += ",\"webui\":"; o += webuiFsReady() ? "true" : "false";
    o += ",\"webuiSha\":\""; o += webuiTabletSha();
    o += "\",\"webuiUsed\":"; o += (uint32_t)webuiFsUsedBytes();
    o += ",\"webuiTotal\":"; o += (uint32_t)webuiFsTotalBytes();
    o += '}';
    return true;
  }
  return false;
}

void webApiRegister(WebServer* srv) {
  if (!srv) return;
  for (const char* path : API_PATHS) {
    srv->on(path, [path] { HttpArgs a; String o; webApiHandle(path, a, o); webSendJson(o); });
  }
}
