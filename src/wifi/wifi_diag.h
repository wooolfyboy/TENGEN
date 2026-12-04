// ============================================================
//  wifi_diag.h — Fixed-channel 60s passive network diagnostics
//  (shares Air activity promiscuous RX callback in wifi.cpp).
// ============================================================
#pragma once
#include <Arduino.h>
#include <esp_wifi.h>

bool     wifiDiagRx(const wifi_promiscuous_pkt_t* p, wifi_promiscuous_pkt_type_t type);
bool     wifiDiagBegin(const uint8_t bssid[6], const char* ssid, uint8_t ch, uint8_t bw,
                       const uint8_t* excludeMac, bool softApActive, wifi_promiscuous_cb_t rxCb);
void     wifiDiagStop();
void     wifiDiagTick(uint32_t now);
bool     wifiDiagActive();
uint32_t wifiDiagGen();
void     wifiDiagJson(String& o);
