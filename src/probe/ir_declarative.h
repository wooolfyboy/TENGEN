// ============================================================
//  ir_declarative.h — Data-driven IR remote protocol profiles.
//  Pure C++17 (zero Arduino deps); profile table allocated in PSRAM.
// ============================================================
#pragma once
#include <stddef.h>
#include <stdint.h>

#define IR_DECL_MAX 16

enum IrDeclMod : uint8_t {
  IR_MOD_PDM = 0,  // fixed mark, gap encodes 0/1
  IR_MOD_PWM = 1,  // mark encodes 0/1, fixed space
};

struct IrDeclProfile {
  char     name[12] = "";
  char     brand[28] = "";
  uint8_t  mod = IR_MOD_PDM;
  uint16_t hdrMarkUs = 0;
  uint16_t hdrSpaceUs = 0;
  uint16_t repSpaceUs = 0;
  uint16_t markUs = 560;
  uint16_t zeroUs = 560;
  uint16_t oneUs = 1690;
  uint16_t tolPct = 30;
  uint16_t tolUs = 100;
  uint8_t  bits = 32;
  bool     lsbFirst = true;
  uint8_t  addrBit = 0;
  uint8_t  addrLen = 8;
  uint8_t  cmdBit = 16;
  uint8_t  cmdLen = 8;
  uint8_t  fixedBit = 0;
  uint8_t  fixedLen = 0;
  int8_t   toggleBit = -1;
  int8_t   invCmdBit = -1;
  int8_t   invAddrBit = -1;
  uint32_t fixedVal = 0;
};

struct IrDeclMatch {
  char        proto[12] = "";
  uint32_t    addr = 0;
  uint32_t    cmd = 0;
  uint8_t     bits = 0;
  bool        rep = false;
  uint8_t     toggle = 0;
  const char* brand = "";
};

bool irDeclParseJson(const char* json, size_t len, IrDeclProfile& out);
void irDeclClear();
bool irDeclAdd(const IrDeclProfile& p);
int  irDeclCount();
const IrDeclProfile* irDeclGet(int idx);
bool irDeclDecode(const uint16_t* d, int n, IrDeclMatch& out);
const char* irDeclBrand(const char* proto);
