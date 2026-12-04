// ============================================================
//  repeater_model.h — shared state between repeater.cpp (NAT/Wi-Fi engine)
//  and repeater_screens.cpp (HUD screens + rotary text editor).
// ============================================================
#pragma once
#include <Arduino.h>

enum RepScreen { R_STATUS = 0, R_SCAN, R_APCFG, R_NUM };

enum RepState : uint8_t {
  REP_OFF = 0,
  REP_CONNECTING,
  REP_ONLINE,
  REP_RECONNECTING,
  REP_ERROR
};

struct RepConfig {
  char staSsid[33];
  char staPass[65];
  char apSsid[33];
  char apPass[65];
};

static const int REP_SPARK_N = 60;
static const int REP_SCAN_MAX = 32;

struct RepScanNet {
  char    ssid[33];
  int8_t  rssi;
  uint8_t ch;
  uint8_t enc;
};

struct RepRuntime {
  RepState state;
  bool     running;
  bool     apUp;
  bool     naptOn;
  int8_t   rssi;                      // live STA RSSI in dBm (-127 = none)
  int8_t   spark[REP_SPARK_N];
  int      sparkN;
  uint8_t  channel;                   // current 2.4 GHz channel (AP follows STA)
  uint8_t  clients;                   // connected AP stations
  char     staIp[16];
  char     apIp[16];
  char     dnsIp[16];
  uint32_t upSinceMs;
  uint32_t reconnects;
  char     statusMsg[40];
  // Live diagnostics (updated every 500 ms)
  float    dlMbps;                    // AP->client throughput (Mbps)
  float    ulMbps;                    // client->AP throughput (Mbps)
  uint16_t freeRamKb;                 // free internal DRAM (KB)
  bool     psNone;                    // verified WIFI_PS_NONE active
};

extern bool g_repDirty;               // forces immediate HUD redraw on state/input change

// On-screen rotary text editor (for STA pass, AP SSID, AP pass)
enum RepEditTarget : uint8_t {
  EDIT_NONE = 0,
  EDIT_STA_PASS,
  EDIT_AP_SSID,
  EDIT_AP_PASS,
  EDIT_STA_SSID
};

enum RepCharset : uint8_t {
  CS_LOWER = 0,
  CS_UPPER,
  CS_SYM,
  CS_NUM
};

struct RepEditor {
  bool          active;
  RepEditTarget target;
  char          title[32];
  char          buf[65];
  int           maxLen;
  int           minLen;               // 0 allowed for open pass; 8 for WPA2 if non-empty
  bool          wpaPass;              // true -> allow empty OR >= 8 chars
  RepCharset    cs;
  int           cursor;               // index into action keys + charset
  char          err[36];
};

extern RepConfig  g_repCfg;
extern RepRuntime g_rep;
extern RepEditor  g_repEd;

extern RepScanNet g_repScan[REP_SCAN_MAX];
extern int        g_repScanN;
extern int        g_repScanSel;
extern int        g_repScanTop;
extern bool       g_repScanning;
extern bool       g_repScanned;
extern bool       g_repScanPrompt;    // true if repeater was active and user must confirm stop+scan

extern int        g_repCfgSel;        // selected row in R_APCFG

// Editor key layout helpers (shared between input & draw)
const char* repCharsetStr(RepCharset cs);
int         repEditorKeyCount();

// Screens (repeater_screens.cpp)
void drawRepStatus(uint32_t now);
void drawRepScan(uint32_t now);
void drawRepApCfg(uint32_t now);
void drawRepEditor(uint32_t now);
