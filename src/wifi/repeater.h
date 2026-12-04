// ============================================================
//  repeater.h — Wi-Fi Repeater / NAT Router section (ESP32-S3 AP+STA + NAPT)
// ============================================================
#pragma once
#include <Arduino.h>
#include "core/section.h"

void repeaterBegin();                 // load saved NVS config at boot
void repeaterBgTick(uint32_t now);    // lightweight non-blocking tick from loop()
void repeaterStop();                  // disable NAPT, stop AP+STA, free resources
bool repeaterIsRunning();             // true while repeater is active

extern const Section repeaterSection;
