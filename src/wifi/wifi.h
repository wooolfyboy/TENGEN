// ============================================================
//  wifi.h — Wi-Fi section (receive-only)
// ============================================================
#pragma once
#include "core/section.h"

void wifiRadioOff();             // turn Wi-Fi off (scanner + repeater; before enabling Bluetooth)
void wifiScannerOff();           // stop only the passive Wi-Fi scanner

// Fixed-channel 60s passive network diagnostics (reuses Air activity promiscuous capture)
bool     wifiDiagStart(const uint8_t bssid[6], const char* ssid, uint8_t ch, uint8_t bw,
                       const uint8_t* excludeMac, bool softApActive);
void     wifiDiagStop();
void     wifiDiagTick(uint32_t now);
bool     wifiDiagActive();
uint32_t wifiDiagGen();
void     wifiDiagJson(String& o);

extern const Section wifiSection;
