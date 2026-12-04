// ============================================================
//  web_internal.h — internal hooks shared across web.cpp,
//  web_ota.cpp, web_api.cpp, and web_sse.cpp.
// ============================================================
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <Arduino.h>

class WebServer;

struct ApiArgs {
  virtual String get(const char* k) const = 0;
  virtual bool has(const char* k) const = 0;
  virtual ~ApiArgs() {}
};

struct WebSseDemand {
  int  n;
  bool ble, wifi, snd, wx, sens, ir, nfc, loc;
  int  subM, subB;
};

// web.cpp accessors & helpers
WebServer*    webServer();
const char*   webSsid();
const char*   webPass();
uint32_t      webReqs();
void          webBumpReqs();
void          webResetBleWanted();
bool          webIsOn();
bool          webIsOk();
int           webNetCount();
const String& webWifiJson();
uint32_t      webWifiGen();
uint32_t      webScanMs();
bool          webSubOn();
bool          webSndOn();
bool          webIrOn();
bool          webNfcOn();
void          webTouchSub(int mode, int band);
void          webTouchSens(int band);
void          webTouchSnd();
void          webTouchLoc();
bool          webDiagStart(const char* bssidStr, const char* ssid, int ch, int bw, String& err);
void          webDiagStop();
uint8_t       webApChannel();
bool          webOriginAllowed(const char* orig);
void          webSendJson(const String& s);
int            webTabletRead(size_t offset, uint8_t* out, size_t len);
void           webTabletClose();
size_t         webTabletGzLen();
const char*    webTabletSha();

// web_ota.cpp
void otaFreeHead();
void otaUpload();
void otaDone();
void otaWebuiUpload();
void otaWebuiDone();

// web_api.cpp
bool webApiHandle(const char* path, const ApiArgs& A, String& o);
void webApiRegister(WebServer* srv);

// web_sse.cpp
void         webSseStart();
void         webSseStop();
void         webWsUpgrade();
void         webSseTick(uint32_t now);
WebSseDemand webSseGetDemand();
int          webSseDrawInfo(char* streamsOut, size_t n, uint32_t& bytesOut);
