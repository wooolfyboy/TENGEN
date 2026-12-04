// ============================================================
//  webui_util.h — Zero-Arduino helpers for WebUI asset path
//  sanitization, MIME types, ETag matching, and manifest.json parsing.
//  Host-testable (tools/intel_test/test_webui.cpp).
// ============================================================
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

inline bool webuiSanitizeAssetPath(const char* rawUri, char* outGzPath, size_t outCap) {
  if (!rawUri || !outGzPath || outCap < 13) return false;
  static const char PREFIX[] = "/assets/";
  static const size_t PRE_LEN = 8;
  if (strncmp(rawUri, PREFIX, PRE_LEN) != 0) return false;

  const char* name = rawUri + PRE_LEN;
  size_t len = strlen(name);
  if (len == 0 || len > 63) return false;
  if (name[0] == '.') return false;

  for (size_t i = 0; i < len; i++) {
    char c = name[i];
    bool ok = (c >= 'A' && c <= 'Z') ||
              (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') ||
              c == '.' || c == '_' || c == '-';
    if (!ok) return false;
    if (c == '.' && i + 1 < len && name[i + 1] == '.') return false;
  }

  bool hasGz = (len >= 4 && strcmp(name + len - 3, ".gz") == 0);
  size_t need = PRE_LEN + len + (hasGz ? 0 : 3);
  if (need + 1 > outCap) return false;

  memcpy(outGzPath, PREFIX, PRE_LEN);
  memcpy(outGzPath + PRE_LEN, name, len);
  if (hasGz) {
    outGzPath[PRE_LEN + len] = '\0';
  } else {
    memcpy(outGzPath + PRE_LEN + len, ".gz", 4);
  }
  return true;
}

inline const char* webuiMimeType(const char* path) {
  if (!path || !path[0]) return "application/octet-stream";
  size_t len = strlen(path);
  if (len >= 3 && strcmp(path + len - 3, ".gz") == 0) {
    len -= 3;
  }
  auto endsWith = [&](const char* ext) -> bool {
    size_t el = strlen(ext);
    if (len < el) return false;
    const char* s = path + (len - el);
    for (size_t i = 0; i < el; i++) {
      char a = s[i];
      char b = ext[i];
      if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
      if (a != b) return false;
    }
    return true;
  };
  if (endsWith(".html"))  return "text/html; charset=utf-8";
  if (endsWith(".js"))    return "application/javascript; charset=utf-8";
  if (endsWith(".css"))   return "text/css; charset=utf-8";
  if (endsWith(".json"))  return "application/json; charset=utf-8";
  if (endsWith(".svg"))   return "image/svg+xml";
  if (endsWith(".woff2")) return "font/woff2";
  return "application/octet-stream";
}

inline bool webuiEtagMatches(const char* ifNoneMatch, const char* shaHex) {
  if (!ifNoneMatch || !ifNoneMatch[0] || !shaHex || !shaHex[0]) return false;
  size_t shaLen = strlen(shaHex);
  const char* p = ifNoneMatch;
  while (*p) {
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ',') p++;
    if (!*p) break;
    const char* start = p;
    while (*p && *p != ',') p++;
    const char* end = p;
    while (end > start && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n')) end--;

    size_t tokLen = (size_t)(end - start);
    if (tokLen == shaLen && strncmp(start, shaHex, shaLen) == 0) return true;
    if (tokLen == shaLen + 2 && start[0] == '"' && end[-1] == '"' &&
        strncmp(start + 1, shaHex, shaLen) == 0) return true;
    if (tokLen == shaLen + 4 && start[0] == 'W' && start[1] == '/' &&
        start[2] == '"' && end[-1] == '"' &&
        strncmp(start + 3, shaHex, shaLen) == 0) return true;
  }
  return false;
}

namespace webui_detail {

inline const char* skipWs(const char* p) {
  while (p && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
  return p;
}

inline bool parseJsonString(const char*& p, char* out, size_t outCap) {
  p = skipWs(p);
  if (!p || *p != '"') return false;
  p++;
  size_t w = 0;
  while (*p && *p != '"') {
    char c = *p++;
    if (c == '\\') {
      char esc = *p;
      if (!esc) return false;
      p++;
      if (esc == '"' || esc == '\\' || esc == '/') c = esc;
      else if (esc == 'n') c = '\n';
      else if (esc == 'r') c = '\r';
      else if (esc == 't') c = '\t';
      else return false;
    }
    if (out && outCap > 0) {
      if (w + 1 >= outCap) return false;
      out[w++] = c;
    }
  }
  if (*p != '"') return false;
  p++;
  if (out && outCap > 0) out[w] = '\0';
  return true;
}

inline bool parseJsonUint(const char*& p, uint32_t* out) {
  p = skipWs(p);
  if (!p || *p < '0' || *p > '9') return false;
  uint64_t val = 0;
  while (*p >= '0' && *p <= '9') {
    val = val * 10ULL + (uint64_t)(*p - '0');
    if (val > 0xFFFFFFFFULL) return false;
    p++;
  }
  if (out) *out = (uint32_t)val;
  return true;
}

inline bool skipJsonValue(const char*& p) {
  p = skipWs(p);
  if (!p || !*p) return false;
  if (*p == '"') {
    return parseJsonString(p, nullptr, 0);
  }
  if (*p == '{' || *p == '[') {
    char open = *p++;
    char close = (open == '{') ? '}' : ']';
    int depth = 1;
    while (*p && depth > 0) {
      if (*p == '"') {
        if (!parseJsonString(p, nullptr, 0)) return false;
        continue;
      }
      if (*p == open) depth++;
      else if (*p == close) depth--;
      p++;
    }
    return depth == 0;
  }
  if ((*p >= '0' && *p <= '9') || *p == '-') {
    if (*p == '-') p++;
    if (*p < '0' || *p > '9') return false;
    while ((*p >= '0' && *p <= '9') || *p == '.' || *p == 'e' || *p == 'E' || *p == '+' || *p == '-') p++;
    return true;
  }
  if (strncmp(p, "true", 4) == 0) { p += 4; return true; }
  if (strncmp(p, "false", 5) == 0) { p += 5; return true; }
  if (strncmp(p, "null", 4) == 0) { p += 4; return true; }
  return false;
}

inline bool isHexStr(const char* s, size_t expectedLen) {
  if (!s) return false;
  size_t n = strlen(s);
  if (expectedLen && n != expectedLen) return false;
  if (!expectedLen && n == 0) return false;
  for (size_t i = 0; i < n; i++) {
    char c = s[i];
    bool hx = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    if (!hx) return false;
  }
  return true;
}

} // namespace webui_detail

inline bool webuiManifestGetRoot(const char* json, char* tabletShaOut, size_t shaCap, uint32_t* tabletGzOut) {
  if (!json || !tabletShaOut || shaCap < 65 || !tabletGzOut) return false;
  tabletShaOut[0] = '\0';
  *tabletGzOut = 0;
  bool gotSha = false, gotGz = false;

  const char* p = webui_detail::skipWs(json);
  if (*p != '{') return false;
  p++;

  char key[64];
  while (true) {
    p = webui_detail::skipWs(p);
    if (*p == '}') { p++; break; }
    if (*p == ',') { p++; continue; }
    if (!webui_detail::parseJsonString(p, key, sizeof(key))) return false;
    p = webui_detail::skipWs(p);
    if (*p != ':') return false;
    p++;

    if (strcmp(key, "tabletSha") == 0) {
      if (!webui_detail::parseJsonString(p, tabletShaOut, shaCap)) return false;
      if (!webui_detail::isHexStr(tabletShaOut, 64)) return false;
      gotSha = true;
    } else if (strcmp(key, "tabletGz") == 0) {
      if (!webui_detail::parseJsonUint(p, tabletGzOut)) return false;
      gotGz = true;
    } else {
      if (!webui_detail::skipJsonValue(p)) return false;
    }
  }
  return gotSha && gotGz;
}

inline bool webuiManifestLookup(const char* json, const char* routeKey,
                                char* gzPathOut, size_t gzCap,
                                char* shaOut, size_t shaCap, uint32_t* sizeOut) {
  if (!json || !routeKey || !routeKey[0] || !gzPathOut || gzCap < 4 ||
      !shaOut || shaCap < 65 || !sizeOut) return false;
  gzPathOut[0] = '\0';
  shaOut[0] = '\0';
  *sizeOut = 0;

  const char* p = webui_detail::skipWs(json);
  if (*p != '{') return false;
  p++;

  char key[128];
  bool foundFiles = false;
  while (true) {
    p = webui_detail::skipWs(p);
    if (*p == '}') return false;
    if (*p == ',') { p++; continue; }
    if (!webui_detail::parseJsonString(p, key, sizeof(key))) return false;
    p = webui_detail::skipWs(p);
    if (*p != ':') return false;
    p++;
    if (strcmp(key, "files") == 0) {
      foundFiles = true;
      break;
    }
    if (!webui_detail::skipJsonValue(p)) return false;
  }
  if (!foundFiles) return false;

  p = webui_detail::skipWs(p);
  if (*p != '{') return false;
  p++;

  while (true) {
    p = webui_detail::skipWs(p);
    if (*p == '}') return false;
    if (*p == ',') { p++; continue; }
    if (!webui_detail::parseJsonString(p, key, sizeof(key))) return false;
    p = webui_detail::skipWs(p);
    if (*p != ':') return false;
    p++;

    if (strcmp(key, routeKey) != 0) {
      if (!webui_detail::skipJsonValue(p)) return false;
      continue;
    }

    p = webui_detail::skipWs(p);
    if (*p != '{') return false;
    p++;

    bool gotGz = false, gotSha = false, gotSize = false;
    char field[32];
    while (true) {
      p = webui_detail::skipWs(p);
      if (*p == '}') { p++; break; }
      if (*p == ',') { p++; continue; }
      if (!webui_detail::parseJsonString(p, field, sizeof(field))) return false;
      p = webui_detail::skipWs(p);
      if (*p != ':') return false;
      p++;
      if (strcmp(field, "gz") == 0) {
        if (!webui_detail::parseJsonString(p, gzPathOut, gzCap)) return false;
        gotGz = (gzPathOut[0] == '/');
      } else if (strcmp(field, "sha") == 0) {
        if (!webui_detail::parseJsonString(p, shaOut, shaCap)) return false;
        gotSha = webui_detail::isHexStr(shaOut, 64);
      } else if (strcmp(field, "size") == 0) {
        if (!webui_detail::parseJsonUint(p, sizeOut)) return false;
        gotSize = true;
      } else {
        if (!webui_detail::skipJsonValue(p)) return false;
      }
    }
    return gotGz && gotSha && gotSize;
  }
}
