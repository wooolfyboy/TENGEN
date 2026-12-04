// ============================================================
//  web_sse.cpp — Port 80 WebSocket binary stream (/ws) + USB-CDC link
//  (auto-detects binary COBS+CBOR frames vs legacy "@..." ASCII lines).
// ============================================================
#include <WiFi.h>
#include <WebServer.h>
#include <lwip/sockets.h>
#include <mbedtls/base64.h>
#include <mbedtls/sha1.h>
#include <errno.h>
#include <strings.h>
#include "web/web.h"
#include "web/web_internal.h"
#include "core/jsonutil.h"
#include "core/timeutil.h"
#include "core/perf.h"
#include "core/board.h"
#include "core/lang.h"
#include "core/settings.h"
#include "core/version.h"
#include "core/crumb.h"
#include "core/battery.h"
#include "core/menu.h"
#include "core/power.h"
#include "core/psram.h"
#include "ble/ble.h"
#include "wifi/wifi.h"
#include "subghz/subghz.h"
#include "subghz/sensors.h"
#include "audio/audio.h"
#include "pc/pc.h"
#include "gallery/astro.h"
#include "gallery/sat.h"
#include "gallery/weather.h"
#include "probe/ir.h"
#include "probe/nfc.h"
#include "locator/locator.h"
#include "link/frame.h"
#include "link/serout.h"
#include "intel/intel.h"

// arguments from "a=1&b=%D0%9F..." (USB / WS RPC): %XX and "+" are decoded
struct QueryArgs : ApiArgs {
  String q;
  explicit QueryArgs(const String& s) : q(s) {}
  int find(const char* k) const {
    size_t kl = strlen(k); int p = 0;
    while (p <= (int)q.length()) {
      int e = q.indexOf('&', p); if (e < 0) e = q.length();
      if ((size_t)(e - p) >= kl && !strncmp(q.c_str() + p, k, kl) && (e - p == (int)kl || q[p + kl] == '=')) return p + kl;
      p = e + 1;
    }
    return -1;
  }
  bool has(const char* k) const override { return find(k) >= 0; }
  String get(const char* k) const override {
    int p = find(k); if (p < 0) return String();
    if (p < (int)q.length() && q[p] == '=') p++;
    int e = q.indexOf('&', p); if (e < 0) e = q.length();
    String out; out.reserve(e - p);
    for (int i = p; i < e; i++) {
      char c = q[i];
      if (c == '+') out += ' ';
      else if (c == '%' && i + 2 < e) {
        char h[3] = { q[i + 1], q[i + 2], 0 }; out += (char)strtol(h, nullptr, 16); i += 2;
      } else out += c;
    }
    return out;
  }
};

#define SSE_NET 2                                // Wi-Fi WebSocket clients
#define SSE_MAX 3                                // + the PC app over USB (last slot)
#define USB_SLOT 2
static const size_t WS_PEND_CAP = 24576;
static const size_t WS_RX_CAP   = 1024;
static const size_t SCRATCH_CAP = 16384;

static uint32_t s_sseBytes = 0;                  // total sent to tablets (link screen)
static uint8_t* s_cborBuf  = nullptr;            // shared PSRAM scratch for CBOR encoding
static uint8_t* s_wsTxBuf  = nullptr;            // shared PSRAM scratch for WS frame body
static uint16_t s_usbSeq   = 0;
static bool     s_usbBin   = false;

struct SseCli {
  NetworkClient c;
  bool on = false, ble = false, wifi = false, snd = false, sub = false, pc = false, wx = false, ir = false, nfc = false, loc = false, satSent = false;
  int8_t sm = 0, sb = 1;                         // Sub-GHz mode and band
  bool sens = false;                             // 433 MHz sensors (sensors.h)
  uint32_t tSens = 0, sensSeen = 0;
  uint8_t* pendBuf = nullptr;                    // PSRAM non-blocking TX queue
  size_t   pendLen = 0, pendCap = 0;
  uint8_t* rxBuf   = nullptr;                    // PSRAM WS RX buffer
  size_t   rxLen   = 0;
  bool ws  = false;                              // RFC 6455 WebSocket on port 80
  bool usb = false;                              // this "tablet" is the PC app over USB (link)
  uint16_t txSeq = 0;
  uint32_t seenMs = 0;                           // USB: last sign of life from the PC
  String wantQ;                                  // USB: subscriptions (want=... string)
  uint32_t tSt = 0, tBle = 0, tSnd = 0, tSub = 0, tPc = 0, tWx = 0, tLoc = 0, tIntel = 0, wifiSeen = 0, diagSeen = 0, irSeen = 0, nfcSeen = 0, intelSeen = 0;
};
static SseCli s_sse[SSE_MAX];

static void resetCli(SseCli& k) {
  uint8_t* pb = k.pendBuf;
  size_t   pc = k.pendCap;
  uint8_t* rb = k.rxBuf;
  if (k.on && !k.usb) k.c.stop();
  k = SseCli();
  k.pendBuf = pb;
  k.pendCap = pc;
  k.rxBuf = rb;
}

static bool ensureScratch() {
  if (!s_cborBuf) s_cborBuf = psAlloc<uint8_t>(SCRATCH_CAP);
  if (!s_wsTxBuf) s_wsTxBuf = psAlloc<uint8_t>(SCRATCH_CAP);
  return s_cborBuf != nullptr && s_wsTxBuf != nullptr;
}

static bool ensureNetBufs(SseCli& k) {
  if (!k.pendBuf) {
    k.pendBuf = psAlloc<uint8_t>(WS_PEND_CAP);
    k.pendCap = k.pendBuf ? WS_PEND_CAP : 0;
  }
  if (!k.rxBuf) k.rxBuf = psAlloc<uint8_t>(WS_RX_CAP);
  return k.pendBuf != nullptr && k.rxBuf != nullptr;
}

static bool sseFlush(SseCli& k) {                // true: everything was sent
  if (k.usb) return true;                        // USB writes go through the shared queue (link/serout)
  if (!k.pendBuf) return true;
  while (k.pendLen > 0) {
    int n = send(k.c.fd(), k.pendBuf, k.pendLen, MSG_DONTWAIT);
    if (n > 0) {
      size_t sent = (size_t)n;
      if (sent < k.pendLen) memmove(k.pendBuf, k.pendBuf + sent, k.pendLen - sent);
      k.pendLen -= sent;
      s_sseBytes += (uint32_t)sent;
      continue;
    }
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return false;   // buffer full, retry later
    resetCli(k);
    return false;                                // connection died
  }
  return true;
}

static bool pendAppend(SseCli& k, const uint8_t* data, size_t len) {
  if (!k.pendBuf || k.pendLen + len > k.pendCap) return false;
  if (len) memcpy(k.pendBuf + k.pendLen, data, len);
  k.pendLen += len;
  return true;
}

static void wsSendRaw(SseCli& k, uint8_t opcode, const uint8_t* payload, size_t len) {
  if (!k.on || !k.ws || !k.pendBuf) return;
  size_t hdrMax = len < 126 ? 2 : 4;
  if (k.pendLen + hdrMax + len > k.pendCap) {
    resetCli(k);
    return;
  }
  size_t wn = wsEncodeFrame(opcode, payload, len, k.pendBuf + k.pendLen, k.pendCap - k.pendLen);
  if (wn) {
    k.pendLen += wn;
    sseFlush(k);
  }
}

static void wsSendBinary(SseCli& k, uint8_t chan, uint8_t flags,
                         const uint8_t* cbor, size_t cborLen, bool droppable) {
  if (!k.on || !k.ws) return;
  if (droppable && k.pendLen > 0) { sseFlush(k); return; }
  if (!ensureScratch() || !k.pendBuf) return;
  if (4 + cborLen > SCRATCH_CAP) return;
  if (k.pendLen + 8 + cborLen > k.pendCap) {
    if (!droppable) resetCli(k);
    return;
  }
  uint16_t seq = ++k.txSeq;
  s_wsTxBuf[0] = chan;
  s_wsTxBuf[1] = flags;
  s_wsTxBuf[2] = (uint8_t)(seq & 0xFF);
  s_wsTxBuf[3] = (uint8_t)(seq >> 8);
  if (cborLen) memcpy(s_wsTxBuf + 4, cbor, cborLen);
  size_t wn = wsEncodeFrame(0x02, s_wsTxBuf, 4 + cborLen, k.pendBuf + k.pendLen, k.pendCap - k.pendLen);
  if (wn) {
    k.pendLen += wn;
    sseFlush(k);
  }
}

static void emitBinary(SseCli& k, uint8_t chan, uint8_t flags,
                       const uint8_t* cbor, size_t cborLen, bool droppable) {
  if (!k.on) return;
  if (k.usb) {
    if (serOutFrame(chan, flags, ++s_usbSeq, cbor, cborLen, droppable)) {
      s_sseBytes += (uint32_t)(cborLen + 8);
    }
    return;
  }
  wsSendBinary(k, chan, flags, cbor, cborLen, droppable);
}

static void sseEvent(SseCli& k, const char* ev, const String& data, bool droppable) {
  if (!k.on) return;
  if (k.ws || (k.usb && s_usbBin)) {
    if (!ensureScratch()) return;
    CborWriter w(s_cborBuf, SCRATCH_CAP);
    w.writeArray(3);
    w.writeUint(TEL_JSON);
    w.writeText(ev);
    w.writeText(data.c_str(), data.length());
    if (!w.ok()) return;
    emitBinary(k, CH_TELEMETRY, droppable ? FF_DROPPABLE : FF_NONE, s_cborBuf, w.size(), droppable);
    return;
  }
  if (k.usb) {                                   // legacy PC over USB: "@E event json"
    size_t el = strlen(ev);
    if (!serOutBegin(4 + el + data.length(), droppable)) return;   // PC is not keeping up: skip the frame
    serOutPart("@E ", 3); serOutPart(ev, el); serOutPart(" ", 1); serOutPart(data.c_str(), data.length()); serOutEnd();
    s_sseBytes += 5 + el + data.length();
    return;
  }
}

// client subscriptions from the request line "...want=ble,wifi&sm=0&sb=1 ..." (same for Wi-Fi and USB)
static void parseWant(SseCli& k, const String& req) {
  bool hadBle = k.ble, hadWifi = k.wifi, hadWx = k.wx, hadOn = k.on;
  int q = req.indexOf("want="); String want = q >= 0 ? req.substring(q + 5, req.indexOf(' ', q)) : String("ble,wifi");
  k.ble = want.indexOf("ble") >= 0; k.wifi = want.indexOf("wifi") >= 0; k.snd = want.indexOf("snd") >= 0;
  k.sub = want.indexOf("sub") >= 0; k.pc = want.indexOf("pc") >= 0; k.wx = want.indexOf("wx") >= 0;
  k.ir = want.indexOf("ir") >= 0; k.nfc = want.indexOf("nfc") >= 0; k.loc = want.indexOf("loc") >= 0;
  if (!hadOn) {
    k.irSeen = g_ir.gen; k.nfcSeen = g_nfc.gen;     // do not replay old taps and cards, only new ones
  }
  auto qInt = [&](const char* key, int def) { int p = req.indexOf(key); return p >= 0 ? req.substring(p + strlen(key)).toInt() : def; };
  k.sens = want.indexOf("sens") >= 0;
  k.sm = (int8_t)qInt("sm=", 0); k.sb = (int8_t)qInt("sb=", 1);
  if (hadOn) {
    if (!hadBle && k.ble) k.tBle = 0;
    if (!hadWifi && k.wifi) k.wifiSeen = 0;
    if (!hadWx && k.wx) k.tWx = 0;
  }
}

void webWsUpgrade() {
  WebServer* srv = webServer();
  if (!srv) return;
  String orig = srv->header("Origin");
  if (orig.length() && !webOriginAllowed(orig.c_str())) {
    srv->send(403, "text/plain", "forbidden");
    return;
  }
  String upg = srv->header("Upgrade");
  upg.toLowerCase();
  String key = srv->header("Sec-WebSocket-Key");
  key.trim();
  if (upg.indexOf("websocket") < 0 || key.length() == 0 || key.length() > 64) {
    srv->send(400, "text/plain", "bad ws");
    return;
  }

  char concat[128];
  snprintf(concat, sizeof(concat), "%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", key.c_str());
  unsigned char sha1[20];
  mbedtls_sha1((const unsigned char*)concat, strlen(concat), sha1);
  unsigned char acc[48];
  size_t accLen = 0;
  mbedtls_base64_encode(acc, sizeof(acc), &accLen, sha1, sizeof(sha1));
  acc[accLen] = 0;

  NetworkClient nc = srv->client();
  nc.setNoDelay(true);

  int slot = 0;
  for (int i = 0; i < SSE_NET; i++) if (!s_sse[i].on) { slot = i; break; }
  SseCli& k = s_sse[slot];
  resetCli(k);
  if (!ensureNetBufs(k) || !ensureScratch()) {
    nc.stop();
    return;
  }
  k.c = nc;
  k.on = true;
  k.ws = true;
  k.rxLen = 0;
  k.txSeq = 0;

  String req = "want=";
  req += srv->hasArg("want") ? srv->arg("want") : String("ble,wifi");
  if (srv->hasArg("sm")) { req += "&sm="; req += srv->arg("sm"); }
  if (srv->hasArg("sb")) { req += "&sb="; req += srv->arg("sb"); }
  req += ' ';
  parseWant(k, req);

  char hdr[256];
  int hl = snprintf(hdr, sizeof(hdr),
                    "HTTP/1.1 101 Switching Protocols\r\n"
                    "Upgrade: websocket\r\n"
                    "Connection: Upgrade\r\n"
                    "Sec-WebSocket-Accept: %s\r\n\r\n",
                    (const char*)acc);
  if (hl > 0) pendAppend(k, (const uint8_t*)hdr, (size_t)hl);
  sseFlush(k);
  k.tSt = k.tBle = 0; k.wifiSeen = 0; k.satSent = false;
  webBumpReqs();
}

void webSseStart() {
  ensureScratch();
  for (int i = 0; i < SSE_NET; i++) resetCli(s_sse[i]);
}

void webSseStop() {
  for (auto& k : s_sse) resetCli(k);
}

static void handleRpcPayload(SseCli* netCli, bool isUsb, CborReader& r) {
  uint64_t reqId = 0;
  const char* pTxt = nullptr; size_t pLen = 0;
  if (!r.readUint(reqId) || !r.readText(pTxt, pLen) || !pTxt) return;
  String fullPath;
  fullPath.reserve(pLen + 1);
  for (size_t i = 0; i < pLen; i++) fullPath += pTxt[i];
  int qm = fullPath.indexOf('?');
  String path = qm >= 0 ? fullPath.substring(0, qm) : fullPath;
  String query = qm >= 0 ? fullPath.substring(qm + 1) : String();
  QueryArgs a(query);
  String o;
  bool ok = webApiHandle(path.c_str(), a, o);
  if (!ok) o = "{\"ok\":false,\"err\":\"unknown\"}";
  if (!ensureScratch()) return;
  CborWriter w(s_cborBuf, SCRATCH_CAP);
  w.writeArray(3);
  w.writeUint(reqId);
  w.writeUint(ok ? 200 : 404);
  w.writeText(o.c_str(), o.length());
  if (w.ok()) {
    if (isUsb) serOutFrame(CH_RPC, FF_IS_RESP, ++s_usbSeq, s_cborBuf, w.size(), false);
    else if (netCli) wsSendBinary(*netCli, CH_RPC, FF_IS_RESP, s_cborBuf, w.size(), false);
  }
  webBumpReqs();
}

static void wsPollClient(SseCli& k, uint32_t now) {
  if (!k.on || !k.ws || !k.rxBuf) return;
  if (k.rxLen < WS_RX_CAP) {
    int n = recv(k.c.fd(), k.rxBuf + k.rxLen, WS_RX_CAP - k.rxLen, MSG_DONTWAIT);
    if (n == 0) { resetCli(k); return; }
    if (n < 0) {
      if (errno != EAGAIN && errno != EWOULDBLOCK) { resetCli(k); return; }
    } else {
      k.rxLen += (size_t)n;
    }
  }
  while (k.rxLen > 0) {
    uint8_t op = 0;
    const uint8_t* pl = nullptr;
    size_t plen = 0, cons = 0;
    WsParseRes res = wsDecodeClientFrame(k.rxBuf, k.rxLen, op, pl, plen, cons, 900);
    if (res == WS_ERR) { resetCli(k); return; }
    if (res == WS_NEED_MORE) break;

    if (op == 0x08) {
      wsSendRaw(k, 0x08, nullptr, 0);
      resetCli(k);
      return;
    }
    if (op == 0x09) {
      wsSendRaw(k, 0x0A, pl, plen);
    } else if (op == 0x02 && plen >= 4) {
      uint8_t chan = pl[0];
      CborReader r(pl + 4, plen - 4);
      if (chan == CH_CTRL) {
        size_t cnt = 0; uint64_t kind = 0;
        if (r.readArray(cnt) && cnt >= 2 && r.readUint(kind)) {
          if (kind == CTRL_WANT) {
            const char* wt = nullptr; size_t wl = 0;
            if (r.readText(wt, wl) && wt) {
              String q; q.reserve(wl + 2);
              for (size_t i = 0; i < wl; i++) q += wt[i];
              q += ' ';
              parseWant(k, q);
              webBumpReqs();
            }
          } else if (kind == CTRL_PING) {
            uint64_t ts = 0; r.readUint(ts);
            if (ensureScratch()) {
              CborWriter w(s_cborBuf, SCRATCH_CAP);
              w.writeArray(2); w.writeUint(CTRL_PONG); w.writeUint(ts);
              if (w.ok()) wsSendBinary(k, CH_CTRL, FF_IS_RESP, s_cborBuf, w.size(), false);
            }
          }
        }
      } else if (chan == CH_RPC) {
        size_t cnt = 0;
        if (r.readArray(cnt) && cnt >= 2) handleRpcPayload(&k, false, r);
      }
    }

    if (cons < k.rxLen) memmove(k.rxBuf, k.rxBuf + cons, k.rxLen - cons);
    k.rxLen -= cons;
  }
  (void)now;
}

WebSseDemand webSseGetDemand() {
  WebSseDemand d = { 0, false, false, false, false, false, false, false, false, -1, 1 };
  for (auto& k : s_sse) {
    if (!k.on) continue;
    d.n++;
    d.ble  |= (k.ble || k.loc);
    d.wifi |= k.wifi;
    d.snd  |= k.snd;
    d.wx   |= k.wx;
    d.sens |= k.sens;
    d.ir   |= k.ir;
    d.nfc  |= k.nfc;
    d.loc  |= k.loc;
    if (k.sub) { d.subM = k.sm; d.subB = k.sb; }
  }
  return d;
}

void webSseTick(uint32_t now) {
  static String o;                                 // reused scratch buffer: avoids ~30 heap allocs/sec
  o.reserve(2048);
  uint32_t scanMs  = webScanMs();
  uint32_t wifiGen = webWifiGen();
  uint32_t diagGen = wifiDiagGen();
  bool subOn = webSubOn(), sndOn = webSndOn(), irOn = webIrOn(), nfcOn = webNfcOn();
  for (auto& k : s_sse) {
    if (!k.on) continue;
    if (k.usb) { if (msSince(now, k.seenMs) > 6000) { resetCli(k); continue; } }   // app closed / cable pulled
    else {
      if (!k.c.connected()) { resetCli(k); continue; }
      if (k.ws) wsPollClient(k, now);
      if (!k.on) continue;
    }
    if (k.pendLen > 0) sseFlush(k);
    if (!k.on) continue;

    if (!k.tSt || now - k.tSt >= 2000) {
      k.tSt = now;
      o = "{\"name\":\"" DEVICE_NAME "\",\"up\":"; o += millis() / 1000;
      o += ",\"bat\":"; o += g_bat.ok ? g_bat.soc : -1; o += ",\"mv\":"; o += g_bat.mv;
      o += ",\"usb\":"; o += g_bat.bus ? 1 : 0; o += ",\"chg\":"; o += g_bat.chg;
      o += ",\"cli\":"; o += WiFi.softAPgetStationNum(); o += ",\"apCh\":"; o += webApChannel(); o += ",\"heap\":"; o += ESP.getFreeHeap() / 1024;
      o += ",\"theme\":\""; o += g_theme == THEME_KURENAI ? "kurenai" : "denko"; o += '"';
      o += ",\"ver\":\"" FW_VERSION "\",\"lang\":\""; o += LANG_CODE; o += '"';
      o += ",\"rst\":"; jsonStr(o, crumbLastReason()); o += ",\"rstStep\":"; jsonStr(o, crumbLastStep());
      o += ",\"radio\":\""; o += bleRadioActive() ? "b" : ""; o += scanMs && now - scanMs < 25000 ? "w" : "";
      o += subOn ? "s" : ""; o += sndOn ? "m" : ""; o += pcLive(now) ? "p" : ""; o += irOn ? "i" : ""; o += nfcOn ? "n" : ""; o += '"';
      { // device speed: avg/worst loop pass and screen frame (ms), frames/s, share of screen lines sent (%)
        char lp[64]; snprintf(lp, sizeof lp, ",\"lp\":[%.1f,%.1f,%.1f,%.1f,%u,%u]", g_perf.loopAvgUs / 1000.0f, g_perf.loopMaxUs / 1000.0f,
                              g_perf.drawAvgUs / 1000.0f, g_perf.drawMaxUs / 1000.0f, g_perf.fps, g_perf.pushPct);
        o += lp;
      }
      o += '}';
      sseEvent(k, "st", o, false);
      if (!k.satSent) {                          // once: city and orbits, the tablet computes sky and globe
        k.satSent = true;
        const City& c = curCity();
        o = "{\"city\":"; jsonStr(o, LT(c.name));
        o += ",\"lat\":"; o += String(c.lat, 3); o += ",\"lon\":"; o += String(c.lon, 3);
        o += ",\"sats\":"; satJson(o); o += '}';
        sseEvent(k, "sat", o, false);
      }
    }
    if (k.ble && (!k.tBle || now - k.tBle >= 1000)) { k.tBle = now; o = ""; bleStreamJson(o); sseEvent(k, "ble", o, false); }
    if (k.wifi && k.wifiSeen != wifiGen) { k.wifiSeen = wifiGen; sseEvent(k, "wifi", webWifiJson(), false); }
    if (k.wifi && k.diagSeen != diagGen) { k.diagSeen = diagGen; o = ""; wifiDiagJson(o); sseEvent(k, "wdiag", o, false); }
    if (k.snd && now - k.tSnd >= 40) {
      k.tSnd = now;
      if ((k.ws || (k.usb && s_usbBin)) && ensureScratch()) {
        size_t n = audioStreamCbor(s_cborBuf, SCRATCH_CAP);
        if (n) emitBinary(k, CH_TELEMETRY, FF_DROPPABLE | FF_BINARY, s_cborBuf, n, true);
      } else {
        o = ""; audioStreamJson(o); sseEvent(k, "snd", o, true);
      }
    }
    if (k.sub && subOn && now - k.tSub >= 140) {
      k.tSub = now;
      size_t n = 0;
      if ((k.ws || (k.usb && s_usbBin)) && ensureScratch() && subSpecCbor(s_cborBuf, SCRATCH_CAP, n)) {
        emitBinary(k, CH_TELEMETRY, FF_DROPPABLE | FF_BINARY, s_cborBuf, n, true);
      } else {
        o = ""; subJson(o); sseEvent(k, "sub", o, true);
      }
    }
    if (k.pc && now - k.tPc >= 1000) { k.tPc = now; o = ""; pcStreamJson(o); sseEvent(k, "pc", o, false); }
    if (k.wx && now - k.tWx >= 1000) { k.tWx = now; o = ""; wxJson(o); sseEvent(k, "wx", o, false); }
    if (k.sens && now - k.tSens >= 150 && (k.sensSeen != g_sensGen || now - k.tSens >= 1000)) {
      k.tSens = now; k.sensSeen = g_sensGen; o = ""; sensJson(o, now); sseEvent(k, "sens", o, false);
    }
    if (k.ir && k.irSeen != g_ir.gen) { k.irSeen = g_ir.gen; o = ""; irJson(o); sseEvent(k, "ir", o, false); }
    if (k.nfc && k.nfcSeen != g_nfc.gen) { k.nfcSeen = g_nfc.gen; o = ""; nfcJson(o); sseEvent(k, "nfc", o, false); }
    if (k.loc && now - k.tLoc >= 250) { k.tLoc = now; o = ""; locJson(o); sseEvent(k, "loc", o, true); }
    {
      uint32_t ig = intelGen();
      if (!k.tIntel || now - k.tIntel >= 2000 || k.intelSeen != ig) {
        k.tIntel = now; k.intelSeen = ig; o = ""; intelStateJson(o); sseEvent(k, "intel", o, false);
      }
    }
  }
}

int webSseDrawInfo(char* streamsOut, size_t n, uint32_t& bytesOut) {
  int tablets = 0;
  bool b = false, w = false, sn = false, su = false, pc = false, wx = false, ir = false, nf = false;
  for (auto& k : s_sse) {
    if (!k.on) continue;
    tablets++;
    b |= k.ble; w |= k.wifi; sn |= k.snd; su |= k.sub; pc |= k.pc; wx |= k.wx; ir |= k.ir; nf |= k.nfc;
  }
  bytesOut = s_sseBytes;
  if (streamsOut && n) {
    streamsOut[0] = 0;
    if (s_sse[USB_SLOT].on) strlcat(streamsOut, "USB  ", n);
    if (b)  strlcat(streamsOut, "BLE  ", n);
    if (w)  strlcat(streamsOut, "WIFI  ", n);
    if (su) strlcat(streamsOut, "SUB  ", n);
    if (sn) strlcat(streamsOut, "SND  ", n);
    if (pc) strlcat(streamsOut, "PC  ", n);
    if (wx) strlcat(streamsOut, "WX  ", n);
    if (ir) strlcat(streamsOut, "IR  ", n);
    if (nf) strlcat(streamsOut, "NFC  ", n);
    if (!streamsOut[0]) strlcpy(streamsOut, L("STATUS", "СТАТУС"), n);
  }
  return tablets;
}

// ============================================================
//  PC app over a USB cable (tools/desktop)
// ============================================================
static uint32_t s_linkXMs = 0;
static uint32_t s_linkWMs = 0;                    // last "@W" / CTRL_WANT from the app
static int32_t  s_pgId = -1;                      // legacy "@g" page transfer
static size_t   s_pgOff = 0;

static int32_t  s_binPgId = -1;                   // binary CH_BULK_ASSET transfer
static size_t   s_binPgOff = 0;
static size_t   s_binPgAck = 0;
static uint32_t s_binPgEndMs = 0;

bool webLinkIsBinary() { return s_usbBin; }

static void handleUsbWant(const String& q, uint32_t now) {
  // new app connection (no want for over 8 s): open the Web section;
  // if Web was closed by hand while the app is connected, do not force it, only hint
  bool fresh = !s_linkWMs || msSince(now, s_linkWMs) > 8000 || (now < 15000 && !webIsOn());
  s_linkWMs = now ? now : 1;
  if (!webIsOn() && fresh) { powerTouch(); navOpen(&webSection); }
  if (!webIsOn()) {
    if (msSince(now, s_linkXMs) > 1500 || !s_linkXMs) {
      s_linkXMs = now ? now : 1;
      if (s_usbBin && ensureScratch()) {
        CborWriter w(s_cborBuf, SCRATCH_CAP);
        w.writeArray(2); w.writeUint(CTRL_HINT); w.writeText("web");
        if (w.ok()) serOutFrame(CH_CTRL, FF_IS_RESP, ++s_usbSeq, s_cborBuf, w.size(), false);
      } else {
        serOutLine("@X web");
      }
    }
    return;
  }
  SseCli& k = s_sse[USB_SLOT];
  if (!k.on || k.wantQ != q) {                   // new subscription (or the tab changed)
    bool had = k.on; uint32_t keepSt = k.tSt; bool keepSat = k.satSent;
    resetCli(k);
    k.usb = true; k.on = true; k.wantQ = q;
    parseWant(k, q + " ");
    if (had) { k.tSt = keepSt; k.satSent = keepSat; }
    webBumpReqs();
  }
  k.seenMs = now;
}

void webLinkLine(char* s) {
  s_usbBin = false;
  uint32_t now = millis();
  char cmd = s[1];
  char* rest = s[2] == ' ' ? s + 3 : s + 2;
  if (cmd == 'W') {
    handleUsbWant(String(rest), now);
    return;
  }
  if (cmd == 'Q') {
    char* sp = strchr(rest, ' '); if (!sp) return;
    *sp = 0; const char* id = rest; char* path = sp + 1;
    char* qm = strchr(path, '?'); String query;
    if (qm) { *qm = 0; query = qm + 1; }
    QueryArgs a(query); String o;
    if (!webApiHandle(path, a, o)) o = "{\"ok\":false,\"err\":\"unknown\"}";
    size_t il = strlen(id);
    if (serOutBegin(4 + il + o.length(), false)) { serOutPart("@R ", 3); serOutPart(id, il); serOutPart(" ", 1); serOutPart(o.c_str(), o.length()); serOutEnd(); }
    if (s_sse[USB_SLOT].on) s_sse[USB_SLOT].seenMs = now;
    webBumpReqs();
    return;
  }
  if (cmd == 'G') {
    s_pgId = atoi(rest); s_pgOff = 0;
    char b[96]; snprintf(b, sizeof b, "@g %d begin %u %s", (int)s_pgId, (unsigned)webTabletGzLen(), webTabletSha());
    serOutLine(b);
  }
}

void webLinkFrame(const FrameHeader& hdr, const uint8_t* payload, size_t len) {
  s_usbBin = true;
  uint32_t now = millis();
  CborReader r(payload, len);
  if (!ensureScratch()) return;

  if (hdr.channel == CH_CTRL) {
    size_t cnt = 0; uint64_t kind = 0;
    if (!r.readArray(cnt) || cnt < 1 || !r.readUint(kind)) return;
    if (kind == CTRL_HELLO) {
      CborWriter w(s_cborBuf, SCRATCH_CAP);
      w.writeArray(3); w.writeUint(CTRL_HELLO); w.writeUint(FRAME_PROTO_VER); w.writeUint(0x07);
      if (w.ok()) serOutFrame(CH_CTRL, FF_IS_RESP, ++s_usbSeq, s_cborBuf, w.size(), false);
    } else if (kind == CTRL_WANT && cnt >= 2) {
      const char* wt = nullptr; size_t wl = 0;
      if (r.readText(wt, wl) && wt) {
        String q; q.reserve(wl + 1);
        for (size_t i = 0; i < wl; i++) q += wt[i];
        handleUsbWant(q, now);
      }
    } else if (kind == CTRL_PING) {
      uint64_t ts = 0; r.readUint(ts);
      CborWriter w(s_cborBuf, SCRATCH_CAP);
      w.writeArray(2); w.writeUint(CTRL_PONG); w.writeUint(ts);
      if (w.ok()) serOutFrame(CH_CTRL, FF_IS_RESP, ++s_usbSeq, s_cborBuf, w.size(), false);
    }
    return;
  }

  if (hdr.channel == CH_RPC) {
    size_t cnt = 0;
    if (!r.readArray(cnt) || cnt < 2) return;
    handleRpcPayload(nullptr, true, r);
    if (s_sse[USB_SLOT].on) s_sse[USB_SLOT].seenMs = now;
    return;
  }

  if (hdr.channel == CH_BULK_ASSET) {
    size_t cnt = 0; uint64_t kind = 0, tid = 0;
    if (!r.readArray(cnt) || cnt < 2 || !r.readUint(kind) || !r.readUint(tid)) return;
    if (kind == BULK_REQ) {
      s_binPgId = (int32_t)tid;
      s_binPgOff = 0;
      s_binPgAck = 0;
      s_binPgEndMs = 0;
      CborWriter w(s_cborBuf, SCRATCH_CAP);
      w.writeArray(5);
      w.writeUint(BULK_META);
      w.writeUint(tid);
      w.writeUint((uint64_t)webTabletGzLen());
      w.writeUint(1024);
      w.writeText(webTabletSha());
      if (w.ok()) serOutFrame(CH_BULK_ASSET, FF_IS_RESP, ++s_usbSeq, s_cborBuf, w.size(), false);
    } else if (kind == BULK_ACK && cnt >= 3) {
      uint64_t nextOff = 0;
      if (r.readUint(nextOff) && (int32_t)tid == s_binPgId) {
        if ((size_t)nextOff > s_binPgAck) s_binPgAck = (size_t)nextOff;
        if (s_binPgAck >= webTabletGzLen()) { s_binPgId = -1; webTabletClose(); }
      }
    } else if (kind == BULK_NACK && cnt >= 3) {
      uint64_t missOff = 0;
      if (r.readUint(missOff) && (int32_t)tid == s_binPgId) {
        size_t gzLen = webTabletGzLen();
        s_binPgOff = (size_t)missOff < gzLen ? (size_t)missOff : gzLen;
        s_binPgEndMs = 0;
      }
    }
  }
}

void webLinkPump() {
  size_t gzLen = webTabletGzLen();
  static uint8_t s_chunkBuf[1536];

  if (gzLen == 0) {
    if (s_binPgId >= 0) { s_binPgId = -1; webTabletClose(); }
    if (s_pgId >= 0) {
      char b[32]; snprintf(b, sizeof b, "@g %d end", (int)s_pgId);
      serOutLine(b);
      s_pgId = -1;
      webTabletClose();
    }
    serOutPump();
    return;
  }

  // Binary windowed bulk asset transfer (raw gzip chunks from LittleFS, ACK/NACK retransmit)
  while (s_binPgId >= 0 && serOutQueued() < 12288 && ensureScratch()) {
    if (s_binPgOff < gzLen) {
      if (s_binPgOff >= s_binPgAck + 8192) break;
      size_t n = gzLen - s_binPgOff;
      if (n > 1024) n = 1024;
      int rd = webTabletRead(s_binPgOff, s_chunkBuf, n);
      if (rd <= 0) { s_binPgId = -1; webTabletClose(); break; }
      CborWriter w(s_cborBuf, SCRATCH_CAP);
      w.writeArray(4);
      w.writeUint(BULK_DATA);
      w.writeUint((uint64_t)s_binPgId);
      w.writeUint((uint64_t)s_binPgOff);
      w.writeBytes(s_chunkBuf, (size_t)rd);
      if (!w.ok() || !serOutFrame(CH_BULK_ASSET, FF_IS_RESP, ++s_usbSeq, s_cborBuf, w.size(), false)) break;
      s_binPgOff += (size_t)rd;
    } else {
      if (s_binPgEndMs == 0) {
        CborWriter w(s_cborBuf, SCRATCH_CAP);
        w.writeArray(3);
        w.writeUint(BULK_END);
        w.writeUint((uint64_t)s_binPgId);
        w.writeUint((uint64_t)gzLen);
        if (w.ok() && serOutFrame(CH_BULK_ASSET, FF_IS_RESP, ++s_usbSeq, s_cborBuf, w.size(), false)) {
          s_binPgEndMs = millis() | 1;
        }
      } else if (msSince(millis(), s_binPgEndMs) > 5000) {
        s_binPgId = -1;
        webTabletClose();
      }
      break;
    }
  }

  // Legacy "@g" transfer: 1.5 KB base64 chunks while the queue is short
  while (s_pgId >= 0 && serOutQueued() < 8192) {
    size_t n = gzLen - s_pgOff; if (n > 1536) n = 1536;
    if (!n) { char b[32]; snprintf(b, sizeof b, "@g %d end", (int)s_pgId); serOutLine(b); s_pgId = -1; webTabletClose(); break; }
    int rd = webTabletRead(s_pgOff, s_chunkBuf, n);
    if (rd <= 0) { char b[32]; snprintf(b, sizeof b, "@g %d end", (int)s_pgId); serOutLine(b); s_pgId = -1; webTabletClose(); break; }
    static unsigned char enc[2100]; size_t olen = 0;
    mbedtls_base64_encode(enc, sizeof enc, &olen, s_chunkBuf, (size_t)rd);
    char head[40]; int hl = snprintf(head, sizeof head, "@g %d %u ", (int)s_pgId, (unsigned)s_pgOff);
    if (hl < 0) { s_pgId = -1; webTabletClose(); break; }
    if (hl >= (int)sizeof(head)) hl = (int)sizeof(head) - 1;
    if (!serOutBegin((size_t)hl + olen, false)) break;
    serOutPart(head, hl); serOutPart((const char*)enc, olen); serOutEnd();
    s_pgOff += (size_t)rd;
  }
  serOutPump();
}
