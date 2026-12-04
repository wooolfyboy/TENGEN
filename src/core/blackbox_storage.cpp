// ============================================================
//  blackbox_storage.cpp — TENGEN Black Box PSRAM ring buffers,
//  microSD daily segments (/tengen/bb/YYYYMMDD.bbf/.bbe), LittleFS fallback,
//  and /api/bb/* JSON/CSV serializers.
// ============================================================
#include "core/blackbox.h"
#include "core/blackbox_internal.h"
#include "core/bb_util.h"
#include "core/storage.h"
#include <LittleFS.h>
#include <stdlib.h>
#include <string.h>
#include "core/psram.h"
#include "core/crumb.h"
#include "core/jsonutil.h"
#include "gallery/astro.h"

// ---------- Storage constants ----------
static const int      BB_RAM_FRAMES    = 4096;        // 128 KB in PSRAM
static const int      BB_RAM_EVENTS    = 1024;        // 48 KB in PSRAM
static const int      BB_F_SEGS        = 8;           // LittleFS /bb/f0..f7.bin
static const uint32_t BB_F_SEG_MAX     = 200000;      // 200 KB/seg -> 1.6 MB max
static const int      BB_E_SEGS        = 4;           // LittleFS /bb/e0..e3.bin
static const uint32_t BB_E_SEG_MAX     = 96000;       // 96 KB/seg  -> 384 KB max
static const uint64_t BB_LFS_CAP       = (uint64_t)BB_F_SEGS * BB_F_SEG_MAX + (uint64_t)BB_E_SEGS * BB_E_SEG_MAX;
static const uint64_t BB_SD_CAP_BYTES  = 512ULL * 1024ULL * 1024ULL;
static const uint32_t BB_FLUSH_MS      = 300000UL;    // flush every 5 minutes
static const uint32_t BB_META_MAGIC    = 0x54474231;  // "TGB1"
static const int      BB_SD_LIST_MAX   = 128;         // PSRAM directory scan buffer

struct __attribute__((packed)) BBMeta {
  uint32_t magic;
  uint8_t  fSeg;
  uint8_t  eSeg;
  uint16_t pad;
  uint32_t totalFrames;
  uint32_t totalEvents;
};

// ---------- PSRAM ring buffers ----------
static BBFrame*      s_frames     = nullptr;
static BBEvent*      s_events     = nullptr;
static StorageEntry* s_sdList     = nullptr;
static uint32_t      s_fHead      = 0;   // monotonic write counter (index = seq % BB_RAM_FRAMES)
static uint32_t      s_fCount     = 0;   // valid items in RAM (<= BB_RAM_FRAMES)
static uint32_t      s_fFlushed   = 0;   // monotonic counter already flushed to storage
static uint32_t      s_eHead      = 0;
static uint32_t      s_eCount     = 0;
static uint32_t      s_eFlushed   = 0;

static bool     s_fsOk       = false;
static uint8_t  s_fSeg       = 0;
static uint8_t  s_eSeg       = 0;
static uint32_t s_totFrames  = 0;
static uint32_t s_totEvents  = 0;
static uint64_t s_fsUsed     = 0;
static uint32_t s_lastFlush  = 0;

static void lfsSegPath(char* out, size_t n, char kind, uint8_t idx) {
  snprintf(out, n, "/bb/%c%u.bin", kind, (unsigned)idx);
}

static void sdDayPath(char* out, size_t n, const char* day, const char* ext) {
  snprintf(out, n, "/tengen/bb/%s.%s", day, ext);
}

static uint64_t activeFsCap() {
  if (storageIsSd()) {
    uint64_t tot = storageTotalBytes();
    uint64_t lim = tot > 0 ? (tot * 8ULL) / 10ULL : BB_SD_CAP_BYTES;
    return lim < BB_SD_CAP_BYTES ? lim : BB_SD_CAP_BYTES;
  }
  return BB_LFS_CAP;
}

static bool parseBbEntryDay(const char* name, char dayOut[9], bool& isFrame) {
  if (!name) return false;
  size_t len = strlen(name);
  if (len != 12 || name[8] != '.') return false;
  char d[9];
  memcpy(d, name, 8);
  d[8] = 0;
  if (!bbValidDayKey(d)) return false;
  if (strcmp(name + 9, "bbf") == 0)      isFrame = true;
  else if (strcmp(name + 9, "bbe") == 0) isFrame = false;
  else return false;
  memcpy(dayOut, d, 9);
  return true;
}

static int cmpEntryName(const void* a, const void* b) {
  const StorageEntry* ea = (const StorageEntry*)a;
  const StorageEntry* eb = (const StorageEntry*)b;
  return strcmp(ea->name, eb->name);
}

static int scanSdFilesSorted(uint64_t* usedOut = nullptr) {
  if (usedOut) *usedOut = 0;
  if (!storageIsSd() || !s_sdList) return 0;
  int n = storageListDir("/tengen/bb", s_sdList, BB_SD_LIST_MAX);
  if (n > 1) qsort(s_sdList, (size_t)n, sizeof(StorageEntry), cmpEntryName);
  if (usedOut) {
    uint64_t sum = 0;
    for (int i = 0; i < n; i++) sum += s_sdList[i].size;
    *usedOut = sum;
  }
  return n;
}

static void recalcFsUsed() {
  if (!s_fsOk) { s_fsUsed = 0; return; }
  if (storageIsSd()) {
    scanSdFilesSorted(&s_fsUsed);
    return;
  }
  uint64_t sum = 0;
  char p[24];
  for (uint8_t i = 0; i < BB_F_SEGS; i++) {
    lfsSegPath(p, sizeof p, 'f', i);
    if (LittleFS.exists(p)) { File f = LittleFS.open(p, "r"); if (f) { sum += f.size(); f.close(); } }
  }
  for (uint8_t i = 0; i < BB_E_SEGS; i++) {
    lfsSegPath(p, sizeof p, 'e', i);
    if (LittleFS.exists(p)) { File f = LittleFS.open(p, "r"); if (f) { sum += f.size(); f.close(); } }
  }
  s_fsUsed = sum;
}

static void saveLfsMeta() {
  if (!s_fsOk) return;
  BBMeta m = { BB_META_MAGIC, s_fSeg, s_eSeg, 0, s_totFrames, s_totEvents };
  File f = LittleFS.open("/bb/meta.bin", "w");
  if (f) { f.write((const uint8_t*)&m, sizeof(m)); f.close(); }
}

static void pushFrameRam(const BBFrame& fr) {
  if (!s_frames) return;
  s_frames[s_fHead % BB_RAM_FRAMES] = fr;
  s_fHead++;
  if (s_fCount < BB_RAM_FRAMES) s_fCount++;
}

static void pushEventRam(const BBEvent& ev) {
  if (!s_events) return;
  s_events[s_eHead % BB_RAM_EVENTS] = ev;
  s_eHead++;
  if (s_eCount < BB_RAM_EVENTS) s_eCount++;
}

bool bbStorageReady() { return s_frames && s_events; }

void bbStoragePushFrame(const BBFrame& fr) {
  pushFrameRam(fr);
  s_totFrames++;
}

void bbStoragePushEvent(const BBEvent& ev) {
  pushEventRam(ev);
  s_totEvents++;
}

void bbStorageMaybeFlush(uint32_t now, bool safeToFlush) {
  if (!safeToFlush) return;
  uint32_t dF = s_fHead - s_fFlushed;
  uint32_t dE = s_eHead - s_eFlushed;
  if ((dF >= 64 || dE >= 32) || ((dF > 0 || dE > 0) && (uint32_t)(now - s_lastFlush) >= BB_FLUSH_MS)) {
    bbFlush();
  }
}

static void loadExistingFromLfs() {
  if (!LittleFS.exists("/bb")) LittleFS.mkdir("/bb");

  BBMeta m = {};
  if (LittleFS.exists("/bb/meta.bin")) {
    File f = LittleFS.open("/bb/meta.bin", "r");
    if (f && f.read((uint8_t*)&m, sizeof(m)) == sizeof(m) && m.magic == BB_META_MAGIC) {
      s_fSeg      = m.fSeg % BB_F_SEGS;
      s_eSeg      = m.eSeg % BB_E_SEGS;
      s_totFrames = m.totalFrames;
      s_totEvents = m.totalEvents;
    }
    if (f) f.close();
  }

  char p[24];
  BBFrame fr;
  for (int step = 1; step <= BB_F_SEGS; step++) {
    uint8_t seg = (s_fSeg + step) % BB_F_SEGS;
    lfsSegPath(p, sizeof p, 'f', seg);
    if (!LittleFS.exists(p)) continue;
    File f = LittleFS.open(p, "r");
    if (!f) continue;
    while (f.read((uint8_t*)&fr, sizeof(fr)) == sizeof(fr)) pushFrameRam(fr);
    f.close();
  }
  s_fFlushed = s_fHead;

  BBEvent ev;
  for (int step = 1; step <= BB_E_SEGS; step++) {
    uint8_t seg = (s_eSeg + step) % BB_E_SEGS;
    lfsSegPath(p, sizeof p, 'e', seg);
    if (!LittleFS.exists(p)) continue;
    File f = LittleFS.open(p, "r");
    if (!f) continue;
    while (f.read((uint8_t*)&ev, sizeof(ev)) == sizeof(ev)) pushEventRam(ev);
    f.close();
  }
  s_eFlushed = s_eHead;
  recalcFsUsed();
}

static void loadExistingFromSd() {
  int n = scanSdFilesSorted(&s_fsUsed);
  if (n <= 0) {
    s_fFlushed = s_fHead;
    s_eFlushed = s_eHead;
    return;
  }

  // Count total records across days & load only the newest tail that fits in PSRAM rings
  uint32_t totF = 0, totE = 0;
  for (int i = 0; i < n; i++) {
    char d[9]; bool isF = false;
    if (!parseBbEntryDay(s_sdList[i].name, d, isF)) continue;
    if (isF) totF += s_sdList[i].size / sizeof(BBFrame);
    else     totE += s_sdList[i].size / sizeof(BBEvent);
  }
  s_totFrames = totF;
  s_totEvents = totE;

  // Walk newest -> oldest to find earliest file to load for frames, then read forward
  uint32_t fKeep = 0;
  int firstFIdx = n;
  for (int i = n - 1; i >= 0; i--) {
    char d[9]; bool isF = false;
    if (!parseBbEntryDay(s_sdList[i].name, d, isF) || !isF) continue;
    fKeep += s_sdList[i].size / sizeof(BBFrame);
    firstFIdx = i;
    if (fKeep >= (uint32_t)BB_RAM_FRAMES) break;
  }
  char p[48];
  BBFrame fChunk[32];
  for (int i = firstFIdx; i < n; i++) {
    char d[9]; bool isF = false;
    if (!parseBbEntryDay(s_sdList[i].name, d, isF) || !isF) continue;
    snprintf(p, sizeof p, "/tengen/bb/%s", s_sdList[i].name);
    size_t sz = s_sdList[i].size;
    size_t off = 0;
    uint32_t fileRecs = (uint32_t)(sz / sizeof(BBFrame));
    if (fKeep > (uint32_t)BB_RAM_FRAMES && i == firstFIdx) {
      uint32_t skip = fKeep - (uint32_t)BB_RAM_FRAMES;
      if (skip < fileRecs) off = (size_t)skip * sizeof(BBFrame);
    }
    while (off + sizeof(BBFrame) <= sz) {
      int rd = storageReadAt(p, off, fChunk, sizeof(fChunk));
      if (rd <= 0) break;
      int cnt = rd / (int)sizeof(BBFrame);
      for (int k = 0; k < cnt; k++) pushFrameRam(fChunk[k]);
      off += (size_t)cnt * sizeof(BBFrame);
      crumbFeed();
    }
  }
  s_fFlushed = s_fHead;

  // Same for events
  uint32_t eKeep = 0;
  int firstEIdx = n;
  for (int i = n - 1; i >= 0; i--) {
    char d[9]; bool isF = false;
    if (!parseBbEntryDay(s_sdList[i].name, d, isF) || isF) continue;
    eKeep += s_sdList[i].size / sizeof(BBEvent);
    firstEIdx = i;
    if (eKeep >= (uint32_t)BB_RAM_EVENTS) break;
  }
  BBEvent eChunk[16];
  for (int i = firstEIdx; i < n; i++) {
    char d[9]; bool isF = false;
    if (!parseBbEntryDay(s_sdList[i].name, d, isF) || isF) continue;
    snprintf(p, sizeof p, "/tengen/bb/%s", s_sdList[i].name);
    size_t sz = s_sdList[i].size;
    size_t off = 0;
    uint32_t fileRecs = (uint32_t)(sz / sizeof(BBEvent));
    if (eKeep > (uint32_t)BB_RAM_EVENTS && i == firstEIdx) {
      uint32_t skip = eKeep - (uint32_t)BB_RAM_EVENTS;
      if (skip < fileRecs) off = (size_t)skip * sizeof(BBEvent);
    }
    while (off + sizeof(BBEvent) <= sz) {
      int rd = storageReadAt(p, off, eChunk, sizeof(eChunk));
      if (rd <= 0) break;
      int cnt = rd / (int)sizeof(BBEvent);
      for (int k = 0; k < cnt; k++) pushEventRam(eChunk[k]);
      off += (size_t)cnt * sizeof(BBEvent);
      crumbFeed();
    }
  }
  s_eFlushed = s_eHead;
}

static void pruneSdRetention() {
  uint64_t cap = activeFsCap();
  int n = scanSdFilesSorted(&s_fsUsed);
  if (s_fsUsed <= cap || n <= 2) return;
  uint64_t target = (cap * 9ULL) / 10ULL;
  char p[48];
  for (int i = 0; i < n - 2 && s_fsUsed > target; i++) {
    char d[9]; bool isF = false;
    if (!parseBbEntryDay(s_sdList[i].name, d, isF)) continue;
    snprintf(p, sizeof p, "/tengen/bb/%s", s_sdList[i].name);
    if (storageRemove(p)) {
      s_fsUsed = s_fsUsed >= s_sdList[i].size ? (s_fsUsed - s_sdList[i].size) : 0;
    }
    crumbFeed();
  }
}

static bool flushToSd(uint32_t dF, uint32_t dE) {
  if (!storageIsSd()) return false;
  storageMkdirP("/tengen/bb");
  char p[48];
  int32_t tz = astroTzOffset();

  if (dF > 0) {
    if (dF > BB_RAM_FRAMES) s_fFlushed = s_fHead - BB_RAM_FRAMES;
    uint32_t seq = s_fFlushed;
    while (seq < s_fHead) {
      char day[9];
      const BBFrame& first = s_frames[seq % BB_RAM_FRAMES];
      bbDayKeyFromUnix(first.ts, tz, (first.flags & BBF_TIME_OK) != 0, day);
      BBFrame batch[32];
      int bn = 0;
      uint32_t nextSeq = seq;
      while (nextSeq < s_fHead && bn < 32) {
        const BBFrame& fr = s_frames[nextSeq % BB_RAM_FRAMES];
        char d2[9];
        bbDayKeyFromUnix(fr.ts, tz, (fr.flags & BBF_TIME_OK) != 0, d2);
        if (strcmp(d2, day) != 0) break;
        batch[bn++] = fr;
        nextSeq++;
      }
      sdDayPath(p, sizeof p, day, "bbf");
      if (!storageAppend(p, batch, (size_t)bn * sizeof(BBFrame))) return false;
      seq = nextSeq;
      s_fFlushed = seq;
    }
  }

  if (dE > 0) {
    if (dE > BB_RAM_EVENTS) s_eFlushed = s_eHead - BB_RAM_EVENTS;
    uint32_t seq = s_eFlushed;
    while (seq < s_eHead) {
      char day[9];
      const BBEvent& first = s_events[seq % BB_RAM_EVENTS];
      bbDayKeyFromUnix(first.ts, tz, (first.flags & BBF_TIME_OK) != 0, day);
      BBEvent batch[16];
      int bn = 0;
      uint32_t nextSeq = seq;
      while (nextSeq < s_eHead && bn < 16) {
        const BBEvent& ev = s_events[nextSeq % BB_RAM_EVENTS];
        char d2[9];
        bbDayKeyFromUnix(ev.ts, tz, (ev.flags & BBF_TIME_OK) != 0, d2);
        if (strcmp(d2, day) != 0) break;
        batch[bn++] = ev;
        nextSeq++;
      }
      sdDayPath(p, sizeof p, day, "bbe");
      if (!storageAppend(p, batch, (size_t)bn * sizeof(BBEvent))) return false;
      seq = nextSeq;
      s_eFlushed = seq;
    }
  }

  pruneSdRetention();
  recalcFsUsed();
  s_lastFlush = millis();
  return true;
}

static void flushToLfs(uint32_t dF, uint32_t dE) {
  if (!LittleFS.exists("/bb")) LittleFS.mkdir("/bb");
  char p[24];
  if (dF > 0) {
    if (dF > BB_RAM_FRAMES) { s_fFlushed = s_fHead - BB_RAM_FRAMES; dF = BB_RAM_FRAMES; }
    lfsSegPath(p, sizeof p, 'f', s_fSeg);
    File f = LittleFS.open(p, "a");
    if (f) {
      if (f.size() + dF * sizeof(BBFrame) > BB_F_SEG_MAX) {
        f.close();
        s_fSeg = (s_fSeg + 1) % BB_F_SEGS;
        lfsSegPath(p, sizeof p, 'f', s_fSeg);
        f = LittleFS.open(p, "w");
      }
      if (f) {
        for (uint32_t seq = s_fFlushed; seq < s_fHead; seq++) {
          f.write((const uint8_t*)&s_frames[seq % BB_RAM_FRAMES], sizeof(BBFrame));
        }
        f.close();
        s_fFlushed = s_fHead;
      }
    }
  }

  if (dE > 0) {
    if (dE > BB_RAM_EVENTS) { s_eFlushed = s_eHead - BB_RAM_EVENTS; dE = BB_RAM_EVENTS; }
    lfsSegPath(p, sizeof p, 'e', s_eSeg);
    File f = LittleFS.open(p, "a");
    if (f) {
      if (f.size() + dE * sizeof(BBEvent) > BB_E_SEG_MAX) {
        f.close();
        s_eSeg = (s_eSeg + 1) % BB_E_SEGS;
        lfsSegPath(p, sizeof p, 'e', s_eSeg);
        f = LittleFS.open(p, "w");
      }
      if (f) {
        for (uint32_t seq = s_eFlushed; seq < s_eHead; seq++) {
          f.write((const uint8_t*)&s_events[seq % BB_RAM_EVENTS], sizeof(BBEvent));
        }
        f.close();
        s_eFlushed = s_eHead;
      }
    }
  }

  saveLfsMeta();
  recalcFsUsed();
  s_lastFlush = millis();
}

void bbBegin() {
  if (!s_frames) s_frames = psAlloc<BBFrame>(BB_RAM_FRAMES);
  if (!s_events) s_events = psAlloc<BBEvent>(BB_RAM_EVENTS);
  if (!s_sdList) s_sdList = psAlloc<StorageEntry>(BB_SD_LIST_MAX);
  s_fsOk = storageReady() ? true : storageBegin();
  if (s_fsOk) {
    if (storageIsSd()) loadExistingFromSd();
    else loadExistingFromLfs();
  }
  uint32_t now = millis();
  s_lastFlush = now;
  bbWatchResetSample(now);
}

void bbFlush() {
  if (!s_fsOk || !s_frames || !s_events) return;
  uint32_t dF = s_fHead - s_fFlushed;
  uint32_t dE = s_eHead - s_eFlushed;
  if (!dF && !dE) return;

  crumb("bb flush");
  if (storageIsSd()) {
    if (flushToSd(dF, dE)) return;
    // SD error triggered fallback to LittleFS: flush remaining dirty records to LittleFS
    dF = s_fHead - s_fFlushed;
    dE = s_eHead - s_eFlushed;
  }
  if (storageReady()) flushToLfs(dF, dE);
}

void bbClear() {
  s_fHead = s_fCount = s_fFlushed = 0;
  s_eHead = s_eCount = s_eFlushed = 0;
  s_totFrames = s_totEvents = 0;
  s_fSeg = s_eSeg = 0;
  bbWatchOnClear();
  if (s_fsOk) {
    if (storageIsSd()) {
      int n = scanSdFilesSorted();
      char p[48];
      for (int i = 0; i < n; i++) {
        char d[9]; bool isF = false;
        if (!parseBbEntryDay(s_sdList[i].name, d, isF)) continue;
        snprintf(p, sizeof p, "/tengen/bb/%s", s_sdList[i].name);
        storageRemove(p);
      }
    }
    char p[24];
    for (uint8_t i = 0; i < BB_F_SEGS; i++) { lfsSegPath(p, sizeof p, 'f', i); LittleFS.remove(p); }
    for (uint8_t i = 0; i < BB_E_SEGS; i++) { lfsSegPath(p, sizeof p, 'e', i); LittleFS.remove(p); }
    LittleFS.remove("/bb/meta.bin");
    recalcFsUsed();
  }
}

// ---------- Read helpers ----------
void bbGetStats(BBStats& out) {
  out.fsOk         = s_fsOk;
  out.sdActive     = storageIsSd();
  out.watchOn      = bbWatchActive();
  out.stealth      = bbWatchStealth();
  out.totalFrames  = s_totFrames;
  out.totalEvents  = s_totEvents;
  out.ramFrames    = s_fCount;
  out.ramEvents    = s_eCount;
  out.fsUsedBytes  = s_fsUsed;
  out.fsCapBytes   = activeFsCap();
  out.dirtyFrames  = s_fHead - s_fFlushed;
  out.dirtyEvents  = s_eHead - s_eFlushed;
  out.lastFlushMs  = s_lastFlush;
  out.watchStartMs = bbWatchStartMs();
  out.intervalSec  = bbWatchIntervalSec();
}

int bbCopyRecentFrames(BBFrame* out, int maxN) {
  if (!s_frames || !s_fCount || maxN <= 0) return 0;
  int n = min((int)s_fCount, maxN);
  uint32_t startSeq = s_fHead - n;
  for (int i = 0; i < n; i++) out[i] = s_frames[(startSeq + i) % BB_RAM_FRAMES];
  return n;
}

int bbCopyRecentEvents(BBEvent* out, int maxN) {
  if (!s_events || !s_eCount || maxN <= 0) return 0;
  int n = min((int)s_eCount, maxN);
  for (int i = 0; i < n; i++) out[i] = s_events[(s_eHead - 1 - i) % BB_RAM_EVENTS];
  return n;
}

// ---------- JSON & Export API (/api/bb/*) ----------
static void appendFrameArray(String& o, const BBFrame& fr) {
  o += '[';
  o += fr.ts; o += ','; o += fr.flags; o += ','; o += fr.threat; o += ',';
  o += fr.bleTotal; o += ','; o += fr.bleTrackers; o += ','; o += fr.bleKnown; o += ',';
  o += (int)fr.blePeakRssi; o += ','; o += fr.wifiNets; o += ','; o += fr.wifiPps; o += ',';
  o += fr.subBursts; o += ','; o += (int)fr.subFloor; o += ','; o += (int)fr.audioDb; o += ',';
  o += fr.batSoc;
  o += ']';
}

static void appendEventObj(String& o, const BBEvent& ev) {
  o += "{\"t\":"; o += ev.ts;
  o += ",\"k\":"; o += ev.kind;
  o += ",\"f\":"; o += ev.flags;
  o += ",\"r\":"; o += (int)ev.rssi;
  o += ",\"s\":"; o += ev.sev;
  o += ",\"m\":"; o += ev.meta;
  o += ",\"l\":"; jsonStr(o, ev.label);
  o += '}';
}

void bbInfoJson(String& o) {
  BBStats st; bbGetStats(st);
  o.reserve(384);
  o = "{\"ok\":true,\"fs\":"; o += st.fsOk ? "true" : "false";
  o += ",\"sd\":"; o += st.sdActive ? "true" : "false";
  o += ",\"backend\":\""; o += storageName();
  o += "\",\"watch\":"; o += st.watchOn ? "true" : "false";
  o += ",\"intv\":"; o += st.intervalSec;
  o += ",\"frames\":"; o += st.ramFrames;
  o += ",\"events\":"; o += st.ramEvents;
  o += ",\"totF\":"; o += st.totalFrames;
  o += ",\"totE\":"; o += st.totalEvents;
  o += ",\"used\":"; o += (unsigned long long)st.fsUsedBytes;
  o += ",\"cap\":"; o += (unsigned long long)st.fsCapBytes;
  o += ",\"dirty\":"; o += (st.dirtyFrames + st.dirtyEvents);
  o += ",\"now\":"; o += (uint32_t)(astroTimeKnown() ? astroUnixNow() : (millis() / 1000UL));
  o += ",\"timeOk\":"; o += astroTimeKnown() ? "true" : "false";
  o += ",\"days\":[";
  if (st.sdActive) {
    int n = scanSdFilesSorted();
    char days[31][9];
    int dn = 0;
    for (int i = n - 1; i >= 0 && dn < 31; i--) {
      char d[9]; bool isF = false;
      if (!parseBbEntryDay(s_sdList[i].name, d, isF)) continue;
      bool seen = false;
      for (int k = 0; k < dn; k++) if (strcmp(days[k], d) == 0) { seen = true; break; }
      if (!seen) memcpy(days[dn++], d, 9);
    }
    for (int i = 0; i < dn; i++) {
      if (i) o += ',';
      o += '"'; o += days[i]; o += '"';
    }
  }
  o += "]}";
}

void bbFramesJson(String& o, uint32_t sinceTs, int limit) {
  if (limit <= 0 || limit > 400) limit = 240;
  o.reserve(limit * 44 + 64);
  o = "{\"t\":"; o += (uint32_t)(astroTimeKnown() ? astroUnixNow() : (millis() / 1000UL));
  o += ",\"tok\":"; o += astroTimeKnown() ? "true" : "false";
  o += ",\"f\":[";
  if (s_frames && s_fCount > 0) {
    uint32_t startSeq = s_fHead - s_fCount;
    uint32_t firstMatch = s_fHead;
    for (uint32_t seq = startSeq; seq < s_fHead; seq++) {
      const BBFrame& fr = s_frames[seq % BB_RAM_FRAMES];
      if (!sinceTs || fr.ts >= sinceTs) { firstMatch = seq; break; }
    }
    uint32_t avail = (firstMatch < s_fHead) ? (s_fHead - firstMatch) : 0;
    uint32_t step = (avail > (uint32_t)limit) ? ((avail + limit - 1) / limit) : 1;
    bool first = true;
    for (uint32_t seq = firstMatch; seq < s_fHead; seq += step) {
      if (!first) o += ',';
      first = false;
      appendFrameArray(o, s_frames[seq % BB_RAM_FRAMES]);
    }
  }
  o += "]}";
}

void bbEventsJson(String& o, uint32_t sinceTs, int limit) {
  if (limit <= 0 || limit > 200) limit = 100;
  o.reserve(limit * 64 + 32);
  o = "{\"e\":[";
  if (s_events && s_eCount > 0) {
    int outN = 0;
    for (uint32_t i = 0; i < s_eCount && outN < limit; i++) {
      const BBEvent& ev = s_events[(s_eHead - 1 - i) % BB_RAM_EVENTS];
      if (sinceTs && ev.ts < sinceTs) break;
      if (outN > 0) o += ',';
      outN++;
      appendEventObj(o, ev);
    }
  }
  o += "]}";
}

void bbExportJson(String& o, const char* day, const char* fmt) {
  bool hasDay = day && day[0] != 0;
  if (hasDay && !bbValidDayKey(day)) {
    o = "{\"ok\":false,\"err\":\"bad day\"}";
    return;
  }
  bool asCsv = fmt && strcmp(fmt, "csv") == 0;
  int32_t tz = astroTzOffset();

  // If SD active and specific day requested, read directly from /tengen/bb/<day>.bbf/.bbe
  if (storageIsSd() && hasDay) {
    char fp[48], ep[48];
    sdDayPath(fp, sizeof fp, day, "bbf");
    sdDayPath(ep, sizeof ep, day, "bbe");
    size_t fSz = storageFileSize(fp);
    size_t eSz = storageFileSize(ep);
    uint32_t totalF = (uint32_t)(fSz / sizeof(BBFrame));
    uint32_t totalE = (uint32_t)(eSz / sizeof(BBEvent));
    uint32_t step = totalF > 400 ? ((totalF + 399) / 400) : 1;

    if (asCsv) {
      o.reserve(min((uint32_t)400, totalF) * 56 + 96);
      o = "ts,flags,threat,ble,trackers,known,peak_rssi,wifi,wifi_pps,sub_bursts,sub_floor,audio_db,bat\n";
      BBFrame fr;
      for (uint32_t idx = 0; idx < totalF; idx += step) {
        if (storageReadAt(fp, (size_t)idx * sizeof(BBFrame), &fr, sizeof(fr)) != (int)sizeof(fr)) break;
        o += fr.ts; o += ','; o += fr.flags; o += ','; o += fr.threat; o += ',';
        o += fr.bleTotal; o += ','; o += fr.bleTrackers; o += ','; o += fr.bleKnown; o += ',';
        o += (int)fr.blePeakRssi; o += ','; o += fr.wifiNets; o += ','; o += fr.wifiPps; o += ',';
        o += fr.subBursts; o += ','; o += (int)fr.subFloor; o += ','; o += (int)fr.audioDb; o += ',';
        o += fr.batSoc; o += '\n';
      }
      return;
    }

    o.reserve(min((uint32_t)400, totalF) * 44 + min((uint32_t)150, totalE) * 64 + 128);
    o = "{\"ok\":true,\"day\":\""; o += day;
    o += "\",\"backend\":\""; o += storageName();
    o += "\",\"f\":[";
    BBFrame fr;
    bool first = true;
    for (uint32_t idx = 0; idx < totalF; idx += step) {
      if (storageReadAt(fp, (size_t)idx * sizeof(BBFrame), &fr, sizeof(fr)) != (int)sizeof(fr)) break;
      if (!first) o += ',';
      first = false;
      appendFrameArray(o, fr);
    }
    o += "],\"e\":[";
    uint32_t startE = totalE > 150 ? (totalE - 150) : 0;
    BBEvent ev;
    first = true;
    for (uint32_t idx = startE; idx < totalE; idx++) {
      if (storageReadAt(ep, (size_t)idx * sizeof(BBEvent), &ev, sizeof(ev)) != (int)sizeof(ev)) break;
      if (!first) o += ',';
      first = false;
      appendEventObj(o, ev);
    }
    o += "]}";
    return;
  }

  // Fallback / RAM export (optionally filtered by day)
  if (asCsv) {
    o.reserve(min((uint32_t)400, s_fCount) * 56 + 96);
    o = "ts,flags,threat,ble,trackers,known,peak_rssi,wifi,wifi_pps,sub_bursts,sub_floor,audio_db,bat\n";
    if (s_frames && s_fCount > 0) {
      uint32_t startSeq = s_fHead - s_fCount;
      uint32_t step = s_fCount > 400 ? ((s_fCount + 399) / 400) : 1;
      for (uint32_t seq = startSeq; seq < s_fHead; seq += step) {
        const BBFrame& fr = s_frames[seq % BB_RAM_FRAMES];
        if (hasDay) {
          char d2[9];
          bbDayKeyFromUnix(fr.ts, tz, (fr.flags & BBF_TIME_OK) != 0, d2);
          if (strcmp(d2, day) != 0) continue;
        }
        o += fr.ts; o += ','; o += fr.flags; o += ','; o += fr.threat; o += ',';
        o += fr.bleTotal; o += ','; o += fr.bleTrackers; o += ','; o += fr.bleKnown; o += ',';
        o += (int)fr.blePeakRssi; o += ','; o += fr.wifiNets; o += ','; o += fr.wifiPps; o += ',';
        o += fr.subBursts; o += ','; o += (int)fr.subFloor; o += ','; o += (int)fr.audioDb; o += ',';
        o += fr.batSoc; o += '\n';
      }
    }
    return;
  }

  o.reserve(4096);
  o = "{\"ok\":true,\"day\":\""; o += hasDay ? day : "ram";
  o += "\",\"backend\":\""; o += storageName();
  o += "\",\"f\":[";
  if (s_frames && s_fCount > 0) {
    uint32_t startSeq = s_fHead - s_fCount;
    uint32_t step = s_fCount > 400 ? ((s_fCount + 399) / 400) : 1;
    bool first = true;
    for (uint32_t seq = startSeq; seq < s_fHead; seq += step) {
      const BBFrame& fr = s_frames[seq % BB_RAM_FRAMES];
      if (hasDay) {
        char d2[9];
        bbDayKeyFromUnix(fr.ts, tz, (fr.flags & BBF_TIME_OK) != 0, d2);
        if (strcmp(d2, day) != 0) continue;
      }
      if (!first) o += ',';
      first = false;
      appendFrameArray(o, fr);
    }
  }
  o += "],\"e\":[";
  if (s_events && s_eCount > 0) {
    int outN = 0;
    for (uint32_t i = 0; i < s_eCount && outN < 150; i++) {
      const BBEvent& ev = s_events[(s_eHead - 1 - i) % BB_RAM_EVENTS];
      if (hasDay) {
        char d2[9];
        bbDayKeyFromUnix(ev.ts, tz, (ev.flags & BBF_TIME_OK) != 0, d2);
        if (strcmp(d2, day) != 0) continue;
      }
      if (outN > 0) o += ',';
      outN++;
      appendEventObj(o, ev);
    }
  }
  o += "]}";
}
