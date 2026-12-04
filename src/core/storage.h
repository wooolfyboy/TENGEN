// ============================================================
//  storage.h — Unified StorageFS facade (microSD primary + LittleFS fallback).
//  Shares TFT_eSPI SPI bus safely (SET_BUS_READ_MODE, CS arbitration, WDT-safe).
// ============================================================
#pragma once
#include <stddef.h>
#include <stdint.h>

enum StorageBackend : uint8_t {
  STORAGE_NONE     = 0,
  STORAGE_LITTLEFS = 1,
  STORAGE_SD       = 2,
};

struct StorageEntry {
  char     name[32];
  uint32_t size;
};

bool           storageBegin();
bool           storageEnsureLittleFS();
StorageBackend storageBackend();
bool           storageIsSd();
bool           storageReady();
const char*    storageName();
uint64_t       storageTotalBytes();
uint64_t       storageUsedBytes();

bool   storageMkdirP(const char* dirPath);
bool   storageExists(const char* path);
bool   storageRemove(const char* path);
size_t storageFileSize(const char* path);
bool   storageAppend(const char* path, const void* data, size_t len);
bool   storageWrite(const char* path, const void* data, size_t len);
int    storageReadAt(const char* path, size_t offset, void* out, size_t maxLen);
int    storageListDir(const char* dirPath, StorageEntry* out, int maxEntries);
