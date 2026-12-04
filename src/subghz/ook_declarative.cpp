// ============================================================
//  ook_declarative.cpp — Declarative OOK protocol engine (PPM/PWM/Manchester).
//  Pure C++17 (zero Arduino deps). All large tables allocated in PSRAM.
// ============================================================
#include "subghz/ook_declarative.h"
#include "core/decl_json.h"
#include "core/psram.h"
#include <stdlib.h>

namespace {

static constexpr int DECL_ROWS = 48;
static constexpr int DECL_BYTES = 12;

struct DeclBits {
  uint8_t  b[DECL_ROWS][DECL_BYTES];
  uint16_t len[DECL_ROWS];
  int      rows;

  void clear() { memset(this, 0, sizeof(*this)); }

  void add(int bit) {
    if (rows == 0) rows = 1;
    uint16_t& L = len[rows - 1];
    if (L < DECL_BYTES * 8 && bit) b[rows - 1][L >> 3] |= (uint8_t)(0x80u >> (L & 7));
    if (L < 0xFFFFu) L++;
  }

  void newRow() {
    if (rows == 0) rows = 1;
    if (rows < DECL_ROWS) { rows++; return; }
    len[rows - 1] = 0;
    memset(b[rows - 1], 0, DECL_BYTES);
  }

  void sync() {
    if (rows == 0) rows = 1;
    if (len[rows - 1]) newRow();
  }

  bool same(int i, int j) const {
    if (len[i] != len[j]) return false;
    int n = len[i] > DECL_BYTES * 8 ? DECL_BYTES * 8 : (int)len[i];
    for (int k = 0; k < n / 8; k++) if (b[i][k] != b[j][k]) return false;
    int r = n & 7;
    if (r && ((b[i][n / 8] ^ b[j][n / 8]) & (0xFFu << (8 - r)))) return false;
    return true;
  }

  void invert() {
    for (int i = 0; i < rows; i++) {
      for (int k = 0; k < DECL_BYTES; k++) b[i][k] = (uint8_t)~b[i][k];
    }
  }

  void extract(int r, int off, uint8_t* out, int nbits) const {
    memset(out, 0, (size_t)((nbits + 7) / 8));
    for (int i = 0; i < nbits; i++) {
      int s = off + i;
      if (s >= DECL_BYTES * 8) break;
      if (b[r][s >> 3] & (0x80u >> (s & 7))) out[i >> 3] |= (uint8_t)(0x80u >> (i & 7));
    }
  }
};

static OokDeclProfile* s_profiles = nullptr;
static int             s_count    = 0;
static DeclBits*       s_bits     = nullptr;

static bool ensureAlloc() {
  if (!s_profiles) s_profiles = psAlloc<OokDeclProfile>(OOK_DECL_MAX);
  if (!s_bits) s_bits = psAlloc<DeclBits>(1);
  return s_profiles != nullptr && s_bits != nullptr;
}

static bool matchTol(uint16_t val, uint16_t target, uint16_t tolUs) {
  if (!target) return false;
  uint16_t tol = tolUs ? tolUs : (uint16_t)(target / 3 + 50);
  int diff = (int)val - (int)target;
  if (diff < 0) diff = -diff;
  return diff <= (int)tol;
}

static void sliceProfile(const OokTrain& T, const OokDeclProfile& P, DeclBits& B) {
  B.clear();
  if (P.mod == OOK_MOD_PPM) {
    uint16_t mid = (uint16_t)((P.shortUs + P.longUs) / 2);
    for (int i = 0; i < T.n; i++) {
      uint16_t g = T.g[i];
      if (P.syncUs && matchTol(g, P.syncUs, P.tolUs)) { B.sync(); continue; }
      if (P.resetUs && g >= P.resetUs) { B.newRow(); continue; }
      if (P.gapLimUs && g >= P.gapLimUs) { B.newRow(); continue; }
      B.add(g > mid ? 1 : 0);
    }
  } else if (P.mod == OOK_MOD_PWM) {
    uint16_t mid = (uint16_t)((P.shortUs + P.longUs) / 2);
    for (int i = 0; i < T.n; i++) {
      uint16_t p = T.p[i], g = T.g[i];
      if (P.syncUs && matchTol(p, P.syncUs, P.tolUs)) { B.sync(); continue; }
      B.add(p > mid ? 1 : 0);
      if ((P.gapLimUs && g >= P.gapLimUs) || (P.resetUs && g >= P.resetUs)) B.newRow();
    }
  } else {
    // Manchester (IEEE / Thomas): shortUs = half-bit, longUs = full-bit (~2*shortUs)
    uint16_t half = P.shortUs ? P.shortUs : 500;
    uint16_t full = P.longUs ? P.longUs : (uint16_t)(half * 2);
    uint16_t tol = P.tolUs ? P.tolUs : (uint16_t)(half / 2);
    bool haveHalf = false;
    int firstLevel = 0;
    auto pushSym = [&](int lvl, uint16_t dur) {
      int k = 0;
      if (abs((int)dur - (int)half) <= (int)tol) k = 1;
      else if (abs((int)dur - (int)full) <= (int)(tol * 2)) k = 2;
      else {
        B.newRow();
        haveHalf = false;
        return;
      }
      for (int h = 0; h < k; h++) {
        if (!haveHalf) {
          firstLevel = lvl;
          haveHalf = true;
        } else {
          if (firstLevel != lvl) B.add(firstLevel ? 0 : 1);  // low->high = 1, high->low = 0
          else { B.newRow(); }
          haveHalf = false;
        }
      }
    };
    for (int i = 0; i < T.n; i++) {
      pushSym(1, T.p[i]);
      if (P.resetUs && T.g[i] >= P.resetUs) { B.newRow(); haveHalf = false; continue; }
      pushSym(0, T.g[i]);
    }
  }
  if (P.invertBits) B.invert();
}

static bool verifyCheck(const OokDeclProfile& P, const uint8_t* payload, int payloadBytes) {
  if (P.checkMode == OOK_CHK_NONE) return true;
  if (P.crcStartByte >= payloadBytes || P.crcByteIdx >= payloadBytes) return false;
  int len = P.crcLenBytes ? (int)P.crcLenBytes : (int)P.crcByteIdx - (int)P.crcStartByte;
  if (len <= 0 || (int)P.crcStartByte + len > payloadBytes) return false;

  const uint8_t* src = payload + P.crcStartByte;
  uint8_t got = payload[P.crcByteIdx];
  switch (P.checkMode) {
    case OOK_CHK_CRC8:
      return declCrc8(src, len, P.crcPoly, P.crcInit, false, false, P.crcXorOut) == got;
    case OOK_CHK_CRC8_REF:
      return declCrc8(src, len, P.crcPoly, P.crcInit, true, true, P.crcXorOut) == got;
    case OOK_CHK_SUM8:
      return declSum8(src, len) == got;
    case OOK_CHK_XOR8:
      return declXor8(src, len) == got;
    case OOK_CHK_NIBBLE_SUM4:
      return declNibbleSum4(src, len) == (got & 0x0Fu);
    default:
      return false;
  }
}

static bool evalField(const OokBitField& f, const uint8_t* payload, int payloadBits, float& outVal) {
  if (f.bit < 0 || f.len == 0 || f.bit + f.len > payloadBits) return false;
  int32_t raw = declExtractBits(
    payload, payloadBits, f.bit, f.len,
    (f.flags & OOK_F_SIGNED) != 0,
    (f.flags & OOK_F_LSB) != 0,
    (f.flags & OOK_F_SIGNMAG) != 0
  );
  if (f.flags & OOK_F_INVERT) raw = (raw == 0) ? 1 : 0;
  outVal = (float)raw * f.scale + f.offset;
  return true;
}

static void parseField(const DeclJson& root, const char* key, OokBitField& f) {
  DeclJson sub;
  if (!root.getObj(key, sub)) return;
  int32_t v = 0;
  if (sub.getInt("bit", v) && v >= 0 && v < 96) f.bit = (int8_t)v;
  if (sub.getInt("len", v) && v > 0 && v <= 32) f.len = (uint8_t)v;
  bool b = false;
  if (sub.getBool("signed", b) && b) f.flags |= OOK_F_SIGNED;
  if (sub.getBool("lsb", b) && b) f.flags |= OOK_F_LSB;
  if (sub.getBool("sign_mag", b) && b) f.flags |= OOK_F_SIGNMAG;
  if (sub.getBool("invert", b) && b) f.flags |= OOK_F_INVERT;
  float fv = 0;
  if (sub.getFloat("scale", fv)) f.scale = fv;
  if (sub.getFloat("offset", fv)) f.offset = fv;
}

}  // namespace

bool ookDeclParseJson(const char* json, size_t len, OokDeclProfile& out) {
  out = OokDeclProfile();
  DeclJson J(json, len);
  if (!J.getStr("name", out.name, sizeof(out.name)) || !out.name[0]) return false;

  char buf[24] = "";
  if (J.getStr("kind", buf, sizeof(buf))) {
    if (strcmp(buf, "remote") == 0) out.kind = OOK_REMOTE;
    else if (strcmp(buf, "t") == 0) out.kind = OOK_T;
    else out.kind = OOK_TH;
  }
  if (J.getStr("mod", buf, sizeof(buf))) {
    if (strcmp(buf, "pwm") == 0 || strcmp(buf, "PWM") == 0) out.mod = OOK_MOD_PWM;
    else if (strcmp(buf, "manchester") == 0 || strcmp(buf, "MANCHESTER") == 0) out.mod = OOK_MOD_MANCHESTER;
    else out.mod = OOK_MOD_PPM;
  }

  int32_t iv = 0;
  if (J.getInt("short_us", iv) && iv > 0) out.shortUs = (uint16_t)iv;
  if (J.getInt("long_us", iv) && iv > 0) out.longUs = (uint16_t)iv;
  if (J.getInt("sync_us", iv) && iv >= 0) out.syncUs = (uint16_t)iv;
  if (J.getInt("gap_lim_us", iv) && iv >= 0) out.gapLimUs = (uint16_t)iv;
  if (J.getInt("reset_us", iv) && iv >= 0) out.resetUs = (uint16_t)iv;
  if (J.getInt("tol_us", iv) && iv >= 0) out.tolUs = (uint16_t)iv;

  J.getBool("invert_bits", out.invertBits);
  if (J.getInt("min_bits", iv) && iv > 0 && iv <= 96) out.minBits = (uint8_t)iv;
  if (J.getInt("max_bits", iv) && iv >= out.minBits && iv <= 96) out.maxBits = (uint8_t)iv;
  if (out.maxBits < out.minBits) out.maxBits = out.minBits;
  if (J.getInt("min_repeats", iv) && iv >= 1 && iv <= 20) out.minRepeats = (uint8_t)iv;
  if (J.getInt("sync_bits", iv) && iv >= 0 && iv <= 16) out.syncBits = (uint8_t)iv;
  if (J.getInt("strip_bits", iv) && iv >= 0 && iv <= 32) out.stripBits = (uint8_t)iv;
  if (J.getInt("sync_val", iv) && iv >= 0) out.syncVal = (uint16_t)iv;

  if (J.getStr("check", buf, sizeof(buf))) {
    if (strcmp(buf, "crc8") == 0) out.checkMode = OOK_CHK_CRC8;
    else if (strcmp(buf, "crc8_ref") == 0) out.checkMode = OOK_CHK_CRC8_REF;
    else if (strcmp(buf, "sum8") == 0) out.checkMode = OOK_CHK_SUM8;
    else if (strcmp(buf, "xor8") == 0) out.checkMode = OOK_CHK_XOR8;
    else if (strcmp(buf, "nibble_sum4") == 0) out.checkMode = OOK_CHK_NIBBLE_SUM4;
  }
  if (J.getInt("crc_poly", iv)) out.crcPoly = (uint8_t)iv;
  if (J.getInt("crc_init", iv)) out.crcInit = (uint8_t)iv;
  if (J.getInt("crc_xor", iv)) out.crcXorOut = (uint8_t)iv;
  if (J.getInt("crc_start", iv) && iv >= 0 && iv < 12) out.crcStartByte = (uint8_t)iv;
  if (J.getInt("crc_len", iv) && iv >= 0 && iv <= 12) out.crcLenBytes = (uint8_t)iv;
  if (J.getInt("crc_byte", iv) && iv >= 0 && iv < 12) out.crcByteIdx = (uint8_t)iv;

  float fv = 0;
  if (J.getFloat("temp_min", fv)) out.tempMin = fv;
  if (J.getFloat("temp_max", fv)) out.tempMax = fv;

  DeclJson fields;
  const DeclJson& fObj = J.getObj("fields", fields) ? fields : J;
  parseField(fObj, "id", out.id);
  parseField(fObj, "ch", out.ch);
  parseField(fObj, "temp", out.temp);
  parseField(fObj, "hum", out.hum);
  parseField(fObj, "bat", out.bat);
  parseField(fObj, "btn", out.btn);

  return out.shortUs > 0 && out.longUs > 0;
}

void ookDeclClear() {
  s_count = 0;
}

bool ookDeclAdd(const OokDeclProfile& p) {
  if (!ensureAlloc() || s_count >= OOK_DECL_MAX || !p.name[0]) return false;
  s_profiles[s_count++] = p;
  return true;
}

int ookDeclCount() {
  return s_count;
}

const OokDeclProfile* ookDeclGet(int idx) {
  if (!s_profiles || idx < 0 || idx >= s_count) return nullptr;
  return &s_profiles[idx];
}

int ookDeclDecode(const OokTrain& T, OokMsg* out, int maxOut) {
  if (!out || maxOut <= 0 || s_count <= 0 || T.n < 8 || !ensureAlloc()) return 0;

  int decoded = 0;
  for (int pi = 0; pi < s_count && decoded < maxOut; pi++) {
    const OokDeclProfile& P = s_profiles[pi];
    sliceProfile(T, P, *s_bits);

    for (int r = 0; r < s_bits->rows; r++) {
      int rlen = (int)s_bits->len[r];
      if (rlen < P.minBits || rlen > P.maxBits) continue;
      if (P.minRepeats > 1) {
        int reps = 0;
        for (int j = 0; j < s_bits->rows; j++) if (s_bits->same(r, j)) reps++;
        if (reps < P.minRepeats) continue;
      }

      int payloadBits = rlen - (int)P.stripBits;
      if (payloadBits <= 0 || payloadBits > DECL_BYTES * 8) continue;

      if (P.syncBits > 0) {
        uint8_t hdr[2] = {};
        s_bits->extract(r, 0, hdr, P.syncBits);
        int32_t sv = declExtractBits(hdr, 16, 0, P.syncBits, false, false);
        if ((uint16_t)sv != P.syncVal) continue;
      }

      uint8_t payload[DECL_BYTES] = {};
      s_bits->extract(r, P.stripBits, payload, payloadBits);
      int payloadBytes = (payloadBits + 7) / 8;
      if (!verifyCheck(P, payload, payloadBytes)) continue;

      OokMsg m;
      m.proto = P.name;
      m.kind = P.kind;

      float v = 0;
      if (evalField(P.id, payload, payloadBits, v)) {
        if (P.kind == OOK_REMOTE) {
          uint8_t idBytes[4] = {};
          uint32_t u = (uint32_t)v;
          idBytes[0] = (uint8_t)(u >> 24);
          idBytes[1] = (uint8_t)(u >> 16);
          idBytes[2] = (uint8_t)(u >> 8);
          idBytes[3] = (uint8_t)u;
          m.id = declFnv16(idBytes, 32);
        } else {
          m.id = (uint32_t)v;
        }
      } else if (P.kind == OOK_REMOTE) {
        m.id = declFnv16(payload, payloadBits);
      }

      if (evalField(P.ch, payload, payloadBits, v)) m.ch = (int8_t)v;
      if (evalField(P.bat, payload, payloadBits, v)) m.bat = v > 0.5f ? 1 : 0;
      if (evalField(P.btn, payload, payloadBits, v)) m.btn = (uint8_t)v;

      if (P.kind != OOK_REMOTE) {
        if (evalField(P.temp, payload, payloadBits, v)) {
          if (v < P.tempMin || v > P.tempMax) continue;
          m.t = v;
        }
        if (evalField(P.hum, payload, payloadBits, v)) {
          int ih = (int)(v + 0.5f);
          if (ih < 0 || ih > 100) continue;
          m.h = (int16_t)ih;
          m.kind = OOK_TH;
        } else if (P.hum.bit < 0) {
          m.kind = OOK_T;
        }
        memcpy(m.row, payload, (size_t)payloadBytes);
        m.rowBits = (uint8_t)payloadBits;
      } else {
        m.rowBits = 0;  // privacy invariant: never expose raw remote hex
      }

      out[decoded++] = m;
      break;
    }
  }
  return decoded;
}
