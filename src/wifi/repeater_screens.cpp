// ============================================================
//  repeater_screens.cpp — HUD screens for Wi-Fi Repeater / NAT Router:
//    - Status & Control (live RSSI dBm + sparkline, clients, IPs, NAT/DNS)
//    - Scan Wi-Fi (2.4 GHz network picker)
//    - AP Settings (AP SSID/Pass, Router SSID/Pass, Apply)
//    - Rotary On-Screen Keyboard (for SSID & password entry)
// ============================================================
#include <esp_wifi.h>
#include <esp_heap_caps.h>
#include <string.h>
#include "wifi/repeater_model.h"
#include "core/lang.h"
#include "core/timeutil.h"
#include "core/display.h"
#include "core/theme.h"
#include "core/ui.h"

static char repSecGlyph(uint8_t e) {
  switch (e) {
    case WIFI_AUTH_OPEN:            return 'O';
    case WIFI_AUTH_WEP:             return '!';
    case WIFI_AUTH_WPA_PSK:         return '1';
    case WIFI_AUTH_WPA2_PSK:
    case WIFI_AUTH_WPA_WPA2_PSK:    return '2';
    case WIFI_AUTH_WPA3_PSK:
    case WIFI_AUTH_WPA2_WPA3_PSK:
    case WIFI_AUTH_OWE:             return '3';
    case WIFI_AUTH_WPA2_ENTERPRISE: return 'E';
    default:                        return '?';
  }
}

// ============================================================
//  1. STATUS / NAT CONTROL SCREEN
// ============================================================
void drawRepStatus(uint32_t now) {
  // While relaying, throttle status screen redraws to ~2 Hz (or immediate on state/input change)
  // to avoid unnecessary 15 FPS SPI/CPU load during NAT forwarding.
  static uint32_t lastDrawMs = 0;
  if (g_rep.running && !g_repDirty && msSince(now, lastDrawMs) < 500) return;
  lastDrawMs = now;
  g_repDirty = false;

  int W = spr.width();
  char buf[48], tmp[36];
  spr.fillSprite(C_BG());

  // Header status badge
  bool alert = false;
  if (g_rep.state == REP_ONLINE) {
    snprintf(buf, sizeof(buf), "ONLINE · CH%u", g_rep.channel);
  } else if (g_rep.state == REP_CONNECTING) {
    strlcpy(buf, L("CONNECTING...", "ПОДКЛЮЧЕНИЕ..."), sizeof(buf));
  } else if (g_rep.state == REP_RECONNECTING) {
    snprintf(buf, sizeof(buf), L("RETRY #%lu", "ПОВТОР #%lu"), (unsigned long)(g_rep.reconnects + 1));
    alert = true;
  } else if (g_rep.state == REP_ERROR) {
    strlcpy(buf, L("ERROR", "ОШИБКА"), sizeof(buf));
    alert = true;
  } else {
    strlcpy(buf, L("STOPPED", "ОСТАНОВЛЕН"), sizeof(buf));
  }
  uiHeader(L("Wi-Fi Repeater", "Wi-Fi Репитер"), buf, alert);

  // Top-left: live RSSI readout in dBm + signal bars
  spr.setTextDatum(TL_DATUM);
  spr.setTextColor(UI_LABEL());
  txt(L("UPLINK RSSI", "СИГНАЛ РОУТЕРА"), UI_M, 25, 1);

  if (g_rep.state == REP_ONLINE && g_rep.rssi > -127) {
    uint16_t rc = heat(g_rep.rssi);
    snprintf(buf, sizeof(buf), "%d", (int)g_rep.rssi);
    spr.setTextColor(rc);
    txt(buf, UI_M, 37, 4);
    int nw = txtW(buf, 4);
    spr.setTextColor(UI_DIM());
    txt("dBm", UI_M + nw + 4, 49, 1);
    drawBars(UI_M + nw + 30, 44, g_rep.rssi, rc);
  } else {
    spr.setTextColor(UI_DIM());
    txt("--", UI_M, 37, 4);
    txt("dBm", UI_M + 34, 49, 1);
  }

  // Status / throughput line under RSSI
  if (g_rep.state == REP_ONLINE) {
    snprintf(buf, sizeof(buf), "D:%.1f U:%.1f Mb/s", g_rep.dlMbps, g_rep.ulMbps);
    spr.setTextColor((g_rep.dlMbps > 0.05f || g_rep.ulMbps > 0.05f) ? C_ACC() : UI_LABEL());
    txt(buf, UI_M, 64, 1);
  } else {
    const char* stLine = g_rep.statusMsg[0] ? g_rep.statusMsg
                       : (g_repCfg.staSsid[0] ? L("Ready to start", "Готов к запуску")
                                              : L("No network selected", "Сеть не выбрана"));
    fitText(stLine, tmp, sizeof(tmp), 126, 1);
    spr.setTextColor(alert ? C_ALERT() : (g_rep.naptOn ? C_ACC() : UI_DIM()));
    txt(tmp, UI_M, 64, 1);
  }

  // Top-right: 60-sample RSSI sparkline + free internal RAM & PS mode diagnostic
  int gx = 140, gy = 25, gw = W - UI_M - gx, gh = 36;
  uiFrame(gx, gy, gw, gh, UI_LINE());
  if (g_rep.sparkN > 1) {
    drawSpark(gx + 3, gy + 3, gw - 6, gh - 6, g_rep.spark, g_rep.sparkN, REP_SPARK_N, C_ACC());
  } else {
    spr.setTextDatum(MC_DATUM);
    spr.setTextColor(UI_DIM());
    txt(g_rep.running ? L("WAITING SIGNAL", "ЖДУ СИГНАЛ") : "2.4 GHZ · NAPT", gx + gw / 2, gy + gh / 2, 1);
  }
  uint16_t freeKb = g_rep.running ? g_rep.freeRamKb
                                  : (uint16_t)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024);
  snprintf(buf, sizeof(buf), "RAM:%uK  %s", freeKb, g_rep.running ? (g_rep.psNone ? "PS:NONE" : "PS:MODEM") : "PS:OFF");
  spr.setTextDatum(TL_DATUM);
  spr.setTextColor(g_rep.running && !g_rep.psNone ? C_ALERT() : UI_DIM());
  txt(buf, gx, 64, 1);

  // Divider
  spr.drawFastHLine(UI_M, 77, W - 2 * UI_M, UI_LINE());

  // Middle telemetry grid (2 columns x 2 rows)
  int col1 = UI_M, col2 = 172;
  int r1 = 82, r2 = 117;

  // Row 1 Col 1: Upstream STA SSID + IP
  spr.setTextDatum(TL_DATUM);
  spr.setTextColor(UI_LABEL());
  txt(L("ROUTER (STA)", "РОУТЕР (STA)"), col1, r1, 1);
  fitText(g_repCfg.staSsid[0] ? g_repCfg.staSsid : L("(not set)", "(не задан)"), tmp, sizeof(tmp), 156, 2);
  spr.setTextColor(g_repCfg.staSsid[0] ? C_HOT() : UI_DIM());
  txt(tmp, col1, r1 + 10, 2);
  spr.setTextColor(g_rep.staIp[0] ? C_ACC() : UI_DIM());
  txt(g_rep.staIp[0] ? g_rep.staIp : "IP: --", col1, r1 + 23, 1);

  // Row 1 Col 2: Connected Clients + NAT state
  spr.setTextColor(UI_LABEL());
  txt(L("CLIENTS / NAT", "КЛИЕНТЫ / NAT"), col2, r1, 1);
  snprintf(buf, sizeof(buf), "%u", g_rep.clients);
  spr.setTextColor(g_rep.clients > 0 ? C_ACC() : C_HOT());
  txt(buf, col2, r1 + 10, 2);
  int cw = txtW(buf, 2);
  spr.setTextColor(UI_DIM());
  txt(L("conn", "подкл"), col2 + cw + 5, r1 + 12, 1);
  spr.setTextColor(g_rep.naptOn ? C_ACC() : (g_rep.running ? C_ALERT() : UI_DIM()));
  txt(g_rep.naptOn ? "NAT: ON" : "NAT: OFF", col2 + 78, r1 + 12, 1);
  snprintf(buf, sizeof(buf), "DNS: %s", g_rep.dnsIp[0] ? g_rep.dnsIp : "--");
  spr.setTextColor(UI_DIM());
  txt(buf, col2, r1 + 23, 1);

  // Row 2 Col 1: AP SSID + AP IP
  spr.setTextColor(UI_LABEL());
  txt(L("ACCESS POINT (AP)", "ТОЧКА ДОСТУПА (AP)"), col1, r2, 1);
  fitText(g_repCfg.apSsid, tmp, sizeof(tmp), 156, 2);
  spr.setTextColor(C_HOT());
  txt(tmp, col1, r2 + 10, 2);
  snprintf(buf, sizeof(buf), "%s  %s", g_rep.apIp[0] ? g_rep.apIp : "192.168.24.1",
           strlen(g_repCfg.apPass) >= 8 ? "WPA2" : L("OPEN", "ОТКР"));
  spr.setTextColor(g_rep.apUp ? C_ACC() : UI_DIM());
  txt(buf, col1, r2 + 23, 1);

  // Row 2 Col 2: Channel & Control pill
  spr.setTextColor(UI_LABEL());
  txt(L("CONTROL", "УПРАВЛЕНИЕ"), col2, r2, 1);
  uint16_t btnCol = g_rep.running ? C_ALERT() : C_ACC();
  hudPanel(col2, r2 + 11, W - UI_M - col2, 22, 6, btnCol, false, C_BG());
  spr.setTextDatum(MC_DATUM);
  spr.setTextColor(btnCol);
  const char* act = g_rep.running
                      ? L("CLICK: STOP", "НАЖАТЬ: СТОП")
                      : (g_repCfg.staSsid[0] ? L("CLICK: START", "НАЖАТЬ: СТАРТ")
                                             : L("CLICK: SCAN", "НАЖАТЬ: ПОИСК"));
  txt(act, col2 + (W - UI_M - col2) / 2, r2 + 22, 1);

  uiFooter(g_rep.running ? L("click: stop repeater", "нажать: остановить")
                         : L("click: start repeater", "нажать: запустить"),
           L("side: back", "кнопка: назад"));
  present();
}

// ============================================================
//  2. SCAN WI-FI NETWORKS SCREEN
// ============================================================
void drawRepScan(uint32_t now) {
  (void)now;
  int W = spr.width();
  char buf[48];
  spr.fillSprite(C_BG());

  if (g_repScanPrompt) {
    uiHeader(L("Scan Wi-Fi", "Поиск сетей"), L("ACTIVE", "АКТИВЕН"), true);
    uiEmpty(L("repeater is running", "репитер работает"),
            L("click: stop NAT & scan 2.4 GHz", "нажать: стоп NAT и поиск 2,4 ГГц"));
    uiFooter(L("click: stop & scan", "нажать: стоп и поиск"), L("side: back", "кнопка: назад"));
    present();
    return;
  }

  if (g_repScanning) {
    uiHeader(L("Scan Wi-Fi", "Поиск сетей"), L("SCANNING...", "ПОИСК..."));
    if ((millis() / 300) % 2) spr.fillRect(W - UI_M - 3, 18, 3, 3, C_ACC());
    uiEmpty(L("scanning 2.4 GHz", "поиск 2,4 ГГц"),
            L("listening for nearby routers...", "ищу доступные роутеры..."));
    uiFooter("", L("side: back", "кнопка: назад"));
    present();
    return;
  }

  snprintf(buf, sizeof(buf), L("%d found", "найдено: %d"), g_repScanN);
  uiHeader(L("Scan Wi-Fi", "Поиск сетей"), buf);

  if (g_repScanN == 0) {
    uiEmpty(L("no networks", "сетей нет"), L("click to scan again", "нажмите для повтора"));
    uiFooter(L("click: rescan", "нажать: повтор"), L("side: back", "кнопка: назад"));
    present();
    return;
  }

  int total = g_repScanN + 1;  // extra row at end: [Rescan]
  for (int i = 0; i < LIST_ROWS; i++) {
    int idx = g_repScanTop + i;
    if (idx >= total) break;
    int y = LIST_Y0 + i * LIST_ROWH;
    int cy = y + LIST_ROWH / 2 - 1;
    if (idx == g_repScanSel) uiRowHighlight(y, LIST_ROWH - 1);

    if (idx == g_repScanN) {
      spr.setTextDatum(ML_DATUM);
      spr.setTextColor(C_ACC());
      txt(L("[ RESCAN 2.4 GHZ ]", "[ ОБНОВИТЬ СПИСОК ]"), UI_M + 10, cy, 2);
      continue;
    }

    const RepScanNet& n = g_repScan[idx];
    bool open = (n.enc == WIFI_AUTH_OPEN);
    bool cur  = (strcmp(n.ssid, g_repCfg.staSsid) == 0);
    drawGlyph(UI_M + 8, cy, repSecGlyph(n.enc), open ? C_ALERT() : UI_LABEL(), open);

    fitText(n.ssid, buf, sizeof(buf), 156, 2);
    spr.setTextDatum(ML_DATUM);
    spr.setTextColor(cur ? C_ACC() : C_HOT());
    txt(buf, UI_M + 18, cy, 2);

    snprintf(buf, sizeof(buf), "CH%u", n.ch);
    spr.setTextColor(UI_DIM());
    txt(buf, 186, cy, 1);

    if (cur) {
      spr.setTextColor(C_ACC());
      txt("*", 218, cy, 2);
    }

    spr.setTextDatum(MR_DATUM);
    spr.setTextColor(heat(n.rssi));
    txtNum(n.rssi, 268, cy, 2);
    drawBars(276, cy - 7, n.rssi, heat(n.rssi));
  }

  if (total > LIST_ROWS) {
    int trackH = LIST_ROWS * LIST_ROWH;
    int barH = max(8, trackH * LIST_ROWS / total);
    int barY = LIST_Y0 + (trackH - barH) * g_repScanTop / (total - LIST_ROWS);
    spr.fillRect(W - UI_M + 2, LIST_Y0, 2, trackH, UI_LINE());
    spr.fillRect(W - UI_M + 2, barY, 2, barH, C_ACC());
  }

  uiFooter(L("wheel: pick · click: connect", "колесо: выбор · нажать: вход"),
           L("side: back", "кнопка: назад"));
  present();
}

// ============================================================
//  3. AP & ROUTER SETTINGS SCREEN
// ============================================================
void drawRepApCfg(uint32_t now) {
  (void)now;
  int W = spr.width();
  char val[40];
  spr.fillSprite(C_BG());
  uiHeader(L("AP Settings", "Настройки AP"), "NVS");

  const char* labels[5] = {
    L("AP SSID", "Имя точки AP"),
    L("AP Password", "Пароль AP"),
    L("Router SSID", "Имя роутера"),
    L("Router Pass", "Пароль роутера"),
    L("Apply & Restart", "Применить и старт")
  };

  const int rowH = 23;
  const int y0 = 28;
  for (int i = 0; i < 5; i++) {
    int y = y0 + i * rowH;
    int cy = y + rowH / 2 - 1;
    if (i == g_repCfgSel) uiRowHighlight(y, rowH - 2);

    spr.setTextDatum(ML_DATUM);
    spr.setTextColor(i == 4 ? C_ACC() : UI_LABEL());
    txt(labels[i], UI_M + 8, cy, 2);

    val[0] = 0;
    if (i == 0) {
      fitText(g_repCfg.apSsid, val, sizeof(val), 150, 2);
    } else if (i == 1) {
      if (strlen(g_repCfg.apPass) >= 8) fitText(g_repCfg.apPass, val, sizeof(val), 150, 2);
      else strlcpy(val, L("(open)", "(открытая)"), sizeof(val));
    } else if (i == 2) {
      fitText(g_repCfg.staSsid[0] ? g_repCfg.staSsid : L("(not set)", "(не задан)"), val, sizeof(val), 150, 2);
    } else if (i == 3) {
      int n = (int)strlen(g_repCfg.staPass);
      if (n == 0) strlcpy(val, L("(open)", "(нет)"), sizeof(val));
      else {
        int dots = min(n, 10);
        for (int k = 0; k < dots; k++) val[k] = '*';
        val[dots] = 0;
      }
    } else {
      strlcpy(val, g_rep.running ? L("RESTART", "ПЕРЕЗАПУСК") : L("START", "ЗАПУСК"), sizeof(val));
    }

    spr.setTextDatum(MR_DATUM);
    spr.setTextColor(i == 4 ? C_ACC() : C_HOT());
    txt(val, W - UI_M - 8, cy, 2);
  }

  uiFooter(L("wheel: pick · click: edit", "колесо: выбор · нажать: ред."),
           L("side: back", "кнопка: назад"));
  present();
}

// ============================================================
//  4. ON-SCREEN ROTARY KEYBOARD EDITOR
// ============================================================
void drawRepEditor(uint32_t now) {
  int W = spr.width();
  char buf[40];
  spr.fillSprite(C_BG());

  snprintf(buf, sizeof(buf), "%d/%d", (int)strlen(g_repEd.buf), g_repEd.maxLen);
  uiHeader(g_repEd.title, buf, g_repEd.err[0] != 0);

  // Input text box
  int bx = UI_M, by = 22, bw = W - 2 * UI_M, bh = 20;
  hudPanel(bx, by, bw, bh, 5, g_repEd.err[0] ? C_ALERT() : C_ACC(), false, C_BG());

  // Tail-scroll text if longer than box width
  const char* shown = g_repEd.buf;
  int len = (int)strlen(shown);
  while (len > 0 && txtW(shown, 2) > bw - 22) {
    shown++;
    len--;
  }
  char line[72];
  bool blink = ((now / 400) % 2) == 0;
  snprintf(line, sizeof(line), "%s%s", shown, blink ? "_" : "");
  spr.setTextDatum(ML_DATUM);
  spr.setTextColor(C_HOT());
  txt(line, bx + 8, by + bh / 2, 2);

  // Action bar (indices 0..3): [OK] [DEL] [a-z/A-Z/!@#] [CLR]
  static const char* const CS_LBL[CS_NUM] = { "a-z", "A-Z", "!@#" };
  const char* acts[4] = { "OK", "DEL", CS_LBL[(uint8_t)g_repEd.cs % CS_NUM], "CLR" };
  int aw = (bw - 12) / 4;
  int ay = 45, ah = 16;
  for (int i = 0; i < 4; i++) {
    int ax = bx + i * (aw + 4);
    bool sel = (g_repEd.cursor == i);
    uint16_t border = (i == 0) ? C_ACC() : (i == 3 ? C_ALERT() : UI_LINE());
    if (sel) {
      spr.fillRoundRect(ax, ay, aw, ah, 3, C_SELBG());
      spr.drawRoundRect(ax, ay, aw, ah, 3, C_ACC());
    } else {
      spr.drawRoundRect(ax, ay, aw, ah, 3, border);
    }
    spr.setTextDatum(MC_DATUM);
    spr.setTextColor(sel ? C_SELFG() : (i == 0 ? C_ACC() : C_HOT()));
    txt(acts[i], ax + aw / 2, ay + ah / 2, 1);
  }

  // Character grid (indices 4.., 4 rows x 10 cols: row 0 = digits 1..0)
  const char* chars = repCharsetStr(g_repEd.cs);
  int nChars = (int)strlen(chars);
  const int cols = 10;
  const int cw = 28, ch = 20, gap = 2;
  int gx0 = UI_M + (bw - (cols * cw + (cols - 1) * gap)) / 2;
  int gy0 = 65;

  for (int i = 0; i < nChars; i++) {
    int col = i % cols;
    int row = i / cols;
    int kx = gx0 + col * (cw + gap);
    int ky = gy0 + row * (ch + gap);
    bool sel = (g_repEd.cursor == i + 4);
    if (sel) {
      spr.fillRoundRect(kx, ky, cw, ch, 3, C_SELBG());
      spr.drawRoundRect(kx, ky, cw, ch, 3, C_ACC());
    } else {
      spr.drawRoundRect(kx, ky, cw, ch, 3, row == 0 ? scale565(C_ACC(), 45) : UI_LINE());
    }
    char cstr[4];
    if (chars[i] == ' ') strlcpy(cstr, "SP", sizeof(cstr));
    else { cstr[0] = chars[i]; cstr[1] = 0; }
    spr.setTextDatum(MC_DATUM);
    spr.setTextColor(sel ? C_SELFG() : (row == 0 ? C_ACC() : C_HOT()));
    txt(cstr, kx + cw / 2, ky + ch / 2, chars[i] == ' ' ? 1 : 2);
  }

  if (g_repEd.err[0]) {
    spr.fillRect(bx + 2, by + 2, bw - 4, bh - 4, C_BG());
    spr.setTextDatum(MC_DATUM);
    spr.setTextColor(C_ALERT());
    txt(g_repEd.err, W / 2, by + bh / 2, 1);
  }

  uiFooter(L("wheel: key · click: select", "колесо: симв. · нажать: ввод"),
           L("side: cancel", "кнопка: отмена"));
  present();
}
