// ============================================================
//  webui_fs.h — LittleFS ("webui" partition) WebApp asset server,
//  ETag/SHA-256 caching, USB tablet.html.gz reader, and recovery fallback.
// ============================================================
#pragma once
#include <stddef.h>
#include <stdint.h>

class WebServer;

bool        webuiFsBegin();
void        webuiFsUnmount();
bool        webuiFsRemount();
bool        webuiFsReady();

const char* webuiTabletSha();
size_t      webuiTabletGzLen();
size_t      webuiFsTotalBytes();
size_t      webuiFsUsedBytes();

bool        webuiFsServeRoute(WebServer* srv, const char* routeKey, bool immutable);
bool        webuiFsServeAsset(WebServer* srv, const char* uri);
void        webuiFsSendRecovery(WebServer* srv);

int         webuiFsReadTablet(size_t offset, uint8_t* out, size_t len);
void        webuiFsCloseTablet();
