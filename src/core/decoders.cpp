// ============================================================
//  decoders.cpp — Loads /decoders/*.json via StorageFS into PSRAM
//  declarative OOK / IR / BLE registries and exposes /api/decoders.
// ============================================================
#include "core/decoders.h"
#include <stdlib.h>
#include <string.h>
#include "core/decl_json.h"
#include "core/jsonutil.h"
#include "core/psram.h"
#include "core/storage.h"
#include "ble/ble_declarative.h"
#include "probe/ir.h"
#include "probe/ir_declarative.h"
#include "subghz/ook.h"
#include "subghz/ook_declarative.h"

static const size_t DEC_MAX_FILE_BYTES = 4096;
static const int    DEC_MAX_FILES      = 48;

static int s_loaded = 0;
static int s_errors = 0;

static bool irDeclHookAdapter(const uint16_t* d, int n, IrCode& out) {
  IrDeclMatch m;
  if (!irDeclDecode(d, n, m)) return false;
  snprintf(out.proto, sizeof(out.proto), "%s", m.proto);
  out.addr   = m.addr;
  out.cmd    = m.cmd;
  out.bits   = m.bits;
  out.rep    = m.rep;
  out.toggle = m.toggle;
  out.brand  = m.brand;
  return true;
}

void decodersBegin() {
  ookSetDeclHook(ookDeclDecode);
  irSetDeclHook(irDeclHookAdapter);
  decodersReload();
}

int decodersReload() {
  ookDeclClear();
  irDeclClear();
  bleDeclClear();
  s_loaded = 0;
  s_errors = 0;

  if (!storageReady()) return 0;

  StorageEntry* entries = psAlloc<StorageEntry>(DEC_MAX_FILES);
  char* buf = psAlloc<char>(DEC_MAX_FILE_BYTES + 1);
  if (!entries || !buf) {
    if (entries) free(entries);
    if (buf) free(buf);
    return 0;
  }

  int nFiles = storageListDir("/decoders", entries, DEC_MAX_FILES);
  for (int i = 0; i < nFiles; i++) {
    const char* name = entries[i].name;
    if (!declSanitizeFilename(name)) continue;
    if (entries[i].size == 0 || entries[i].size > DEC_MAX_FILE_BYTES) {
      s_errors++;
      continue;
    }

    char path[64];
    snprintf(path, sizeof(path), "/decoders/%s", name);
    int rd = storageReadAt(path, 0, buf, DEC_MAX_FILE_BYTES);
    if (rd <= 0) {
      s_errors++;
      continue;
    }
    buf[rd] = 0;

    DeclJson J(buf, (size_t)rd);
    char typ[16] = "";
    if (!J.getStr("type", typ, sizeof(typ))) {
      s_errors++;
      continue;
    }

    bool ok = false;
    if (strcmp(typ, "ook") == 0) {
      OokDeclProfile p;
      ok = ookDeclParseJson(buf, (size_t)rd, p) && ookDeclAdd(p);
    } else if (strcmp(typ, "ir") == 0) {
      IrDeclProfile p;
      ok = irDeclParseJson(buf, (size_t)rd, p) && irDeclAdd(p);
    } else if (strcmp(typ, "ble") == 0) {
      BleDeclProfile p;
      ok = bleDeclParseJson(buf, (size_t)rd, p) && bleDeclAdd(p);
    }

    if (ok) s_loaded++;
    else s_errors++;
  }

  free(buf);
  free(entries);
  return s_loaded;
}

void decodersStatusJson(String& o) {
  o.reserve(512);
  o = "{\"ok\":true,\"dir\":\"/decoders\",\"storage\":";
  jsonStr(o, storageName());
  o += ",\"loaded\":"; o += s_loaded;
  o += ",\"errors\":"; o += s_errors;

  o += ",\"ook\":[";
  for (int i = 0; i < ookDeclCount(); i++) {
    const OokDeclProfile* p = ookDeclGet(i);
    if (i) o += ',';
    jsonStr(o, p ? p->name : "");
  }
  o += "],\"ir\":[";
  for (int i = 0; i < irDeclCount(); i++) {
    const IrDeclProfile* p = irDeclGet(i);
    if (i) o += ',';
    jsonStr(o, p ? p->name : "");
  }
  o += "],\"ble\":[";
  for (int i = 0; i < bleDeclCount(); i++) {
    const BleDeclProfile* p = bleDeclGet(i);
    if (i) o += ',';
    jsonStr(o, p ? p->name : "");
  }
  o += "]}";
}
