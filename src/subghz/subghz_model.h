// ============================================================
//  subghz_model.h — Sub-GHz section data shared by logic
//  (subghz.cpp) and screens (subghz_screens.cpp)
// ============================================================
#pragma once
#include <Arduino.h>

enum { G_SPECTRUM = 0, G_MONITOR, G_SENSORS, G_NUM };   // SENSORS = monitor + packet parsing (sensors.h)

enum { BAND_315 = 0, BAND_433 = 1, BAND_868 = 2, BAND_915 = 3, BAND_24G = 4, N_BANDS = 5 };
static const int N_CC_BANDS = 4;

struct Band { const char* name; float lo, hi, mon; };   // sweep band and monitor frequency
static const Band BANDS[N_BANDS] = {
  { "315 MHz",  313.0f,  317.0f,  315.00f },
  { "433 MHz",  431.92f, 435.92f, 433.92f },
  { "868 MHz",  866.3f,  870.3f,  868.30f },
  { "915 MHz",  913.0f,  917.0f,  915.00f },
  { "2.4 GHz", 2400.0f, 2525.0f, 2440.00f },
};

static inline bool subBandIs24G(int b) { return b == BAND_24G; }

extern int  g_gMode, g_band;
extern bool g_ccOk, g_ccTried;
extern uint8_t g_ccVersion;

// SPECTRUM
#define SP_N 96
#define WF_ROWS 56
extern int8_t  g_spCur[SP_N], g_spPeak[SP_N];
extern uint8_t (*g_wf)[SP_N];                // waterfall: dBm + 120 (WF_ROWS rows, in external memory)
extern int     g_wfHead, g_wfCount;
float spFreq(int i);

// MONITOR
#define MON_N 300
extern int8_t   g_mon[MON_N];
extern int      g_monN;
extern float    g_floor;                     // noise level
extern bool     g_burst;
extern uint32_t g_events;
struct Burst { uint32_t t; uint16_t durMs; int8_t peak; };
#define EV_N 6
extern Burst    g_ev[EV_N];
extern int      g_evN;
static const int BURST_ON_DB = 12, BURST_OFF_DB = 7;

// screens (subghz_screens.cpp)
void drawSpectrum();
void drawMonitor(uint32_t now);
void drawCcMissing();
void drawSensors(uint32_t now);
void drawNrf24Spectrum();
void drawNrf24Missing();
