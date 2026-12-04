// ============================================================
//  blackbox_screens.cpp — Watch ("Дозор") Section UI on T-Embed (320x170)
// ============================================================
#include <Arduino.h>
#include "core/blackbox.h"
#include "core/blackbox_internal.h"
#include "core/battery.h"
#include "core/display.h"
#include "core/theme.h"
#include "core/ui.h"
#include "core/lang.h"
#include "core/timeutil.h"
#include "gallery/astro.h"
#include "intel/intel.h"

enum { W_SCR_STATUS = 0, W_SCR_EVENTS, W_SCR_ARCHIVE, W_SCR_NUM };
static int      s_wScr         = W_SCR_STATUS;
static int      s_evScroll     = 0;
static bool     s_clearConfirm = false;
static uint32_t s_clearConfMs  = 0;

void bbWatchOnClear() { s_evScroll = 0; }

static void iconWatch(int x, int y, uint16_t c, uint16_t bg) {
  // Tactical Black Box + Heavenly Eye reticle
  spr.drawRoundRect(x - 13, y - 9, 26, 18, 3, c);
  spr.drawCircle(x, y, 5, c);
  spr.fillCircle(x, y, 2, c);
  spr.drawFastHLine(x - 10, y, 4, c);
  spr.drawFastHLine(x + 7, y, 4, c);
  spr.drawPixel(x - 10, y - 6, c);
  (void)bg;
}

static void watchSubtitle(char* out, size_t n) {
  BBStats st; bbGetStats(st);
  if (st.watchOn) snprintf(out, n, L("ARMED:%us", "ДОЗОР:%uс"), (unsigned)st.intervalSec);
  else if (st.ramFrames) snprintf(out, n, L("%lu LOGS", "%lu ЗАП"), (unsigned long)st.ramFrames);
  else snprintf(out, n, L("STANDBY", "ОЖИДАНИЕ"));
}

static void watchEnter() {
  bbWatchTouch(millis());
  s_clearConfirm = false;
}

static void watchLeave() {
  if (bbWatchActive()) bbWatchSetArmed(false, millis());
  else bbFlush();
}

static void watchScreenInfo(int i, SubItem& it) {
  BBStats st; bbGetStats(st);
  if (i == 0) {
    it.name = L("Stealth Watch", "Тихий дозор");
    it.desc = L("Autonomous RF recorder", "автономная запись эфира");
    snprintf(it.value, sizeof it.value, "%s", st.watchOn ? L("ARMED", "АКТИВ") : L("IDLE", "ВЫКЛ"));
  } else if (i == 1) {
    it.name = L("Event Feed", "Журнал событий");
    it.desc = L("Trackers, bursts, IR/NFC", "трекеры, 433, ИК/NFC");
    snprintf(it.value, sizeof it.value, "%lu", (unsigned long)st.ramEvents);
  } else {
    it.name = L("Archive", "Память архива");
    it.desc = st.sdActive ? L("microSD daily archive", "архив microSD по дням")
                          : L("LittleFS ring buffer", "кольцо LittleFS (2 МБ)");
    if (st.fsUsedBytes >= 1048576ULL) {
      snprintf(it.value, sizeof it.value, "%lluM", (unsigned long long)(st.fsUsedBytes / 1048576ULL));
    } else {
      snprintf(it.value, sizeof it.value, "%luK", (unsigned long)(st.fsUsedBytes / 1024ULL));
    }
  }
}

static int  watchScreenNow() { return s_wScr; }
static void watchOpen(int i) { s_wScr = constrain(i, 0, W_SCR_NUM - 1); bbWatchTouch(millis()); s_clearConfirm = false; }
static void watchClose()     { if (bbWatchActive()) bbWatchSetArmed(false, millis()); }

static void watchClick() {
  uint32_t now = millis();
  bbWatchTouch(now);
  if (s_wScr == W_SCR_STATUS) {
    bbWatchSetArmed(!bbWatchActive(), now);
  } else if (s_wScr == W_SCR_ARCHIVE) {
    if (!s_clearConfirm) {
      s_clearConfirm = true;
      s_clearConfMs  = now;
    } else {
      bbClear();
      s_clearConfirm = false;
    }
  } else if (s_wScr == W_SCR_EVENTS) {
    s_evScroll = 0;
  }
}

static void watchRotate(int dir) {
  bbWatchTouch(millis());
  if (s_wScr == W_SCR_EVENTS) {
    BBStats st; bbGetStats(st);
    int maxSc = max(0, (int)st.ramEvents - 5);
    s_evScroll = constrain(s_evScroll + dir, 0, maxSc);
  } else if (s_wScr == W_SCR_ARCHIVE) {
    s_clearConfirm = false;
  }
}

static void watchTick(uint32_t now) {
  if (s_clearConfirm && msSince(now, s_clearConfMs) > 4000UL) s_clearConfirm = false;
}

static const char* evKindTag(uint8_t k) {
  switch (k) {
    case BBE_TRACKER:      return "TRK";
    case BBE_KNOWN_IN:     return "IN ";
    case BBE_KNOWN_OUT:    return "OUT";
    case BBE_NEAR_CONTACT: return "PROX";
    case BBE_SUB_BURST:    return "433";
    case BBE_IR_CMD:       return "IR ";
    case BBE_NFC_TAG:      return "NFC";
    case BBE_THREAT_PEAK:  return "PEAK";
    case BBE_WATCH_START:  return "ARM";
    case BBE_WATCH_STOP:   return "END";
    case BBE_INTEL_ALERT:  return "INT";
    default:               return "EVT";
  }
}

static void fmtEvTime(uint32_t ts, uint8_t flags, char* out, size_t n) {
  if (flags & BBF_TIME_OK) {
    uint32_t loc = (uint32_t)((int64_t)ts + astroTzOffset());
    snprintf(out, n, "%02lu:%02lu", (unsigned long)((loc / 3600) % 24), (unsigned long)((loc / 60) % 60));
  } else {
    snprintf(out, n, "+%02lu:%02lu", (unsigned long)((ts / 60) % 60), (unsigned long)(ts % 60));
  }
}

static void drawWatchStatus(uint32_t now) {
  BBStats st; bbGetStats(st);
  char right[24];
  snprintf(right, sizeof right, "%s %us", batUsb() ? "USB" : "BAT", (unsigned)st.intervalSec);
  uiHeader(L("BLACK BOX · WATCH", "ЧЁРНЫЙ ЯЩИК · ДОЗОР"), right, st.watchOn);

  uint16_t acc = C_ACC(), hot = C_HOT(), dim = UI_DIM(), line = UI_LINE();

  // Top status banner
  hudPanel(8, 24, 304, 32, 6, st.watchOn ? C_SELBG() : line, st.watchOn, C_BG());
  hudPanel(8, 24, 304, 32, 6, st.watchOn ? acc : line, false, C_BG());

  spr.setTextDatum(ML_DATUM);
  spr.setTextColor(st.watchOn ? C_SELFG() : UI_LABEL());
  txt(st.watchOn ? L("ARMED · STEALTH", "ДОЗОР · СТЕЛС") : L("STANDBY", "ОЖИДАНИЕ"), 18, 40, 2);

  char rstat[32];
  if (st.watchOn) {
    uint32_t el = (now - st.watchStartMs) / 1000UL;
    snprintf(rstat, sizeof rstat, "%02lu:%02lu:%02lu", (unsigned long)(el / 3600), (unsigned long)((el / 60) % 60), (unsigned long)(el % 60));
  } else {
    snprintf(rstat, sizeof rstat, "%luF / %luE", (unsigned long)st.ramFrames, (unsigned long)st.ramEvents);
  }
  spr.setTextDatum(MR_DATUM);
  spr.setTextColor(st.watchOn ? C_SELACC() : acc);
  txt(rstat, 302, 40, 2);

  // Active Place & Contextual Intel strip
  char pName[28], pFit[28], aTxt[44], aFit[44];
  intelActivePlaceName(pName, sizeof pName);
  IntelState ist = intelCurrentState();
  uint16_t pCol = ist == IS_ALERT ? C_ALERT() : (ist >= IS_WARN ? hot : acc);
  fitText(pName, pFit, sizeof pFit, 118, 1);
  spr.fillRect(8, 59, 4, 11, pCol);
  spr.setTextDatum(ML_DATUM);
  spr.setTextColor(pCol);
  txt(pFit, 16, 64, 1);

  uint8_t aSev = 0;
  if (intelTopAlertText(aTxt, sizeof aTxt, aSev)) {
    uint16_t aCol = aSev >= 2 ? C_ALERT() : hot;
    fitText(aTxt, aFit, sizeof aFit, 174, 1);
    spr.setTextDatum(MR_DATUM);
    spr.setTextColor(aCol);
    txt(aFit, 312, 64, 1);
  } else {
    spr.setTextDatum(MR_DATUM);
    spr.setTextColor(dim);
    txt(ist == IS_CALM ? L("AIR CALM", "ЭФИР СПОКОЕН") : L("ACTIVE", "АКТИВНО"), 312, 64, 1);
  }

  // 2h Activity sparkline
  int gx = 8, gy = 74, gw = 304, gh = 56;
  uiFrame(gx, gy, gw, gh, line);
  spr.setTextDatum(TL_DATUM);
  spr.setTextColor(dim);
  txt(L("ACTIVITY TIMELINE", "АКТИВНОСТЬ ЭФИРА"), gx + 6, gy + 4, 1);

  BBFrame buf[64];
  int n = bbCopyRecentFrames(buf, 64);
  if (n > 1) {
    int bx0 = gx + 6, bw = gw - 12, by0 = gy + 16, bh = gh - 22;
    int px = -1, py = -1;
    for (int i = 0; i < n; i++) {
      int x = bx0 + i * bw / (n - 1);
      int y = by0 + bh - (int)buf[i].threat * bh / 100;
      uint16_t col = buf[i].threat >= 70 ? C_ALERT() : (buf[i].threat >= 40 ? hot : acc);
      if (px >= 0) spr.drawLine(px, py, x, y, col);
      spr.drawFastVLine(x, y, by0 + bh - y, scale565(col, 25));
      px = x; py = y;
    }
    char lastInfo[28];
    snprintf(lastInfo, sizeof lastInfo, "BLE:%u  TH:%u%%", (unsigned)buf[n - 1].bleTotal, (unsigned)buf[n - 1].threat);
    spr.setTextDatum(TR_DATUM);
    spr.setTextColor(acc);
    txt(lastInfo, gx + gw - 6, gy + 4, 1);
  } else {
    spr.setTextDatum(MC_DATUM);
    spr.setTextColor(dim);
    txt(L("WAITING FOR FIRST SNAPSHOT...", "ОЖИДАНИЕ ПЕРВОГО СРЕЗА..."), gx + gw / 2, gy + gh / 2 + 4, 1);
  }

  // Storage usage bar (microSD or LittleFS)
  int pct = st.fsCapBytes ? (int)min((uint64_t)100, st.fsUsedBytes * 100ULL / st.fsCapBytes) : 0;
  spr.drawRect(8, 134, 210, 8, line);
  if (pct > 0) spr.fillRect(10, 136, max(2, 206 * pct / 100), 4, acc);
  char fbuf[48];
  if (st.fsCapBytes >= 10ULL * 1048576ULL) {
    unsigned long usedM = (unsigned long)(st.fsUsedBytes / 1048576ULL);
    unsigned long capM  = (unsigned long)(st.fsCapBytes / 1048576ULL);
    snprintf(fbuf, sizeof fbuf, "SD %luM/%luM", usedM, capM);
  } else {
    unsigned long usedK = (unsigned long)(st.fsUsedBytes / 1024ULL);
    unsigned long capK  = (unsigned long)(st.fsCapBytes / 1024ULL);
    snprintf(fbuf, sizeof fbuf, "%luK/%luK", usedK, capK);
  }
  spr.setTextDatum(MR_DATUM);
  spr.setTextColor(dim);
  txt(fbuf, 312, 138, 1);

  uiFooter(st.watchOn ? L("CLICK: STOP WATCH", "НАЖАТЬ: СТОП") : L("CLICK: ARM WATCH", "НАЖАТЬ: СТАРТ ДОЗОРА"),
           L("BACK: MENU", "НАЗАД: МЕНЮ"));
}

static void drawWatchEvents() {
  BBStats st; bbGetStats(st);
  char r[20];
  snprintf(r, sizeof r, "%lu", (unsigned long)st.ramEvents);
  uiHeader(L("BLACK BOX · EVENTS", "ЧЁРНЫЙ ЯЩИК · СОБЫТИЯ"), r, false);

  if (st.ramEvents == 0) {
    uiEmpty(L("NO EVENTS YET", "СОБЫТИЙ ПОКА НЕТ"), L("Arm Watch or browse sections", "Включи Дозор или разделы"));
    uiFooter(L("BACK: MENU", "НАЗАД: МЕНЮ"));
    return;
  }

  BBEvent evs[32];
  int total = bbCopyRecentEvents(evs, 32);
  int start = constrain(s_evScroll, 0, max(0, total - 1));
  int y = 26;
  for (int i = start; i < total && y < 146; i++) {
    const BBEvent& e = evs[i];
    uint16_t col = e.sev >= 2 ? C_ALERT() : (e.sev == 1 ? C_HOT() : C_ACC());
    char tb[10], fit[32];
    fmtEvTime(e.ts, e.flags, tb, sizeof tb);

    spr.setTextDatum(TL_DATUM);
    spr.setTextColor(UI_DIM());
    txt(tb, 8, y + 3, 1);

    spr.fillRect(46, y + 2, 30, 13, scale565(col, 25));
    spr.setTextDatum(MC_DATUM);
    spr.setTextColor(col);
    txt(evKindTag(e.kind), 61, y + 8, 1);

    fitText(e.label[0] ? e.label : "-", fit, sizeof fit, 195, 1);
    spr.setTextDatum(TL_DATUM);
    spr.setTextColor(UI_LABEL());
    txt(fit, 82, y + 3, 1);

    if (e.rssi > -127) {
      char rb[12];
      snprintf(rb, sizeof rb, "%d", (int)e.rssi);
      spr.setTextDatum(TR_DATUM);
      spr.setTextColor(col);
      txt(rb, 312, y + 3, 1);
    }
    spr.drawFastHLine(8, y + 20, 304, UI_LINE());
    y += 23;
  }

  uiFooter(L("WHEEL: SCROLL", "КОЛЕСО: ЛИСТАТЬ"), L("CLICK: TOP", "НАЖАТЬ: ВВЕРХ"));
}

static void drawWatchArchive() {
  BBStats st; bbGetStats(st);
  uiHeader(L("BLACK BOX · ARCHIVE", "ЧЁРНЫЙ ЯЩИК · АРХИВ"),
           !st.fsOk ? "NO FS" : (st.sdActive ? "microSD" : "LittleFS"), !st.fsOk);

  char v1[24], v2[24], v3[24], v4[24];
  snprintf(v1, sizeof v1, "%lu", (unsigned long)st.ramFrames);
  snprintf(v2, sizeof v2, "%lu", (unsigned long)st.ramEvents);
  if (st.fsUsedBytes >= 10ULL * 1048576ULL) {
    snprintf(v3, sizeof v3, "%llu MB", (unsigned long long)(st.fsUsedBytes / 1048576ULL));
  } else {
    snprintf(v3, sizeof v3, "%lu KB", (unsigned long)(st.fsUsedBytes / 1024ULL));
  }
  snprintf(v4, sizeof v4, "%lu", (unsigned long)(st.dirtyFrames + st.dirtyEvents));

  uiReadout(12,  28, L("FRAMES", "СРЕЗЫ"),     v1, C_ACC(), 3);
  uiReadout(166, 28, L("EVENTS", "СОБЫТИЯ"),   v2, C_HOT(), 3);
  uiReadout(12,  82, st.sdActive ? L("SD USED", "microSD") : L("FLASH USED", "ФЛЕШ"), v3, UI_LABEL(), 2);
  uiReadout(166, 82, L("PENDING", "В БУФЕРЕ"), v4, UI_DIM(), 2);

  if (s_clearConfirm) {
    hudPanel(8, 122, 304, 24, 5, C_ALERT(), true, C_BG());
    spr.setTextDatum(MC_DATUM);
    spr.setTextColor(TFT_WHITE);
    txt(L("CLICK AGAIN TO WIPE ARCHIVE", "НАЖМИ ЕЩЁ РАЗ ДЛЯ ОЧИСТКИ"), 160, 134, 1);
  }

  uiFooter(s_clearConfirm ? L("CLICK: CONFIRM WIPE", "НАЖАТЬ: СТЕРЕТЬ") : L("CLICK: CLEAR ARCHIVE", "НАЖАТЬ: ОЧИСТИТЬ"),
           L("BACK: MENU", "НАЗАД: МЕНЮ"));
}

static void watchDraw(uint32_t now) {
  spr.fillSprite(C_BG());
  if (s_wScr == W_SCR_STATUS)       drawWatchStatus(now);
  else if (s_wScr == W_SCR_EVENTS)  drawWatchEvents();
  else                              drawWatchArchive();
  present();
}

const Section watchSection = {
  LP("WATCH", "ДОЗОР"), 255, 165, 50, iconWatch, watchSubtitle,
  watchEnter, watchLeave,
  W_SCR_NUM, watchScreenInfo, watchScreenNow, watchOpen, watchClose,
  watchClick, watchRotate, nullptr, watchTick, watchDraw,
};
