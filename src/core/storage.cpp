// ============================================================
//  storage.cpp — Unified StorageFS facade for TENGEN (microSD + LittleFS).
//  Safe shared-SPI arbitration on T-Embed CC1101 (MOSI 9, MISO 10, SCLK 11,
//  SD CS 13, TFT CS 41, CC1101 CS 12, nRF24 CS 44) with automatic fallback.
// ============================================================
#include "core/storage.h"
#include <Arduino.h>
#include <LittleFS.h>
#include <SD.h>
#include <SPI.h>
#include <string.h>
#include "core/board.h"
#include "core/crumb.h"
#include "core/display.h"

static bool     s_begun       = false;
static bool     s_lfsOk       = false;
static bool     s_sdOk        = false;
static uint64_t s_sdTotal     = 0;
static uint8_t  s_sdIoErrors  = 0;

struct SpiSdGuard {
  SpiSdGuard() {
    digitalWrite(PIN_TFT_CS, HIGH);
    digitalWrite(PIN_LORA_CS, HIGH);
    digitalWrite(PIN_NRF_CS, HIGH);
    SET_BUS_READ_MODE;
  }
  ~SpiSdGuard() {
    digitalWrite(PIN_SD_CS, HIGH);
  }
};

static void sdNoteError() {
  if (!s_sdOk) return;
  if (++s_sdIoErrors >= 2) {
    SpiSdGuard g;
    SD.end();
    s_sdOk = false;
    s_sdTotal = 0;
  }
}

static void sdNoteOk() {
  s_sdIoErrors = 0;
}

static fs::FS& activeFs() {
  return s_sdOk ? (fs::FS&)SD : (fs::FS&)LittleFS;
}

bool storageEnsureLittleFS() {
  if (s_lfsOk) return true;
  // Prefer dedicated "storage" partition (v2.1+ 16 MB layout), fallback to legacy "spiffs" for OTA compat.
  s_lfsOk = LittleFS.begin(true, "/littlefs", 10, "storage")
         || LittleFS.begin(true, "/littlefs", 10, "spiffs");
  return s_lfsOk;
}

bool storageBegin() {
  if (s_begun) return storageReady();
  s_begun = true;

  crumbFeed();
  storageEnsureLittleFS();

  pinMode(PIN_SD_CS, OUTPUT);
  digitalWrite(PIN_SD_CS, HIGH);

  SPIClass* spi = &tft.getSPIinstance();
  {
    SpiSdGuard g;
    crumbFeed();
    if (SD.begin(PIN_SD_CS, *spi, 20000000)) {
      uint8_t ct = SD.cardType();
      if (ct != CARD_NONE) {
        s_sdOk = true;
        s_sdTotal = SD.totalBytes();
        s_sdIoErrors = 0;
      } else {
        SD.end();
        s_sdOk = false;
      }
    } else {
      s_sdOk = false;
    }
  }
  if (s_sdOk) storageMkdirP("/tengen/bb");
  crumbFeed();
  return storageReady();
}

StorageBackend storageBackend() {
  if (s_sdOk) return STORAGE_SD;
  if (s_lfsOk) return STORAGE_LITTLEFS;
  return STORAGE_NONE;
}

bool storageIsSd()    { return s_sdOk; }
bool storageReady()   { return s_sdOk || s_lfsOk; }

const char* storageName() {
  if (s_sdOk) return "microSD";
  if (s_lfsOk) return "LittleFS";
  return "NONE";
}

uint64_t storageTotalBytes() {
  if (s_sdOk) return s_sdTotal;
  if (s_lfsOk) return LittleFS.totalBytes();
  return 0;
}

uint64_t storageUsedBytes() {
  if (s_sdOk) {
    SpiSdGuard g;
    return SD.usedBytes();
  }
  if (s_lfsOk) return LittleFS.usedBytes();
  return 0;
}

bool storageMkdirP(const char* dirPath) {
  if (!storageReady() || !dirPath || !dirPath[0]) return false;
  char buf[96];
  strlcpy(buf, dirPath, sizeof(buf));
  size_t n = strlen(buf);
  if (n > 1 && buf[n - 1] == '/') buf[n - 1] = 0;

  if (s_sdOk) {
    SpiSdGuard g;
    for (size_t i = 1; buf[i]; i++) {
      if (buf[i] == '/') {
        buf[i] = 0;
        if (!SD.exists(buf)) SD.mkdir(buf);
        buf[i] = '/';
      }
    }
    bool ok = SD.exists(buf) || SD.mkdir(buf);
    if (!ok) sdNoteError(); else sdNoteOk();
    return ok;
  }
  for (size_t i = 1; buf[i]; i++) {
    if (buf[i] == '/') {
      buf[i] = 0;
      if (!LittleFS.exists(buf)) LittleFS.mkdir(buf);
      buf[i] = '/';
    }
  }
  return LittleFS.exists(buf) || LittleFS.mkdir(buf);
}

bool storageExists(const char* path) {
  if (!storageReady() || !path) return false;
  if (s_sdOk) {
    SpiSdGuard g;
    return SD.exists(path);
  }
  return LittleFS.exists(path);
}

bool storageRemove(const char* path) {
  if (!storageReady() || !path) return false;
  if (s_sdOk) {
    SpiSdGuard g;
    return SD.remove(path);
  }
  return LittleFS.remove(path);
}

size_t storageFileSize(const char* path) {
  if (!storageReady() || !path) return 0;
  if (s_sdOk) {
    SpiSdGuard g;
    if (!SD.exists(path)) return 0;
    File f = SD.open(path, "r");
    if (!f) return 0;
    size_t sz = f.size();
    f.close();
    return sz;
  }
  if (!LittleFS.exists(path)) return 0;
  File f = LittleFS.open(path, "r");
  if (!f) return 0;
  size_t sz = f.size();
  f.close();
  return sz;
}

static bool writeImpl(const char* path, const void* data, size_t len, const char* mode) {
  if (!storageReady() || !path || (!data && len > 0)) return false;
  if (s_sdOk) {
    SpiSdGuard g;
    File f = SD.open(path, mode);
    if (!f) { sdNoteError(); return false; }
    const uint8_t* p = (const uint8_t*)data;
    size_t rem = len;
    bool ok = true;
    while (rem > 0) {
      size_t chunk = rem > 4096 ? 4096 : rem;
      size_t w = f.write(p, chunk);
      crumbFeed();
      if (w != chunk) { ok = false; break; }
      p += chunk;
      rem -= chunk;
    }
    f.close();
    if (!ok) sdNoteError(); else sdNoteOk();
    return ok;
  }
  File f = activeFs().open(path, mode);
  if (!f) return false;
  size_t w = len ? f.write((const uint8_t*)data, len) : 0;
  f.close();
  return w == len;
}

bool storageAppend(const char* path, const void* data, size_t len) {
  return writeImpl(path, data, len, "a");
}

bool storageWrite(const char* path, const void* data, size_t len) {
  return writeImpl(path, data, len, "w");
}

int storageReadAt(const char* path, size_t offset, void* out, size_t maxLen) {
  if (!storageReady() || !path || !out || maxLen == 0) return -1;
  if (s_sdOk) {
    SpiSdGuard g;
    if (!SD.exists(path)) return -1;
    File f = SD.open(path, "r");
    if (!f) { sdNoteError(); return -1; }
    if (offset > 0 && !f.seek(offset)) { f.close(); return -1; }
    int rd = f.read((uint8_t*)out, maxLen);
    crumbFeed();
    f.close();
    if (rd < 0) sdNoteError(); else sdNoteOk();
    return rd;
  }
  if (!LittleFS.exists(path)) return -1;
  File f = LittleFS.open(path, "r");
  if (!f) return -1;
  if (offset > 0 && !f.seek(offset)) { f.close(); return -1; }
  int rd = f.read((uint8_t*)out, maxLen);
  f.close();
  return rd;
}

int storageListDir(const char* dirPath, StorageEntry* out, int maxEntries) {
  if (!storageReady() || !dirPath || !out || maxEntries <= 0) return 0;
  int cnt = 0;
  if (s_sdOk) {
    SpiSdGuard g;
    File dir = SD.open(dirPath);
    if (!dir || !dir.isDirectory()) { if (dir) dir.close(); return 0; }
    while (cnt < maxEntries) {
      File ent = dir.openNextFile();
      if (!ent) break;
      if (!ent.isDirectory()) {
        const char* nm = ent.name();
        const char* base = strrchr(nm, '/');
        base = base ? base + 1 : nm;
        strlcpy(out[cnt].name, base, sizeof(out[cnt].name));
        out[cnt].size = (uint32_t)ent.size();
        cnt++;
      }
      ent.close();
      crumbFeed();
    }
    dir.close();
    return cnt;
  }
  File dir = LittleFS.open(dirPath);
  if (!dir || !dir.isDirectory()) { if (dir) dir.close(); return 0; }
  while (cnt < maxEntries) {
    File ent = dir.openNextFile();
    if (!ent) break;
    if (!ent.isDirectory()) {
      const char* nm = ent.name();
      const char* base = strrchr(nm, '/');
      base = base ? base + 1 : nm;
      strlcpy(out[cnt].name, base, sizeof(out[cnt].name));
      out[cnt].size = (uint32_t)ent.size();
      cnt++;
    }
    ent.close();
  }
  dir.close();
  return cnt;
}
