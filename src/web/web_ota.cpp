// ============================================================
//  web_ota.cpp — Wi-Fi firmware update (OTA) handler.
//  Accepts plain firmware.bin or merged 0x0 images.
// ============================================================
#include <Arduino.h>
#include <WebServer.h>
#include <Update.h>
#include <esp_partition.h>
#include <string.h>
#include "web/web.h"
#include "web/web_internal.h"
#include "web/webui_fs.h"
#include "ble/ble.h"
#include "core/crumb.h"
#include "core/jsonutil.h"
#include "core/radio_sched.h"
#include "core/event_bus.h"

static int      s_otaPct = -1;                  // -1: no upload
static String   s_otaErr;
static uint8_t* s_otaHead = nullptr;            // first 0x8002 bytes: decide whether the file is merged
static size_t   s_otaHeadN = 0, s_otaPos = 0, s_otaSkip = 0;
static bool     s_otaStarted = false;
static const size_t OTA_PROBE = 0x8002, OTA_APP_OFS = 0x10000;

void otaFreeHead() {
  if (s_otaHead) { free(s_otaHead); s_otaHead = nullptr; }
}

static void otaDrawProgress() {
  WebView v = { webSsid(), webPass(), "192.168.4.1", 1, webReqs(), true, "update" };
  drawWebOta(v, s_otaPct, s_otaErr.c_str());
}

static bool otaWrite(uint8_t* d, size_t n) {
  // skip the bootloader and partition table of a merged file
  if (s_otaSkip) {
    size_t k = min(n, s_otaSkip);
    d += k; n -= k; s_otaSkip -= k;
    if (!n) return true;
  }
  if (!s_otaStarted) {
    if (d[0] != 0xE9) { s_otaErr = "not an ESP32 firmware file"; return false; }
    if (!Update.begin(UPDATE_SIZE_UNKNOWN)) { s_otaErr = Update.errorString(); return false; }
    s_otaStarted = true;
  }
  crumbFeed();                                     // flash writing is slow; tell the watchdog we are alive
  if (Update.write(d, n) != n) { s_otaErr = Update.errorString(); return false; }
  return true;
}

void otaUpload() {
  WebServer* srv = webServer();
  if (!srv) return;
  HTTPUpload& up = srv->upload();
  if (up.status == UPLOAD_FILE_START) {
    s_otaErr = ""; s_otaPct = 0; s_otaPos = 0; s_otaHeadN = 0; s_otaSkip = 0; s_otaStarted = false;
    radioLease(RC_OTA, R_WIFI_AP, RP_EXCLUSIVE);   // all airtime goes exclusively to the upload
    radioSchedTick(millis());
    eventBus().publish(BusEvent{ EV_OTA_STATE, millis(), 1, 0, nullptr });
    if (!s_otaHead) s_otaHead = (uint8_t*)malloc(OTA_PROBE);
    if (!s_otaHead) s_otaErr = "no memory";
    otaDrawProgress();
  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (s_otaErr.length()) return;
    uint8_t* d = up.buf; size_t n = up.currentSize;
    s_otaPos += n;
    if (s_otaHeadN < OTA_PROBE && s_otaHead) {     // collect the file head
      size_t k = min(n, OTA_PROBE - s_otaHeadN);
      memcpy(s_otaHead + s_otaHeadN, d, k);
      s_otaHeadN += k; d += k; n -= k;
      if (s_otaHeadN < OTA_PROBE) return;
      bool merged = s_otaHead[0x8000] == 0xAA && s_otaHead[0x8001] == 0x50;   // partition table at 0x8000
      bool ok = true;
      if (merged) s_otaSkip = OTA_APP_OFS - OTA_PROBE;                        // skip the rest up to 0x10000
      else ok = otaWrite(s_otaHead, OTA_PROBE);
      otaFreeHead();                                                          // release 32 KB probe buffer immediately
      if (!ok) return;
    }
    if (n && !otaWrite(d, n)) return;
    static uint32_t lastDraw = 0;
    if (millis() - lastDraw > 400) {               // device screen: progress
      lastDraw = millis();
      long cl = srv->header("Content-Length").toInt();
      size_t est = cl > 100000 ? (size_t)cl : 2100000;
      s_otaPct = min(99, (int)((uint64_t)s_otaPos * 100 / est));
      otaDrawProgress();
    }
  } else if (up.status == UPLOAD_FILE_END) {
    otaFreeHead();
    if (!s_otaErr.length() && s_otaHeadN < OTA_PROBE)                // file smaller than 32 KB
      s_otaErr = "file is too small";
    if (!s_otaErr.length() && !Update.end(true)) s_otaErr = Update.errorString();
    if (s_otaErr.length() && s_otaStarted) Update.abort();
    s_otaPct = s_otaErr.length() ? -2 : 100;
    otaDrawProgress();
  } else if (up.status == UPLOAD_FILE_ABORTED) {
    otaFreeHead();
    if (s_otaStarted) Update.abort();
    radioRelease(RC_OTA);
    radioSchedTick(millis());
    eventBus().publish(BusEvent{ EV_OTA_STATE, millis(), 0, 0, nullptr });
    s_otaErr = "upload interrupted"; s_otaPct = -2;
    otaDrawProgress();
  }
}

void otaDone() {
  otaFreeHead();
  webBumpReqs();
  WebServer* srv = webServer();
  bool ok = s_otaPct == 100 && !s_otaErr.length();
  String o = "{\"ok\":"; o += ok ? "true" : "false";
  o += ",\"err\":"; jsonStr(o, s_otaErr.c_str()); o += '}';
  if (srv) {
    srv->client().setNoDelay(true);
    srv->send(200, "application/json", o);
  }
  if (ok) {                                        // reply to the phone and reboot into the new firmware
    delay(600);
    ESP.restart();
  }
  s_otaPct = -1;
  radioRelease(RC_OTA);
  radioSchedTick(millis());
  eventBus().publish(BusEvent{ EV_OTA_STATE, millis(), 0, 0, nullptr });
  webResetBleWanted();                             // scheduler restores lower-priority leases automatically
}

// ============================================================
//  WebUI LittleFS partition OTA (/update-webui)
// ============================================================
static const esp_partition_t* s_wuiPart   = nullptr;
static size_t                 s_wuiPos    = 0;
static size_t                 s_wuiErased = 0;
static int                    s_wuiPct    = -1;
static String                 s_wuiErr;
static uint8_t                s_wuiHead[64];
static size_t                 s_wuiHeadN  = 0;

static bool hasLittleFsMagic(const uint8_t* buf, size_t n) {
  if (n < 16) return false;
  for (size_t i = 0; i + 8 <= n; i++) {
    if (memcmp(buf + i, "littlefs", 8) == 0) return true;
  }
  return false;
}

static bool webuiWriteChunk(const uint8_t* d, size_t n) {
  if (!s_wuiPart || n == 0) return true;
  if (s_wuiPos + n > s_wuiPart->size) {
    s_wuiErr = "webui image too large";
    return false;
  }
  if (s_wuiPos + n > s_wuiErased) {
    size_t need = (s_wuiPos + n + 4095U) & ~4095U;
    if (need > s_wuiPart->size) need = s_wuiPart->size;
    size_t esz = need - s_wuiErased;
    crumbFeed();
    esp_err_t ee = esp_partition_erase_range(s_wuiPart, s_wuiErased, esz);
    if (ee != ESP_OK) {
      s_wuiErr = "partition erase failed";
      return false;
    }
    s_wuiErased = need;
  }
  crumbFeed();
  if (esp_partition_write(s_wuiPart, s_wuiPos, d, n) != ESP_OK) {
    s_wuiErr = "partition write failed";
    return false;
  }
  s_wuiPos += n;
  return true;
}

void otaWebuiUpload() {
  WebServer* srv = webServer();
  if (!srv) return;
  HTTPUpload& up = srv->upload();
  if (up.status == UPLOAD_FILE_START) {
    s_wuiErr = "";
    s_wuiPct = 0;
    s_wuiPos = 0;
    s_wuiErased = 0;
    s_wuiHeadN = 0;
    radioLease(RC_OTA, R_WIFI_AP, RP_EXCLUSIVE);
    radioSchedTick(millis());
    eventBus().publish(BusEvent{ EV_OTA_STATE, millis(), 1, 0, nullptr });
    webuiFsUnmount();
    s_wuiPart = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "webui");
    if (!s_wuiPart) s_wuiErr = "webui partition missing";
  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (s_wuiErr.length()) return;
    const uint8_t* d = up.buf;
    size_t n = up.currentSize;
    if (s_wuiHeadN < sizeof(s_wuiHead)) {
      size_t k = min(n, sizeof(s_wuiHead) - s_wuiHeadN);
      memcpy(s_wuiHead + s_wuiHeadN, d, k);
      s_wuiHeadN += k;
      d += k;
      n -= k;
      if (s_wuiHeadN < sizeof(s_wuiHead)) return;
      if (!hasLittleFsMagic(s_wuiHead, s_wuiHeadN)) {
        s_wuiErr = "not a LittleFS webui image";
        return;
      }
      if (!webuiWriteChunk(s_wuiHead, s_wuiHeadN)) return;
    }
    if (n && !webuiWriteChunk(d, n)) return;
    if (s_wuiPart && s_wuiPart->size > 0) {
      s_wuiPct = min(99, (int)((uint64_t)s_wuiPos * 100 / s_wuiPart->size));
    }
  } else if (up.status == UPLOAD_FILE_END) {
    if (!s_wuiErr.length() && s_wuiHeadN < sizeof(s_wuiHead)) {
      s_wuiErr = "file is too small";
    }
    if (!s_wuiErr.length()) {
      if (!webuiFsRemount() || !webuiFsReady()) {
        s_wuiErr = "invalid webui bundle";
      } else {
        s_wuiPct = 100;
      }
    }
    if (s_wuiErr.length()) s_wuiPct = -2;
  } else if (up.status == UPLOAD_FILE_ABORTED) {
    s_wuiErr = "upload interrupted";
    s_wuiPct = -2;
    webuiFsRemount();
    radioRelease(RC_OTA);
    radioSchedTick(millis());
    eventBus().publish(BusEvent{ EV_OTA_STATE, millis(), 0, 0, nullptr });
    webResetBleWanted();
  }
}

void otaWebuiDone() {
  webBumpReqs();
  WebServer* srv = webServer();
  bool ok = s_wuiPct == 100 && !s_wuiErr.length() && webuiFsReady();
  String o = "{\"ok\":"; o += ok ? "true" : "false";
  o += ",\"err\":"; jsonStr(o, s_wuiErr.c_str());
  o += ",\"sha\":\""; o += webuiTabletSha();
  o += "\",\"gz\":"; o += (unsigned)webuiTabletGzLen();
  o += '}';
  if (srv) {
    srv->client().setNoDelay(true);
    srv->send(200, "application/json", o);
  }
  s_wuiPct = -1;
  radioRelease(RC_OTA);
  radioSchedTick(millis());
  eventBus().publish(BusEvent{ EV_OTA_STATE, millis(), 0, 0, nullptr });
  webResetBleWanted();
}
