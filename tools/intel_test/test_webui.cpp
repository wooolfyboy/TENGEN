// ============================================================
//  test_webui.cpp — Host C++17 unit tests for WebUI path
//  sanitization, MIME types, ETag matching, and manifest parsing (Epic 3.1).
// ============================================================
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "web/webui_util.h"

#define CHECK(cond) do { \
  if (!(cond)) { \
    std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    std::abort(); \
  } \
} while (0)

static void test_sanitize_asset_path() {
  char out[96];

  CHECK(webuiSanitizeAssetPath("/assets/app-1a2b3c.js", out, sizeof(out)));
  CHECK(strcmp(out, "/assets/app-1a2b3c.js.gz") == 0);

  CHECK(webuiSanitizeAssetPath("/assets/fonts-99ab.css", out, sizeof(out)));
  CHECK(strcmp(out, "/assets/fonts-99ab.css.gz") == 0);

  CHECK(webuiSanitizeAssetPath("/assets/app-1a2b3c.js.gz", out, sizeof(out)));
  CHECK(strcmp(out, "/assets/app-1a2b3c.js.gz") == 0);

  CHECK(!webuiSanitizeAssetPath("/assets/../secret", out, sizeof(out)));
  CHECK(!webuiSanitizeAssetPath("/assets/a..b.js", out, sizeof(out)));
  CHECK(!webuiSanitizeAssetPath("/assets/a%2fb.js", out, sizeof(out)));
  CHECK(!webuiSanitizeAssetPath("/assets/a\\b.js", out, sizeof(out)));
  CHECK(!webuiSanitizeAssetPath("/assets/.hidden", out, sizeof(out)));
  CHECK(!webuiSanitizeAssetPath("/assets/", out, sizeof(out)));
  CHECK(!webuiSanitizeAssetPath("/assets/sub/file.js", out, sizeof(out)));
  CHECK(!webuiSanitizeAssetPath("/etc/passwd", out, sizeof(out)));
  CHECK(!webuiSanitizeAssetPath("/assets/app.js?x=1", out, sizeof(out)));
  CHECK(!webuiSanitizeAssetPath("/assets/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", out, sizeof(out)));
  CHECK(!webuiSanitizeAssetPath(nullptr, out, sizeof(out)));

  std::printf("OK   webuiSanitizeAssetPath valid & traversal/encoding rejection\n");
}

static void test_mime_types() {
  CHECK(strcmp(webuiMimeType("/index.html"), "text/html; charset=utf-8") == 0);
  CHECK(strcmp(webuiMimeType("/index.html.gz"), "text/html; charset=utf-8") == 0);
  CHECK(strcmp(webuiMimeType("/assets/app-123.js.gz"), "application/javascript; charset=utf-8") == 0);
  CHECK(strcmp(webuiMimeType("/assets/hud-123.css.gz"), "text/css; charset=utf-8") == 0);
  CHECK(strcmp(webuiMimeType("/manifest.json"), "application/json; charset=utf-8") == 0);
  CHECK(strcmp(webuiMimeType("/assets/icon.svg.gz"), "image/svg+xml") == 0);
  CHECK(strcmp(webuiMimeType("/assets/mono.woff2"), "font/woff2") == 0);
  CHECK(strcmp(webuiMimeType("/assets/data.bin"), "application/octet-stream") == 0);
  std::printf("OK   webuiMimeType (.html/.js/.css/.json/.svg/.woff2 + .gz strip)\n");
}

static void test_etag_match() {
  const char* sha = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
  char quoted[80];
  std::snprintf(quoted, sizeof(quoted), "\"%s\"", sha);
  char weak[84];
  std::snprintf(weak, sizeof(weak), "  W/\"%s\" \r\n", sha);
  char multi[180];
  std::snprintf(multi, sizeof(multi), "\"deadbeef\", W/\"%s\"", sha);

  CHECK(webuiEtagMatches(sha, sha));
  CHECK(webuiEtagMatches(quoted, sha));
  CHECK(webuiEtagMatches(weak, sha));
  CHECK(webuiEtagMatches(multi, sha));

  CHECK(!webuiEtagMatches("\"ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff\"", sha));
  CHECK(!webuiEtagMatches("", sha));
  CHECK(!webuiEtagMatches(nullptr, sha));
  CHECK(!webuiEtagMatches(quoted, ""));
  std::printf("OK   webuiEtagMatches (bare, quoted, weak, list, mismatch)\n");
}

static void test_manifest_parsing() {
  const char* shaRoot = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
  const char* shaIdx  = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
  const char* shaJs   = "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc";
  char json[1024];
  std::snprintf(
    json, sizeof(json),
    "{\"version\":\"2.1.0\",\"tabletSha\":\"%s\",\"tabletGz\":212345,"
    "\"files\":{"
    "\"/index.html\":{\"gz\":\"/index.html.gz\",\"sha\":\"%s\",\"size\":1420},"
    "\"/tablet.html\":{\"gz\":\"/tablet.html.gz\",\"sha\":\"%s\",\"size\":212345},"
    "\"/assets/app-abc123.js\":{\"gz\":\"/assets/app-abc123.js.gz\",\"sha\":\"%s\",\"size\":54321}"
    "}}",
    shaRoot, shaIdx, shaRoot, shaJs);

  char shaOut[65];
  uint32_t gzLen = 0;
  CHECK(webuiManifestGetRoot(json, shaOut, sizeof(shaOut), &gzLen));
  CHECK(strcmp(shaOut, shaRoot) == 0);
  CHECK(gzLen == 212345);

  char gzPath[96];
  uint32_t sz = 0;
  CHECK(webuiManifestLookup(json, "/index.html", gzPath, sizeof(gzPath), shaOut, sizeof(shaOut), &sz));
  CHECK(strcmp(gzPath, "/index.html.gz") == 0);
  CHECK(strcmp(shaOut, shaIdx) == 0);
  CHECK(sz == 1420);

  CHECK(webuiManifestLookup(json, "/tablet.html", gzPath, sizeof(gzPath), shaOut, sizeof(shaOut), &sz));
  CHECK(strcmp(gzPath, "/tablet.html.gz") == 0);
  CHECK(strcmp(shaOut, shaRoot) == 0);
  CHECK(sz == 212345);

  CHECK(webuiManifestLookup(json, "/assets/app-abc123.js", gzPath, sizeof(gzPath), shaOut, sizeof(shaOut), &sz));
  CHECK(strcmp(gzPath, "/assets/app-abc123.js.gz") == 0);
  CHECK(strcmp(shaOut, shaJs) == 0);
  CHECK(sz == 54321);

  CHECK(!webuiManifestLookup(json, "/assets/missing.js", gzPath, sizeof(gzPath), shaOut, sizeof(shaOut), &sz));

  // Truncated / malformed JSON must fail cleanly
  const char* trunc = "{\"tabletSha\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\",\"files\":{\"/index.html\":{\"gz\":\"/index.html.gz\"";
  CHECK(!webuiManifestGetRoot(trunc, shaOut, sizeof(shaOut), &gzLen));
  CHECK(!webuiManifestLookup(trunc, "/index.html", gzPath, sizeof(gzPath), shaOut, sizeof(shaOut), &sz));

  std::printf("OK   webuiManifestGetRoot & webuiManifestLookup + truncated rejection\n");
}

int main() {
  test_sanitize_asset_path();
  test_mime_types();
  test_etag_match();
  test_manifest_parsing();
  std::printf("ALL WEBUI HOST TESTS PASSED.\n");
  return 0;
}
