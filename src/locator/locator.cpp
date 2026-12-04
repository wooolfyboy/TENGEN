// ============================================================
//  locator.cpp — Swarm / Stereo Room Radar UI Section
//  Delegates TGN2 encrypted mesh + legacy TGN1 + 2D/3D LM solver
//  to src/swarm/swarm.cpp and renders the 320x170 TFT radar.
// ============================================================
#include "locator/locator.h"
#include "swarm/swarm.h"
#include "ble/devtypes.h"
#include "core/lang.h"
#include "core/theme.h"
#include "core/display.h"
#include "core/ui.h"
#include "core/timeutil.h"
#include <math.h>

void locBegin()     { swarmBegin(); }
bool locActive()    { return swarmActive(); }
bool locWebUse()    { swarmStart(); return swarmActive(); }
void locWebStop()   { swarmStop(); }
void locTick(uint32_t now) { swarmTick(now); }
void locJson(String& out)  { swarmLocJson(out); }
bool locCalibrate(String& out, uint32_t targetId) { return swarmCalibrate(out, targetId); }
void locSetBase(float meters) { swarmSetBase(meters); }
float locGetBase()  { return swarmGetBase(); }
int   locGetOffset(){ return swarmGetOffset(); }

static void iconLocator(int x, int y, uint16_t c, uint16_t bg) {
  (void)bg;
  spr.fillCircle(x - 10, y + 6, 3, c);
  spr.fillCircle(x + 10, y + 6, 3, c);
  spr.drawCircle(x - 10, y + 6, 12, c);
  spr.drawCircle(x + 10, y + 6, 12, c);
  spr.fillCircle(x, y - 3, 3, C_ALERT());
}

static void locSubtitle(char* out, size_t n) {
  uint32_t now = millis();
  int online = swarmOnlineCount(now);
  uint16_t matched = swarmMatchedCount();
  if (swarmActive() && online >= 2) snprintf(out, n, L("%d nodes · %u lock", "%d узл · %u пел"), online, (unsigned)matched);
  else if (swarmActive())           snprintf(out, n, "%s", L("wait swarm", "жду узлы"));
  else                              snprintf(out, n, "%s", L("swarm radar", "роевой радар"));
}

static void locEnter() { swarmStart(); }
static void locLeave() { swarmStop(); }
static void locClick() { String dummy; swarmCalibrate(dummy); }
static void locRotate(int dir) { swarmSetBase(swarmGetBase() + dir * 0.5f); }

static void locDraw(uint32_t now) {
  g_fastFrame = true;
  uint16_t bg = C_BG(), acc = C_ACC(), hot = C_HOT(), dim = UI_DIM(), line = UI_LINE(), al = C_ALERT();
  spr.fillSprite(bg);

  SwarmNodeView nodes[SWARM_MAX_NODES];
  int nNodes = swarmGetNodeViews(nodes, SWARM_MAX_NODES, now);
  int online = swarmOnlineCount(now);
  bool anyRemote = online >= 2;
  float baseM = swarmGetBase();
  uint32_t pairRem = swarmPairRemSec(now);

  char title[24], right[44];
  if (online > 2) snprintf(title, sizeof(title), L("SWARM %dX", "РОЙ %dX"), online);
  else            snprintf(title, sizeof(title), "%s", L("LOCATOR 2X", "ЛОКАТОР 2X"));

  if (pairRem > 0) {
    snprintf(right, sizeof(right), L("PAIR %us · %.1fM", "ПОИСК %uс · %.1fМ"), (unsigned)pairRem, baseM);
  } else if (anyRemote) {
    int w5 = swarmWifi5gCount(now);
    if (w5 > 0) snprintf(right, sizeof(right), L("%d NODES · 5G:%d", "%d УЗЛ · 5G:%d"), online, w5);
    else        snprintf(right, sizeof(right), L("EAR#2 %u%% · %.1fM", "УХО#2 %u%% · %.1fМ"), (unsigned)nodes[1].batPct, baseM);
  } else {
    snprintf(right, sizeof(right), L("WAIT EAR#2 · %.1fM", "ЖДУ УХО#2 · %.1fМ"), baseM);
  }
  uiHeader(title, right, !anyRemote);

  const int mapL = 12, mapR = 308, mapT = 26, mapB = 146;
  const int cx = 160, yBase = 136;
  const float D = max(1.0f, baseM);
  const float scale = min(190.0f / D, 96.0f / (D * 1.15f));

  auto toPx = [&](float rx, float rz, int& sx, int& sy) {
    sx = constrain(cx + (int)roundf(rx * scale), mapL + 6, mapR - 6);
    sy = constrain(yBase - (int)roundf(rz * scale), mapT + 6, mapB - 8);
  };

  int x0, y0, x1, y1;
  toPx(nodes[0].x, nodes[0].z, x0, y0);
  toPx(nodes[1].x, nodes[1].z, x1, y1);

  for (int m = 1; m <= 3; m++) {
    int rPx = (int)roundf((D * 0.45f * m) * scale);
    spr.drawCircle(x0, y0, rPx, line);
    if (nodes[1].online) spr.drawCircle(x1, y1, rPx, line);
  }
  spr.drawFastHLine(mapL, yBase, mapR - mapL, line);
  for (int i = 1; i < nNodes; i++) {
    if (!nodes[i].online) continue;
    int nx, ny;
    toPx(nodes[i].x, nodes[i].z, nx, ny);
    spr.drawLine(x0, y0, nx, ny, i == 1 ? acc : line);
  }
  if (nodes[1].online) {
    float p = fmodf(now / 700.0f, 1.0f);
    int px = x1 - (int)roundf((x1 - x0) * p);
    int py = y1 - (int)roundf((y1 - y0) * p);
    spr.fillCircle(px, py, 2, hot);
  }

  static SwarmTargetDraw targets[16];
  int shown = swarmGetTargets(targets, 16);
  for (int i = shown - 1; i >= 0; i--) {
    const SwarmTargetDraw& d = targets[i];
    int sx, sy;
    toPx(d.x, d.z, sx, sy);
    bool multi = d.nodeCount >= 2;
    uint16_t col = (d.rawType == T_TRACKER) ? al : (multi ? hot : ((d.nodeMask & 1) ? acc : dim));
    if (multi && i < 4) {
      for (int u = 0; u < nNodes; u++) {
        if ((d.nodeMask & (1u << u)) && nodes[u].online) {
          int nx, ny;
          toPx(nodes[u].x, nodes[u].z, nx, ny);
          spr.drawLine(nx, ny, sx, sy, line);
        }
      }
      int er = constrain((int)roundf(d.err * scale * 0.45f), 5, 22);
      spr.drawCircle(sx, sy, er, acc);
    }
    spr.fillCircle(sx, sy, multi ? 3 : 2, col);
    if (i < 5) {
      const char* lbl = d.label[0] ? d.label : (d.name[0] ? d.name : d.type);
      char shortLbl[14];
      fitText(lbl, shortLbl, sizeof(shortLbl), 62, 1);
      spr.setTextDatum(TC_DATUM);
      spr.setTextColor(col);
      txt(shortLbl, sx, max(mapT + 1, sy - 11), 1);
    }
  }

  for (int i = 0; i < nNodes; i++) {
    if (i > 1 && !nodes[i].paired && !nodes[i].online) continue;
    int nx, ny;
    toPx(nodes[i].x, nodes[i].z, nx, ny);
    uint16_t nc = (i == 0) ? acc : (nodes[i].online ? al : dim);
    spr.fillRect(nx - 4, ny - 4, 9, 9, nc);
    char tag[6];
    snprintf(tag, sizeof(tag), "#%d", i + 1);
    spr.setTextDatum(TC_DATUM);
    spr.setTextColor(nc);
    txt(tag, nx, min(mapB - 2, ny + 6), 1);
  }

  const char* toast = swarmCalToast(now);
  if (toast) {
    hudPanel(50, 64, 220, 26, 6, acc, true, bg);
    spr.setTextDatum(MC_DATUM); spr.setTextColor(hot);
    txt(toast, 160, 77, 2);
  }

  char footR[36];
  snprintf(footR, sizeof(footR), L("LOCK:%u/%d · n=%.2f", "ПЕЛ:%u/%d · n=%.2f"),
           (unsigned)swarmMatchedCount(), swarmTotalTargets(), swarmGetPathLossN());
  uiFooter(L("WHEEL: BASE · CLICK: CAL", "КОЛЕСО: БАЗА · НАЖАТЬ: КАЛИБР"), footR);
  present();
}

const Section locatorSection = {
  LP("Locator", "Локатор"), 62, 230, 255, iconLocator, locSubtitle,
  locEnter, locLeave,
  0, nullptr, nullptr, nullptr, nullptr,
  locClick, locRotate, nullptr, locTick, locDraw,
};
