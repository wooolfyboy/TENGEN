// ============================================================
//  ble_declarative.cpp — Passive BLE AD structure profile matcher.
//  Pure C++17 (zero Arduino deps). Profile table allocated in PSRAM.
// ============================================================
#include "ble/ble_declarative.h"
#include "core/decl_json.h"
#include "core/psram.h"

namespace {

static BleDeclProfile* s_profiles = nullptr;
static int             s_count    = 0;

static bool ensureAlloc() {
  if (!s_profiles) s_profiles = psAlloc<BleDeclProfile>(BLE_DECL_MAX);
  return s_profiles != nullptr;
}

static void parseByteField(const DeclJson& root, const char* key, BleByteField& f) {
  DeclJson sub;
  if (!root.getObj(key, sub)) return;
  int32_t iv = 0;
  if (sub.getInt("off", iv) && iv >= 0 && iv < 64) f.off = (int8_t)iv;
  if (sub.getInt("size", iv) && iv >= 1 && iv <= 4) f.size = (uint8_t)iv;
  bool b = false;
  if (sub.getBool("signed", b) && b) f.flags |= BLE_F_SIGNED;
  if (sub.getBool("be", b) && b) f.flags |= BLE_F_BE;
  if (sub.getBool("bool_nz", b) && b) f.flags |= BLE_F_BOOL_NZ;
  if (sub.getBool("bool_zero", b) && b) f.flags |= BLE_F_BOOL_ZERO;
  float fv = 0;
  if (sub.getFloat("scale", fv)) f.scale = fv;
  if (sub.getFloat("offset", fv)) f.offset = fv;
}

static bool evalByteField(const BleByteField& f, const uint8_t* v, uint8_t vl, float& outVal, bool& outBool) {
  if (f.off < 0 || f.size == 0 || f.size > 4 || (uint16_t)f.off + f.size > vl) return false;
  const uint8_t* p = v + f.off;
  uint32_t u = 0;
  if (f.flags & BLE_F_BE) {
    for (uint8_t i = 0; i < f.size; i++) u = (u << 8) | p[i];
  } else {
    for (uint8_t i = 0; i < f.size; i++) u |= ((uint32_t)p[i] << (8u * i));
  }

  int32_t val = (int32_t)u;
  if (f.flags & BLE_F_SIGNED) {
    uint32_t bits = f.size * 8u;
    uint32_t signMask = 1u << (bits - 1u);
    if (u & signMask) {
      uint32_t ext = (bits < 32u) ? (~((1u << bits) - 1u)) : 0u;
      val = (int32_t)(u | ext);
    }
  }
  outBool = (f.flags & BLE_F_BOOL_ZERO) ? (u == 0u) : (u != 0u);
  outVal = (float)val * f.scale + f.offset;
  return true;
}

static bool matchPayload(const BleDeclProfile& P, const uint8_t* v, uint8_t vl, BleDeclReading& r) {
  if (vl < P.minPayloadLen) return false;
  if (P.prefixLen > 0) {
    if (vl < P.prefixLen) return false;
    if (memcmp(v, P.prefix, P.prefixLen) != 0) return false;
  }

  bool any = false;
  float fv = 0.0f;
  bool bv = false;
  if (evalByteField(P.temp, v, vl, fv, bv))   { r.temp = fv; r.hasT = true; any = true; }
  if (evalByteField(P.hum, v, vl, fv, bv))    { r.hum = fv; r.hasH = true; any = true; }
  if (evalByteField(P.batt, v, vl, fv, bv))   { r.batt = (int)(fv + 0.5f); r.hasB = true; any = true; }
  if (evalByteField(P.press, v, vl, fv, bv))  { r.press = fv; r.hasP = true; any = true; }
  if (evalByteField(P.co2, v, vl, fv, bv))    { r.co2 = (int)(fv + 0.5f); r.hasCO2 = true; any = true; }
  if (evalByteField(P.lux, v, vl, fv, bv))    { r.lux = fv; r.hasLux = true; any = true; }
  if (evalByteField(P.door, v, vl, fv, bv))   { r.doorOpen = bv; r.hasDoor = true; any = true; }
  if (evalByteField(P.motion, v, vl, fv, bv)) { r.motion = bv; r.hasMotion = true; any = true; }
  if (evalByteField(P.leak, v, vl, fv, bv))   { r.leak = bv; r.hasLeak = true; any = true; }

  if (!any) return false;
  r.model = P.name;
  return true;
}

}  // namespace

bool bleDeclParseJson(const char* json, size_t len, BleDeclProfile& out) {
  out = BleDeclProfile();
  DeclJson J(json, len);
  if (!J.getStr("name", out.name, sizeof(out.name)) || !out.name[0]) return false;

  int32_t iv = 0;
  if (J.getInt("ad_type", iv)) out.adType = (uint8_t)iv;
  if (out.adType != 0x16 && out.adType != 0xFF) return false;

  if (!J.getInt("id16", iv)) return false;
  out.id16 = (uint16_t)iv;

  if (J.getInt("min_len", iv) && iv >= 1 && iv <= 64) out.minPayloadLen = (uint8_t)iv;
  uint8_t plen = 0;
  if (J.getHexBytes("prefix", out.prefix, sizeof(out.prefix), plen)) out.prefixLen = plen;

  DeclJson fields;
  const DeclJson& fObj = J.getObj("fields", fields) ? fields : J;
  parseByteField(fObj, "temp", out.temp);
  parseByteField(fObj, "hum", out.hum);
  parseByteField(fObj, "batt", out.batt);
  parseByteField(fObj, "press", out.press);
  parseByteField(fObj, "co2", out.co2);
  parseByteField(fObj, "lux", out.lux);
  parseByteField(fObj, "door", out.door);
  parseByteField(fObj, "motion", out.motion);
  parseByteField(fObj, "leak", out.leak);

  return out.temp.size > 0 || out.hum.size > 0 || out.press.size > 0 ||
         out.co2.size > 0 || out.lux.size > 0 || out.door.size > 0 ||
         out.motion.size > 0 || out.leak.size > 0;
}

void bleDeclClear() {
  s_count = 0;
}

bool bleDeclAdd(const BleDeclProfile& p) {
  if (!ensureAlloc() || s_count >= BLE_DECL_MAX || !p.name[0]) return false;
  s_profiles[s_count++] = p;
  return true;
}

int bleDeclCount() {
  return s_count;
}

const BleDeclProfile* bleDeclGet(int idx) {
  if (!s_profiles || idx < 0 || idx >= s_count) return nullptr;
  return &s_profiles[idx];
}

bool bleDeclDecode(const uint8_t* adv, size_t len, BleDeclReading& out) {
  out = BleDeclReading();
  if (!adv || len < 4 || s_count <= 0 || !s_profiles) return false;

  size_t i = 0;
  while (i + 1 < len) {
    uint8_t L = adv[i];
    if (L == 0 || i + 1 + L > len) break;
    uint8_t adType = adv[i + 1];
    const uint8_t* d = adv + i + 2;
    uint8_t dl = (uint8_t)(L - 1);

    if ((adType == 0x16 || adType == 0xFF) && dl >= 2) {
      uint16_t id16 = (uint16_t)(d[0] | ((uint16_t)d[1] << 8));
      const uint8_t* v = d + 2;
      uint8_t vl = (uint8_t)(dl - 2);
      for (int p = 0; p < s_count; p++) {
        const BleDeclProfile& P = s_profiles[p];
        if (P.adType == adType && P.id16 == id16) {
          if (matchPayload(P, v, vl, out)) return true;
        }
      }
    }
    i += 1 + L;
  }
  return false;
}
