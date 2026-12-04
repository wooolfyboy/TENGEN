// ============================================================
//  decl_json.h — Pure C++17 zero-dependency JSON scanner,
//  bit-slicer, and CRC/checksum helpers for declarative decoders.
//  Zero Arduino dependencies (host-testable with g++/clang++).
// ============================================================
#pragma once
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct DeclJson {
  const char* buf = nullptr;
  size_t      len = 0;

  DeclJson() = default;
  DeclJson(const char* b, size_t n) : buf(b), len(n) {}

  static bool isWs(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
  }

  static int hexNib(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  }

  bool findValue(const char* key, size_t& valStart, size_t& valEnd) const {
    if (!buf || !key || len < 2) return false;
    size_t i = 0;
    while (i < len && isWs(buf[i])) i++;
    if (i >= len || buf[i] != '{') return false;
    i++;

    const size_t klen = strlen(key);
    while (i < len) {
      while (i < len && (isWs(buf[i]) || buf[i] == ',')) i++;
      if (i >= len || buf[i] == '}') return false;
      if (buf[i] != '"') return false;

      // Read top-level key string
      i++;
      size_t ks = i;
      bool match = true;
      size_t kIdx = 0;
      while (i < len) {
        char c = buf[i];
        if (c == '\\' && i + 1 < len) {
          i += 2;
          match = false;
          continue;
        }
        if (c == '"') break;
        if (kIdx < klen) {
          if (c != key[kIdx]) match = false;
        } else {
          match = false;
        }
        kIdx++;
        i++;
      }
      if (i >= len || buf[i] != '"') return false;
      if (kIdx != klen) match = false;
      (void)ks;
      i++;  // skip closing quote

      while (i < len && isWs(buf[i])) i++;
      if (i >= len || buf[i] != ':') return false;
      i++;
      while (i < len && isWs(buf[i])) i++;
      if (i >= len) return false;

      // Scan value boundaries cleanly at top-level depth
      size_t vs = i;
      size_t ve = i;
      if (buf[i] == '"') {
        i++;
        while (i < len) {
          if (buf[i] == '\\' && i + 1 < len) { i += 2; continue; }
          if (buf[i] == '"') { i++; break; }
          i++;
        }
        ve = i;
      } else if (buf[i] == '{' || buf[i] == '[') {
        char openC = buf[i];
        char closeC = (openC == '{') ? '}' : ']';
        int depth = 0;
        bool inStr = false;
        while (i < len) {
          char c = buf[i];
          if (inStr) {
            if (c == '\\' && i + 1 < len) { i += 2; continue; }
            if (c == '"') inStr = false;
          } else {
            if (c == '"') inStr = true;
            else if (c == openC) depth++;
            else if (c == closeC) {
              depth--;
              if (depth == 0) { i++; break; }
            }
          }
          i++;
        }
        if (depth != 0) return false;
        ve = i;
      } else {
        while (i < len && buf[i] != ',' && buf[i] != '}' && buf[i] != ']' && !isWs(buf[i])) i++;
        ve = i;
      }

      if (match) {
        valStart = vs;
        valEnd = ve;
        return ve > vs;
      }
    }
    return false;
  }

  bool getStr(const char* key, char* out, size_t cap) const {
    if (!out || cap == 0) return false;
    size_t vs = 0, ve = 0;
    if (!findValue(key, vs, ve)) return false;
    if (ve - vs < 2 || buf[vs] != '"' || buf[ve - 1] != '"') return false;
    size_t j = 0;
    for (size_t i = vs + 1; i + 1 < ve && j + 1 < cap; i++) {
      char c = buf[i];
      if (c == '\\' && i + 2 < ve) {
        char esc = buf[++i];
        if (esc == 'n') c = '\n';
        else if (esc == 't') c = '\t';
        else c = esc;
      }
      out[j++] = c;
    }
    out[j] = 0;
    return true;
  }

  bool getInt(const char* key, int32_t& out) const {
    size_t vs = 0, ve = 0;
    if (!findValue(key, vs, ve)) return false;
    char tmp[32];
    size_t s = vs, e = ve;
    if (e - s >= 2 && buf[s] == '"' && buf[e - 1] == '"') { s++; e--; }
    if (e <= s || e - s >= sizeof(tmp)) return false;
    memcpy(tmp, buf + s, e - s);
    tmp[e - s] = 0;
    char* endp = nullptr;
    long v = strtol(tmp, &endp, 0);
    if (!endp || *endp != 0) return false;
    out = (int32_t)v;
    return true;
  }

  bool getFloat(const char* key, float& out) const {
    size_t vs = 0, ve = 0;
    if (!findValue(key, vs, ve)) return false;
    char tmp[32];
    if (ve - vs >= sizeof(tmp)) return false;
    memcpy(tmp, buf + vs, ve - vs);
    tmp[ve - vs] = 0;
    char* endp = nullptr;
    float v = strtof(tmp, &endp);
    if (!endp || *endp != 0 || isnan(v) || isinf(v)) return false;
    out = v;
    return true;
  }

  bool getBool(const char* key, bool& out) const {
    size_t vs = 0, ve = 0;
    if (!findValue(key, vs, ve)) return false;
    size_t n = ve - vs;
    if (n == 4 && memcmp(buf + vs, "true", 4) == 0) { out = true; return true; }
    if (n == 5 && memcmp(buf + vs, "false", 5) == 0) { out = false; return true; }
    int32_t iv = 0;
    if (getInt(key, iv)) { out = (iv != 0); return true; }
    return false;
  }

  bool getObj(const char* key, DeclJson& sub) const {
    size_t vs = 0, ve = 0;
    if (!findValue(key, vs, ve)) return false;
    if (ve - vs < 2 || buf[vs] != '{' || buf[ve - 1] != '}') return false;
    sub = DeclJson(buf + vs, ve - vs);
    return true;
  }

  bool getHexBytes(const char* key, uint8_t* out, size_t maxBytes, uint8_t& outLen) const {
    size_t vs = 0, ve = 0;
    if (!findValue(key, vs, ve)) return false;
    if (ve - vs < 2 || buf[vs] != '"' || buf[ve - 1] != '"') return false;
    size_t s = vs + 1, e = ve - 1;
    if (e - s >= 2 && buf[s] == '0' && (buf[s + 1] == 'x' || buf[s + 1] == 'X')) s += 2;
    size_t cnt = 0;
    int hi = -1;
    for (size_t i = s; i < e; i++) {
      char c = buf[i];
      if (isWs(c) || c == ':' || c == '-') continue;
      int nib = hexNib(c);
      if (nib < 0) return false;
      if (hi < 0) {
        hi = nib;
      } else {
        if (cnt >= maxBytes) return false;
        out[cnt++] = (uint8_t)((hi << 4) | nib);
        hi = -1;
      }
    }
    if (hi >= 0) return false;
    outLen = (uint8_t)cnt;
    return true;
  }
};

// Extract 1..32 bits from MSB-first byte buffer (`bitOff` from MSB of byte 0).
static inline int32_t declExtractBits(const uint8_t* bytes, int totalBits, int bitOff, int bitLen,
                                      bool isSigned, bool lsbFirst, bool signMag = false) {
  if (!bytes || bitOff < 0 || bitLen <= 0 || bitLen > 32 || bitOff + bitLen > totalBits) return 0;
  uint32_t raw = 0;
  for (int i = 0; i < bitLen; i++) {
    int p = bitOff + i;
    uint32_t b = (bytes[p >> 3] >> (7 - (p & 7))) & 1u;
    if (lsbFirst) raw |= (b << i);
    else raw = (raw << 1) | b;
  }
  if (!isSigned) return (int32_t)raw;
  uint32_t signMask = 1u << (bitLen - 1);
  if (signMag) {
    int32_t mag = (int32_t)(raw & (signMask - 1u));
    return (raw & signMask) ? -mag : mag;
  }
  if (raw & signMask) {
    uint32_t ext = (bitLen < 32) ? (~((1u << bitLen) - 1u)) : 0u;
    return (int32_t)(raw | ext);
  }
  return (int32_t)raw;
}

static inline uint8_t declReflect8(uint8_t v) {
  v = (uint8_t)(((v & 0xF0u) >> 4) | ((v & 0x0Fu) << 4));
  v = (uint8_t)(((v & 0xCCu) >> 2) | ((v & 0x33u) << 2));
  v = (uint8_t)(((v & 0xAAu) >> 1) | ((v & 0x55u) << 1));
  return v;
}

static inline uint8_t declCrc8(const uint8_t* data, int len, uint8_t poly, uint8_t init,
                               bool reflectIn, bool reflectOut, uint8_t xorOut) {
  uint8_t r = init;
  for (int i = 0; i < len; i++) {
    uint8_t b = reflectIn ? declReflect8(data[i]) : data[i];
    r ^= b;
    for (int k = 0; k < 8; k++) {
      r = (r & 0x80u) ? (uint8_t)((r << 1) ^ poly) : (uint8_t)(r << 1);
    }
  }
  if (reflectOut) r = declReflect8(r);
  return (uint8_t)(r ^ xorOut);
}

static inline uint8_t declSum8(const uint8_t* data, int len) {
  uint32_t s = 0;
  for (int i = 0; i < len; i++) s += data[i];
  return (uint8_t)(s & 0xFFu);
}

static inline uint8_t declXor8(const uint8_t* data, int len) {
  uint8_t x = 0;
  for (int i = 0; i < len; i++) x ^= data[i];
  return x;
}

static inline uint8_t declNibbleSum4(const uint8_t* data, int len) {
  uint32_t s = 0;
  for (int i = 0; i < len; i++) s += (data[i] >> 4) + (data[i] & 0x0Fu);
  return (uint8_t)(s & 0x0Fu);
}

static inline uint16_t declFnv16(const uint8_t* data, int nbits) {
  uint32_t h = 2166136261u;
  int nb = (nbits + 7) / 8;
  for (int i = 0; i < nb; i++) { h ^= data[i]; h *= 16777619u; }
  h ^= (uint32_t)nbits;
  return (uint16_t)(h ^ (h >> 16));
}

static inline bool declSanitizeFilename(const char* name) {
  if (!name || !name[0]) return false;
  size_t n = strlen(name);
  if (n < 6 || n > 31) return false;
  if (strcmp(name + n - 5, ".json") != 0) return false;
  if (strstr(name, "..") != nullptr) return false;
  for (size_t i = 0; i < n; i++) {
    char c = name[i];
    bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
    if (!ok) return false;
  }
  return true;
}
