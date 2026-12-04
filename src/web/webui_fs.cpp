// ============================================================
//  webui_fs.cpp — LittleFS ("webui" partition) WebApp asset server.
//  Mounts the dedicated 1 MB "webui" partition read-only-safe (formatOnFail=false),
//  caches /manifest.json in PSRAM, serves gzipped modules with SHA-256 ETag,
//  and streams /tablet.html.gz for USB bulk transfer without PROGMEM bloat.
// ============================================================
#include "web/webui_fs.h"
#include "web/webui_util.h"
#include "web/webui_recovery.h"
#include <Arduino.h>
#include <LittleFS.h>
#include <WebServer.h>
#include <stdio.h>
#include <string.h>
#include "core/crumb.h"
#include "core/lang.h"
#include "core/psram.h"
#include "web/web.h"
#include "web/web_internal.h"

static const size_t MANIFEST_CAP  = 8192;
static const size_t STREAM_BUF_SZ = 4096;

static fs::LittleFSFS s_webFs;
static bool           s_mounted       = false;
static bool           s_ready         = false;
static char*          s_manifest      = nullptr;
static uint8_t*       s_streamBuf     = nullptr;
static char           s_tabletSha[65] = "";
static uint32_t       s_tabletGzLen   = 0;

static File           s_tabletFile;
static size_t         s_tabletPos     = 0;

static bool loadManifestAndVerify() {
  s_ready = false;
  s_tabletSha[0] = '\0';
  s_tabletGzLen = 0;
  if (!s_mounted) return false;

  if (!s_manifest) s_manifest = psAlloc<char>(MANIFEST_CAP);
  if (!s_manifest) return false;

  if (!s_webFs.exists("/manifest.json") ||
      !s_webFs.exists("/index.html.gz") ||
      !s_webFs.exists("/tablet.html.gz")) {
    return false;
  }

  File mf = s_webFs.open("/manifest.json", "r");
  if (!mf) return false;
  size_t sz = mf.size();
  if (sz == 0 || sz >= MANIFEST_CAP) {
    mf.close();
    return false;
  }
  size_t rd = mf.read((uint8_t*)s_manifest, sz);
  mf.close();
  if (rd != sz) return false;
  s_manifest[rd] = '\0';

  if (!webuiManifestGetRoot(s_manifest, s_tabletSha, sizeof(s_tabletSha), &s_tabletGzLen)) {
    s_tabletSha[0] = '\0';
    s_tabletGzLen = 0;
    return false;
  }

  File tf = s_webFs.open("/tablet.html.gz", "r");
  if (!tf) return false;
  size_t tSz = tf.size();
  tf.close();
  if (tSz == 0 || tSz != s_tabletGzLen) {
    s_tabletSha[0] = '\0';
    s_tabletGzLen = 0;
    return false;
  }

  s_ready = true;
  return true;
}

bool webuiFsBegin() {
  if (s_mounted) return s_ready;
  crumbFeed();
  if (!s_webFs.begin(false, "/webui", 6, "webui")) {
    s_mounted = false;
    s_ready = false;
    return false;
  }
  s_mounted = true;
  return loadManifestAndVerify();
}

void webuiFsUnmount() {
  webuiFsCloseTablet();
  s_ready = false;
  s_tabletSha[0] = '\0';
  s_tabletGzLen = 0;
  if (s_mounted) {
    s_webFs.end();
    s_mounted = false;
  }
}

bool webuiFsRemount() {
  webuiFsUnmount();
  return webuiFsBegin();
}

bool        webuiFsReady()       { return s_ready; }
const char* webuiTabletSha()     { return s_ready ? s_tabletSha : ""; }
size_t      webuiTabletGzLen()   { return s_ready ? (size_t)s_tabletGzLen : 0; }
size_t      webuiFsTotalBytes()  { return s_mounted ? s_webFs.totalBytes() : 0; }
size_t      webuiFsUsedBytes()   { return s_mounted ? s_webFs.usedBytes() : 0; }

static bool serveGzFile(WebServer* srv, const char* routeKey, const char* gzPath, const char* sha, bool immutable) {
  if (!srv || !s_mounted || !gzPath || !gzPath[0]) return false;
  if (!s_webFs.exists(gzPath)) return false;

  webBumpReqs();
  srv->client().setNoDelay(true);

  if (sha && sha[0]) {
    char etag[72];
    snprintf(etag, sizeof(etag), "\"%s\"", sha);
    srv->sendHeader("ETag", etag);
    if (webuiEtagMatches(srv->header("If-None-Match").c_str(), sha)) {
      srv->sendHeader("Cache-Control", immutable ? "public, max-age=31536000, immutable" : "no-cache");
      srv->send(304, "text/plain", "");
      return true;
    }
  }

  File f = s_webFs.open(gzPath, "r");
  if (!f) return false;
  size_t total = f.size();

  if (!s_streamBuf) s_streamBuf = psAlloc<uint8_t>(STREAM_BUF_SZ);
  if (!s_streamBuf) {
    f.close();
    srv->send(500, "text/plain", "oom");
    return true;
  }

  srv->sendHeader("Content-Encoding", "gzip");
  srv->sendHeader("Cache-Control", immutable ? "public, max-age=31536000, immutable" : "no-cache");
  srv->setContentLength(total);
  srv->send(200, webuiMimeType(routeKey), "");

  size_t rem = total;
  while (rem > 0 && srv->client().connected()) {
    size_t want = rem > STREAM_BUF_SZ ? STREAM_BUF_SZ : rem;
    int rd = f.read(s_streamBuf, want);
    if (rd <= 0) break;
    srv->sendContent((const char*)s_streamBuf, (size_t)rd);
    rem -= (size_t)rd;
    crumbFeed();
  }
  f.close();
  return true;
}

bool webuiFsServeRoute(WebServer* srv, const char* routeKey, bool immutable) {
  if (!srv || !s_ready || !s_manifest || !routeKey) return false;
  char gzPath[96], sha[65];
  uint32_t sz = 0;
  if (!webuiManifestLookup(s_manifest, routeKey, gzPath, sizeof(gzPath), sha, sizeof(sha), &sz)) {
    return false;
  }
  return serveGzFile(srv, routeKey, gzPath, sha, immutable);
}

bool webuiFsServeAsset(WebServer* srv, const char* uri) {
  if (!srv || !s_ready || !uri) return false;
  char gzPath[96];
  if (!webuiSanitizeAssetPath(uri, gzPath, sizeof(gzPath))) return false;

  char manifestGz[96], sha[65];
  uint32_t sz = 0;
  if (s_manifest && webuiManifestLookup(s_manifest, uri, manifestGz, sizeof(manifestGz), sha, sizeof(sha), &sz)) {
    return serveGzFile(srv, uri, manifestGz, sha, true);
  }
  return serveGzFile(srv, uri, gzPath, nullptr, true);
}

void webuiFsSendRecovery(WebServer* srv) {
  if (!srv) return;
  webBumpReqs();
  srv->client().setNoDelay(true);
  srv->sendHeader("Cache-Control", "no-store");
  size_t a = strlen_P(WEBUI_RECOVERY_HEAD);
  size_t b = strlen_P(WEBUI_RECOVERY_BODY);
  srv->setContentLength(a + 2 + b);
  srv->send(200, "text/html", "");
  srv->sendContent_P(WEBUI_RECOVERY_HEAD, a);
  srv->sendContent(LANG_CODE);
  srv->sendContent_P(WEBUI_RECOVERY_BODY, b);
}

int webuiFsReadTablet(size_t offset, uint8_t* out, size_t len) {
  if (!s_ready || !out || len == 0 || offset >= s_tabletGzLen) return -1;
  if (!s_tabletFile) {
    s_tabletFile = s_webFs.open("/tablet.html.gz", "r");
    if (!s_tabletFile) return -1;
    s_tabletPos = 0;
  }
  if (offset != s_tabletPos) {
    if (!s_tabletFile.seek(offset)) {
      webuiFsCloseTablet();
      return -1;
    }
    s_tabletPos = offset;
  }
  size_t cap = s_tabletGzLen - offset;
  if (len > cap) len = cap;
  int rd = s_tabletFile.read(out, len);
  if (rd > 0) s_tabletPos += (size_t)rd;
  return rd;
}

void webuiFsCloseTablet() {
  if (s_tabletFile) {
    s_tabletFile.close();
  }
  s_tabletPos = 0;
}
