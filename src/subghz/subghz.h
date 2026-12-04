// ============================================================
//  subghz.h — Sub-GHz section (CC1101, receive only)
// ============================================================
#pragma once
#include <Arduino.h>
#include "core/section.h"

extern const Section subghzSection;

// web page (Web section)
bool subWebUse(int mode, int band);     // enable receive in the given mode/band
bool subWebIs24G();
void subWebTick(uint32_t now);
void subWebStop();
void subSleepIfUnleased();
void subJson(String& out);
bool subSpecCbor(uint8_t* out, size_t cap, size_t& lenOut);
