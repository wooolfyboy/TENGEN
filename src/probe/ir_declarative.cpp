// ============================================================
//  ir_declarative.cpp — Data-driven IR burst parser (PDM / PWM).
//  Pure C++17 (zero Arduino deps). Profile table lives in PSRAM.
// ============================================================
#include "probe/ir_declarative.h"
#include "core/decl_json.h"
#include "core/psram.h"
#include <stdio.h>

namespace {

static IrDeclProfile* s_profiles = nullptr;
static int            s_count    = 0;

static bool ensureAlloc() {
  if (!s_profiles) s_profiles = psAlloc<IrDeclProfile>(IR_DECL_MAX);
  return s_profiles != nullptr;
}

static bool nearTol(uint32_t val, uint32_t target, uint32_t tolPct, uint32_t tolUs) {
  uint32_t tol = (target * tolPct) / 100u + tolUs;
  return (val + tol >= target) && (val <= target + tol);
}

static uint32_t sliceBits(uint64_t frame, uint8_t totalBits, uint8_t off, uint8_t len, bool lsbFirst) {
  if (len == 0 || len > 32 || (uint32_t)off + len > totalBits) return 0;
  uint64_t mask = (len == 32) ? 0xFFFFFFFFull : ((1ull << len) - 1ull);
  if (lsbFirst) {
    return (uint32_t)((frame >> off) & mask);
  }
  uint8_t shift = (uint8_t)(totalBits - off - len);
  return (uint32_t)((frame >> shift) & mask);
}

static bool matchProfile(const IrDeclProfile& P, const uint16_t* d, int n, IrDeclMatch& out) {
  if (!d || n < 3 || P.bits == 0 || P.bits > 64) return false;

  int i0 = 0;
  if (P.hdrMarkUs > 0) {
    if (P.repSpaceUs > 0 && n <= 4 &&
        nearTol(d[0], P.hdrMarkUs, P.tolPct, P.tolUs) &&
        nearTol(d[1], P.repSpaceUs, P.tolPct, P.tolUs)) {
      memset(&out, 0, sizeof(out));
      snprintf(out.proto, sizeof(out.proto), "%s", P.name);
      out.rep = true;
      out.brand = P.brand;
      return true;
    }
    if (!nearTol(d[0], P.hdrMarkUs, P.tolPct, P.tolUs) ||
        !nearTol(d[1], P.hdrSpaceUs, P.tolPct, P.tolUs)) {
      return false;
    }
    i0 = 2;
  }

  // Expect 2*bits (+/- trailing mark/gap tolerance)
  if (n < i0 + 2 * P.bits - 1 || n > i0 + 2 * P.bits + 2) return false;

  uint64_t frame = 0;
  for (int b = 0; b < P.bits; b++) {
    int idxMark = i0 + 2 * b;
    int idxSpace = idxMark + 1;
    uint32_t mk = d[idxMark];
    int bit = -1;

    if (P.mod == IR_MOD_PDM) {
      if (!nearTol(mk, P.markUs, P.tolPct, P.tolUs)) return false;
      if (idxSpace >= n) return false;
      uint32_t sp = d[idxSpace];
      if (nearTol(sp, P.oneUs, P.tolPct, P.tolUs)) bit = 1;
      else if (nearTol(sp, P.zeroUs, P.tolPct, P.tolUs)) bit = 0;
      else return false;
    } else {
      if (nearTol(mk, P.oneUs, P.tolPct, P.tolUs)) bit = 1;
      else if (nearTol(mk, P.zeroUs, P.tolPct, P.tolUs)) bit = 0;
      else return false;
      if (idxSpace < n && P.markUs > 0 && !nearTol(d[idxSpace], P.markUs, P.tolPct, P.tolUs)) {
        return false;
      }
    }

    if (P.lsbFirst) frame |= ((uint64_t)bit << b);
    else frame = (frame << 1) | (uint64_t)bit;
  }

  if (P.fixedLen > 0) {
    uint32_t fx = sliceBits(frame, P.bits, P.fixedBit, P.fixedLen, P.lsbFirst);
    if (fx != P.fixedVal) return false;
  }

  uint32_t addr = P.addrLen ? sliceBits(frame, P.bits, P.addrBit, P.addrLen, P.lsbFirst) : 0;
  uint32_t cmd  = P.cmdLen  ? sliceBits(frame, P.bits, P.cmdBit,  P.cmdLen,  P.lsbFirst) : 0;

  if (P.invCmdBit >= 0 && P.cmdLen > 0 && P.cmdLen <= 16) {
    uint32_t inv = sliceBits(frame, P.bits, (uint8_t)P.invCmdBit, P.cmdLen, P.lsbFirst);
    uint32_t mask = (P.cmdLen == 32) ? 0xFFFFFFFFu : ((1u << P.cmdLen) - 1u);
    if (((~cmd) & mask) != (inv & mask)) return false;
  }
  if (P.invAddrBit >= 0 && P.addrLen > 0 && P.addrLen <= 16) {
    uint32_t inv = sliceBits(frame, P.bits, (uint8_t)P.invAddrBit, P.addrLen, P.lsbFirst);
    uint32_t mask = (P.addrLen == 32) ? 0xFFFFFFFFu : ((1u << P.addrLen) - 1u);
    if (((~addr) & mask) != (inv & mask)) return false;
  }

  memset(&out, 0, sizeof(out));
  snprintf(out.proto, sizeof(out.proto), "%s", P.name);
  out.addr = addr;
  out.cmd = cmd;
  out.bits = P.bits;
  out.rep = false;
  out.toggle = (P.toggleBit >= 0) ? (uint8_t)sliceBits(frame, P.bits, (uint8_t)P.toggleBit, 1, P.lsbFirst) : 0;
  out.brand = P.brand;
  return true;
}

}  // namespace

bool irDeclParseJson(const char* json, size_t len, IrDeclProfile& out) {
  out = IrDeclProfile();
  DeclJson J(json, len);
  if (!J.getStr("name", out.name, sizeof(out.name)) || !out.name[0]) return false;
  J.getStr("brand", out.brand, sizeof(out.brand));

  char modBuf[12] = "";
  if (J.getStr("mod", modBuf, sizeof(modBuf))) {
    if (strcmp(modBuf, "pwm") == 0 || strcmp(modBuf, "PWM") == 0) out.mod = IR_MOD_PWM;
    else out.mod = IR_MOD_PDM;
  }

  int32_t iv = 0;
  if (J.getInt("hdr_mark_us", iv) && iv >= 0) out.hdrMarkUs = (uint16_t)iv;
  if (J.getInt("hdr_space_us", iv) && iv >= 0) out.hdrSpaceUs = (uint16_t)iv;
  if (J.getInt("rep_space_us", iv) && iv >= 0) out.repSpaceUs = (uint16_t)iv;
  if (J.getInt("mark_us", iv) && iv >= 0) out.markUs = (uint16_t)iv;
  if (J.getInt("zero_us", iv) && iv > 0) out.zeroUs = (uint16_t)iv;
  if (J.getInt("one_us", iv) && iv > 0) out.oneUs = (uint16_t)iv;
  if (J.getInt("tol_pct", iv) && iv > 0 && iv <= 60) out.tolPct = (uint16_t)iv;
  if (J.getInt("tol_us", iv) && iv >= 0 && iv <= 1000) out.tolUs = (uint16_t)iv;
  if (J.getInt("bits", iv) && iv > 0 && iv <= 64) out.bits = (uint8_t)iv;
  J.getBool("lsb", out.lsbFirst);

  if (J.getInt("addr_bit", iv) && iv >= 0 && iv < 64) out.addrBit = (uint8_t)iv;
  if (J.getInt("addr_len", iv) && iv >= 0 && iv <= 32) out.addrLen = (uint8_t)iv;
  if (J.getInt("cmd_bit", iv) && iv >= 0 && iv < 64) out.cmdBit = (uint8_t)iv;
  if (J.getInt("cmd_len", iv) && iv >= 0 && iv <= 32) out.cmdLen = (uint8_t)iv;
  if (J.getInt("fixed_bit", iv) && iv >= 0 && iv < 64) out.fixedBit = (uint8_t)iv;
  if (J.getInt("fixed_len", iv) && iv >= 0 && iv <= 32) out.fixedLen = (uint8_t)iv;
  if (J.getInt("fixed_val", iv)) out.fixedVal = (uint32_t)iv;
  if (J.getInt("toggle_bit", iv) && iv >= 0 && iv < 64) out.toggleBit = (int8_t)iv;
  if (J.getInt("inv_cmd_bit", iv) && iv >= 0 && iv < 64) out.invCmdBit = (int8_t)iv;
  if (J.getInt("inv_addr_bit", iv) && iv >= 0 && iv < 64) out.invAddrBit = (int8_t)iv;

  return out.bits > 0 && out.zeroUs > 0 && out.oneUs > 0;
}

void irDeclClear() {
  s_count = 0;
}

bool irDeclAdd(const IrDeclProfile& p) {
  if (!ensureAlloc() || s_count >= IR_DECL_MAX || !p.name[0]) return false;
  s_profiles[s_count++] = p;
  return true;
}

int irDeclCount() {
  return s_count;
}

const IrDeclProfile* irDeclGet(int idx) {
  if (!s_profiles || idx < 0 || idx >= s_count) return nullptr;
  return &s_profiles[idx];
}

bool irDeclDecode(const uint16_t* d, int n, IrDeclMatch& out) {
  if (!s_profiles || s_count <= 0) return false;
  for (int i = 0; i < s_count; i++) {
    if (matchProfile(s_profiles[i], d, n, out)) return true;
  }
  return false;
}

const char* irDeclBrand(const char* proto) {
  if (!s_profiles || !proto) return nullptr;
  for (int i = 0; i < s_count; i++) {
    if (strcmp(s_profiles[i].name, proto) == 0) {
      return s_profiles[i].brand[0] ? s_profiles[i].brand : s_profiles[i].name;
    }
  }
  return nullptr;
}
