// ============================================================
//  ble_declarative.h — Data-driven passive BLE sensor profiles.
//  Pure C++17 (zero Arduino deps); profile table allocated in PSRAM.
// ============================================================
#pragma once
#include <stddef.h>
#include <stdint.h>

#define BLE_DECL_MAX 16

enum BleFieldFlags : uint8_t {
  BLE_F_SIGNED    = 1 << 0,
  BLE_F_BE        = 1 << 1,
  BLE_F_BOOL_NZ   = 1 << 2,
  BLE_F_BOOL_ZERO = 1 << 3,
};

struct BleByteField {
  int8_t  off = -1;
  uint8_t size = 0;
  uint8_t flags = 0;
  float   scale = 1.0f;
  float   offset = 0.0f;
};

struct BleDeclProfile {
  char     name[20] = "";
  uint8_t  adType = 0xFF;        // 0x16 (Service Data 16-bit UUID) or 0xFF (Manufacturer Data CID)
  uint16_t id16 = 0;             // little-endian 16-bit UUID or Company ID
  uint8_t  minPayloadLen = 1;    // min bytes AFTER the 2-byte id16
  uint8_t  prefixLen = 0;
  uint8_t  prefix[4] = {};
  BleByteField temp;
  BleByteField hum;
  BleByteField batt;
  BleByteField press;
  BleByteField co2;
  BleByteField lux;
  BleByteField door;
  BleByteField motion;
  BleByteField leak;
};

struct BleDeclReading {
  bool  hasT = false, hasH = false, hasB = false, hasP = false, hasCO2 = false;
  bool  hasDoor = false, doorOpen = false;
  bool  hasMotion = false, motion = false;
  bool  hasLeak = false, leak = false;
  bool  hasLux = false;
  float temp = 0.0f;
  float hum  = 0.0f;
  int   batt = 0;
  float press = 0.0f;
  int   co2 = 0;
  float lux = 0.0f;
  const char* model = "";
};

bool bleDeclParseJson(const char* json, size_t len, BleDeclProfile& out);
void bleDeclClear();
bool bleDeclAdd(const BleDeclProfile& p);
int  bleDeclCount();
const BleDeclProfile* bleDeclGet(int idx);
bool bleDeclDecode(const uint8_t* adv, size_t len, BleDeclReading& out);
