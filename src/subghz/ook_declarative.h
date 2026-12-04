// ============================================================
//  ook_declarative.h — Data-driven 433/868 MHz OOK decoder profiles.
//  Pure C++17 (zero Arduino deps); profile tables allocated in PSRAM.
// ============================================================
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "subghz/ook.h"

#define OOK_DECL_MAX 16

enum OokDeclMod : uint8_t {
  OOK_MOD_PPM = 0,
  OOK_MOD_PWM = 1,
  OOK_MOD_MANCHESTER = 2,
};

enum OokDeclCheck : uint8_t {
  OOK_CHK_NONE = 0,
  OOK_CHK_CRC8 = 1,
  OOK_CHK_CRC8_REF = 2,
  OOK_CHK_SUM8 = 3,
  OOK_CHK_XOR8 = 4,
  OOK_CHK_NIBBLE_SUM4 = 5,
};

enum OokFieldFlags : uint8_t {
  OOK_F_SIGNED  = 1 << 0,
  OOK_F_LSB     = 1 << 1,
  OOK_F_SIGNMAG = 1 << 2,
  OOK_F_INVERT  = 1 << 3,
};

struct OokBitField {
  int8_t  bit = -1;
  uint8_t len = 0;
  uint8_t flags = 0;
  float   scale = 1.0f;
  float   offset = 0.0f;
};

struct OokDeclProfile {
  char     name[24] = "";
  uint8_t  kind = OOK_TH;
  uint8_t  mod = OOK_MOD_PPM;
  uint16_t shortUs = 500;
  uint16_t longUs = 1500;
  uint16_t syncUs = 0;
  uint16_t gapLimUs = 0;
  uint16_t resetUs = 4000;
  uint16_t tolUs = 0;
  bool     invertBits = false;
  uint8_t  minBits = 24;
  uint8_t  maxBits = 64;
  uint8_t  minRepeats = 2;
  uint8_t  syncBits = 0;
  uint8_t  stripBits = 0;
  uint16_t syncVal = 0;
  uint8_t  checkMode = OOK_CHK_NONE;
  uint8_t  crcPoly = 0x31;
  uint8_t  crcInit = 0x00;
  uint8_t  crcXorOut = 0x00;
  uint8_t  crcStartByte = 0;
  uint8_t  crcLenBytes = 0;
  uint8_t  crcByteIdx = 0;
  OokBitField id;
  OokBitField ch;
  OokBitField temp;
  OokBitField hum;
  OokBitField bat;
  OokBitField btn;
  float    tempMin = -50.0f;
  float    tempMax = 85.0f;
};

bool ookDeclParseJson(const char* json, size_t len, OokDeclProfile& out);
void ookDeclClear();
bool ookDeclAdd(const OokDeclProfile& p);
int  ookDeclCount();
const OokDeclProfile* ookDeclGet(int idx);
int  ookDeclDecode(const OokTrain& t, OokMsg* out, int maxOut);
