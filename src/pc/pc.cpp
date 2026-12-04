// ============================================================
//  pc.cpp — PC section: receives laptop lines over USB, plus the section UI
// ============================================================
#include "core/timeutil.h"
#include "core/lang.h"
#include "core/jsonutil.h"
#include "core/psram.h"
#include "pc/pc.h"
#include "core/display.h"
#include "core/ui.h"
#include "audio/audio.h"
#include "gallery/astro.h"
#include "gallery/sat.h"
#include "link/frame.h"
#include "link/serout.h"
#include "web/web.h"

PcStat g_pc;
int    g_pcPage = 0;
int      g_pcLastCmd = 0;
uint32_t g_pcLastCmdMs = 0;

static uint8_t*       s_rxBuf = nullptr;
static uint8_t*       s_decBuf = nullptr;
static AutoLinkParser s_parser;
static bool           s_parserInit = false;
static uint16_t       s_hmTxSeq = 0;

static void parseList(const char* v, uint8_t* out, int& n) {
  n = 0;
  while (*v && n < PC_CORES) {
    out[n++] = (uint8_t)constrain(atoi(v), 0, 100);
    const char* c = strchr(v, ',');
    if (!c) break;
    v = c + 1;
  }
}

static void parseVol(char* s) {                      // "PV vol=35 mute=0" — laptop volume
  char* save = nullptr;
  for (char* tok = strtok_r(s + 3, " ", &save); tok; tok = strtok_r(nullptr, " ", &save)) {
    if (!strncmp(tok, "vol=", 4))  g_pc.vol = constrain(atoi(tok + 4), 0, 100);
    if (!strncmp(tok, "mute=", 5)) g_pc.mute = atoi(tok + 5) != 0;
  }
  g_pc.volT = millis();
}

// "PM\t<playing 0/1>\t<pos>\t<dur>\t<app>\t<title>\t<artist>" (TAB-separated fields:
// titles contain spaces). A bare "PM" means nothing is playing.
static void copyField(char* dst, size_t cap, const char* src) { strncpy(dst, src ? src : "", cap - 1); dst[cap - 1] = 0; }
static void parseMedia(char* s) {
  PcStat& p = g_pc;
  char* f[7] = {};
  int n = 0;
  char* save = nullptr;
  for (char* tok = strtok_r(s, "\t", &save); tok && n < 7; tok = strtok_r(nullptr, "\t", &save)) f[n++] = tok;
  p.trkT = millis();
  if (n < 6) { p.trk = false; p.title[0] = p.artist[0] = p.app[0] = 0; return; }
  p.trk = true;
  p.playing = atoi(f[1]) != 0;
  p.pos = atoi(f[2]); p.dur = atoi(f[3]);
  copyField(p.app, sizeof(p.app), f[4]);
  copyField(p.title, sizeof(p.title), f[5]);
  copyField(p.artist, sizeof(p.artist), n > 6 ? f[6] : "");
}

// "PA <volume*10> <freq> <32 bands hex> <64 samples hex> <64 L,R pairs hex> <stereo 0/1>"
static int hexv(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : 0; }
static bool unhex(const char* h, uint8_t* out, int n) {
  if ((int)strlen(h) < n * 2) return false;
  for (int i = 0; i < n; i++) out[i] = (uint8_t)(hexv(h[2 * i]) << 4 | hexv(h[2 * i + 1]));
  return true;
}
static void parseAudio(char* s) {
  char* f[7] = {};
  int n = 0; char* save = nullptr;
  for (char* tok = strtok_r(s + 3, " ", &save); tok && n < 7; tok = strtok_r(nullptr, " ", &save)) f[n++] = tok;
  if (n < 6) return;
  static uint8_t bands[32], wave[64], xy[128];
  if (!unhex(f[2], bands, 32) || !unhex(f[3], wave, 64) || !unhex(f[4], xy, 128)) return;
  audioPcFrame(atoi(f[0]) / 10.0f, atoi(f[1]), bands, (const int8_t*)wave, (const int8_t*)xy, atoi(f[5]) != 0);
}

static void parseLine(char* s) {
  if (s[0] == '@') { webLinkLine(s); return; }      // PC app (web.cpp, "@…")
  if (!strncmp(s, "PA ", 3)) { parseAudio(s); return; }
  if (!strncmp(s, "TLE\t", 4)) { satFromLine(s); return; }   // satellite orbits from the laptop
  if (!strncmp(s, "PP\t", 3)) { pcCityLine(s); return; }      // programs for the process city
  if (!strncmp(s, "PV ", 3)) { parseVol(s); return; }
  if (!strncmp(s, "PM", 2) && (s[2] == '\t' || s[2] == 0)) { parseMedia(s); return; }
  if (strncmp(s, "PC ", 3) != 0) return;            // not ours - skip
  PcStat& p = g_pc;
  uint32_t ts = 0; long tz = 0;
  char* save = nullptr;
  for (char* tok = strtok_r(s + 3, " ", &save); tok; tok = strtok_r(nullptr, " ", &save)) {
    char* eq = strchr(tok, '=');
    if (!eq) continue;
    *eq = 0;
    const char* k = tok; const char* v = eq + 1;
    if      (!strcmp(k, "c"))    parseList(v, p.core, p.nCores);
    else if (!strcmp(k, "top"))  strlcpy(p.top, v, sizeof(p.top));
    else if (!strcmp(k, "host")) strlcpy(p.host, v, sizeof(p.host));
    else if (!strcmp(k, "ts"))   ts = strtoul(v, nullptr, 10);
    else if (!strcmp(k, "tz"))   tz = atol(v);
    else if (!strcmp(k, "bat"))  p.bat = atoi(v);
    else if (!strcmp(k, "plug")) p.plug = atoi(v) > 0;
    else if (!strcmp(k, "up"))   p.up = strtoul(v, nullptr, 10);
    else {
      float f = strtof(v, nullptr);
      if      (!strcmp(k, "cpu"))  p.cpu = f;
      else if (!strcmp(k, "freq")) p.freq = f;
      else if (!strcmp(k, "ram"))  p.ram = f;
      else if (!strcmp(k, "ramu")) p.ramU = f;
      else if (!strcmp(k, "ramt")) p.ramT = f;
      else if (!strcmp(k, "dsk"))  p.disk = f;
      else if (!strcmp(k, "dr"))   p.dR = f;
      else if (!strcmp(k, "dw"))   p.dW = f;
      else if (!strcmp(k, "nd"))   p.nD = f;
      else if (!strcmp(k, "nu"))   p.nU = f;
    }
  }
  if (ts > 1700000000) astroSetTime(ts, (int32_t)tz);    // exact time, for sky and satellites
  p.have = true;
  p.t = millis();
  if (p.histN < PC_HIST) { p.cpuH[p.histN] = p.cpu; p.ramH[p.histN] = p.ram; p.histN++; }
  else {
    memmove(p.cpuH, p.cpuH + 1, sizeof(float) * (PC_HIST - 1)); p.cpuH[PC_HIST - 1] = p.cpu;
    memmove(p.ramH, p.ramH + 1, sizeof(float) * (PC_HIST - 1)); p.ramH[PC_HIST - 1] = p.ram;
  }
}

static void copyFieldLen(char* dst, size_t cap, const char* src, size_t slen) {
  if (!cap) return;
  size_t n = (src && slen < cap) ? slen : (cap - 1);
  if (src && n) memcpy(dst, src, n);
  dst[n] = 0;
}

static void pcHandleBinary(const uint8_t* payload, size_t len) {
  CborReader r(payload, len);
  size_t cnt = 0;
  uint64_t kind = 0;
  if (!r.readArray(cnt) || cnt < 2 || !r.readUint(kind)) return;

  switch ((uint8_t)kind) {
    case HM_PC: {
      if (cnt < 19) return;
      int64_t cpu10 = 0, freq100 = 0, ram10 = 0, ramU10 = 0, ramT10 = 0, disk = 0, dR10 = 0, dW10 = 0;
      int64_t bat = -1, tz = 0;
      uint64_t nD = 0, nU = 0, up = 0, ts = 0;
      bool plug = false;
      const uint8_t* cores = nullptr; size_t coresLen = 0;
      const char* top = nullptr; size_t topLen = 0;
      const char* host = nullptr; size_t hostLen = 0;
      if (!r.readInt(cpu10) || !r.readInt(freq100) || !r.readBytes(cores, coresLen) ||
          !r.readInt(ram10) || !r.readInt(ramU10) || !r.readInt(ramT10) ||
          !r.readInt(disk) || !r.readInt(dR10) || !r.readInt(dW10) ||
          !r.readUint(nD) || !r.readUint(nU) || !r.readUint(up) ||
          !r.readInt(bat) || !r.readBool(plug) ||
          !r.readText(top, topLen) || !r.readText(host, hostLen) ||
          !r.readUint(ts) || !r.readInt(tz)) return;
      PcStat& p = g_pc;
      p.cpu = cpu10 / 10.0f;
      p.freq = freq100 / 100.0f;
      p.nCores = (int)(coresLen < PC_CORES ? coresLen : PC_CORES);
      for (int i = 0; i < p.nCores; i++) p.core[i] = cores[i] <= 100 ? cores[i] : 100;
      p.ram = ram10 / 10.0f;
      p.ramU = ramU10 / 10.0f;
      p.ramT = ramT10 / 10.0f;
      p.disk = (float)disk;
      p.dR = dR10 / 10.0f;
      p.dW = dW10 / 10.0f;
      p.nD = (float)nD;
      p.nU = (float)nU;
      p.up = (uint32_t)up;
      p.bat = (int)bat;
      p.plug = plug;
      copyFieldLen(p.top, sizeof(p.top), top, topLen);
      copyFieldLen(p.host, sizeof(p.host), host, hostLen);
      if (ts > 1700000000ULL) astroSetTime((uint32_t)ts, (int32_t)tz);
      p.have = true;
      p.t = millis();
      if (p.histN < PC_HIST) { p.cpuH[p.histN] = p.cpu; p.ramH[p.histN] = p.ram; p.histN++; }
      else {
        memmove(p.cpuH, p.cpuH + 1, sizeof(float) * (PC_HIST - 1)); p.cpuH[PC_HIST - 1] = p.cpu;
        memmove(p.ramH, p.ramH + 1, sizeof(float) * (PC_HIST - 1)); p.ramH[PC_HIST - 1] = p.ram;
      }
      break;
    }
    case HM_VOL: {
      if (cnt < 3) return;
      int64_t vol = 0; bool mute = false;
      if (!r.readInt(vol) || !r.readBool(mute)) return;
      g_pc.vol = constrain((int)vol, 0, 100);
      g_pc.mute = mute;
      g_pc.volT = millis();
      break;
    }
    case HM_MEDIA: {
      if (cnt < 8) return;
      bool hasTrk = false, playing = false;
      int64_t pos = -1, dur = -1;
      const char* app = nullptr; size_t appL = 0;
      const char* title = nullptr; size_t titleL = 0;
      const char* artist = nullptr; size_t artistL = 0;
      if (!r.readBool(hasTrk) || !r.readBool(playing) || !r.readInt(pos) || !r.readInt(dur) ||
          !r.readText(app, appL) || !r.readText(title, titleL) || !r.readText(artist, artistL)) return;
      PcStat& p = g_pc;
      p.trkT = millis();
      if (!hasTrk) {
        p.trk = false; p.title[0] = p.artist[0] = p.app[0] = 0;
      } else {
        p.trk = true;
        p.playing = playing;
        p.pos = (int)pos;
        p.dur = (int)dur;
        copyFieldLen(p.app, sizeof(p.app), app, appL);
        copyFieldLen(p.title, sizeof(p.title), title, titleL);
        copyFieldLen(p.artist, sizeof(p.artist), artist, artistL);
      }
      break;
    }
    case HM_AUDIO: {
      if (cnt < 5) return;
      int64_t lv10 = 0; uint64_t hz = 0; bool stereo = false;
      const uint8_t* pk = nullptr; size_t pkLen = 0;
      if (!r.readInt(lv10) || !r.readUint(hz) || !r.readBool(stereo) || !r.readBytes(pk, pkLen)) return;
      if (pkLen != 224) return;
      audioPcFrame(lv10 / 10.0f, (int)hz, pk, (const int8_t*)(pk + 32), (const int8_t*)(pk + 96), stereo);
      break;
    }
    case HM_CITY: {
      const char* txt = nullptr; size_t tlen = 0;
      if (!r.readText(txt, tlen) || !txt || tlen == 0) return;
      char buf[768];
      copyFieldLen(buf, sizeof(buf), txt, tlen);
      pcCityLine(buf);
      break;
    }
    case HM_TLE: {
      const char* txt = nullptr; size_t tlen = 0;
      if (!r.readText(txt, tlen) || !txt || tlen == 0) return;
      char buf[256];
      copyFieldLen(buf, sizeof(buf), txt, tlen);
      satFromLine(buf);
      break;
    }
  }
}

static void onAutoLine(char* line, void*) { parseLine(line); }
static void onAutoFrame(const FrameHeader& hdr, const uint8_t* payload, size_t len, void*) {
  if (hdr.channel == CH_HOST_MON) {
    pcHandleBinary(payload, len);
  } else {
    webLinkFrame(hdr, payload, len);
  }
}

void pcPoll(uint32_t) {
  if (!s_parserInit) {
    if (!s_rxBuf) s_rxBuf = psAlloc<uint8_t>(FRAME_MAX_ENCODED);
    if (!s_decBuf) s_decBuf = psAlloc<uint8_t>(FRAME_MAX_PAYLOAD + 16);
    if (!s_rxBuf || !s_decBuf) return;
    s_parser.init(s_rxBuf, FRAME_MAX_ENCODED, s_decBuf, FRAME_MAX_PAYLOAD + 16);
    s_parserInit = true;
  }
  int budget = 2048;                                 // don't get stuck if there is a lot of data (laptop audio ~15 KB/s)
  uint8_t buf[256];
  while (budget > 0) {
    int av = Serial.available();
    if (av <= 0) break;
    int want = av < budget ? av : budget;
    if (want > (int)sizeof(buf)) want = (int)sizeof(buf);
    int n = (int)Serial.readBytes(buf, (size_t)want);
    if (n <= 0) break;
    budget -= n;
    s_parser.feed(buf, (size_t)n, onAutoLine, onAutoFrame, nullptr);
  }
}

// "no link" only after 10 s of silence (Windows sometimes delays sending)
bool pcLive(uint32_t now) { return g_pc.have && msSince(now, g_pc.t) < 10000; }

// ---------- remote: commands to the laptop ----------
// The laptop program reads "KEY ..." lines (or binary HM_KEY / HM_AUD) and presses media keys.
static bool pcSendHostCmd(const char* s) {
  if (webLinkIsBinary()) {
    uint8_t cbor[48];
    CborWriter w(cbor, sizeof(cbor));
    if (!strncmp(s, "KEY ", 4)) {
      w.writeArray(2); w.writeUint(HM_KEY); w.writeText(s + 4);
      if (w.ok()) return serOutFrame(CH_HOST_MON, FF_IS_RESP, ++s_hmTxSeq, cbor, w.size(), false);
    } else if (!strcmp(s, "AUD ON") || !strcmp(s, "AUD OFF")) {
      w.writeArray(2); w.writeUint(HM_AUD); w.writeBool(s[4] == 'O' && s[5] == 'N');
      if (w.ok()) return serOutFrame(CH_HOST_MON, FF_IS_RESP, ++s_hmTxSeq, cbor, w.size(), false);
    }
  }
  return serOutLine(s);                              // shared USB queue: the line goes out whole, no waiting
}

static void pcSend(const char* cmd, int code) {
  g_pcLastCmd = code; g_pcLastCmdMs = millis();
  if (!pcLive(millis())) return;                     // program not running - nobody to send to
  pcSendHostCmd(cmd);
}

// tablet remote (/api/pckey): allowed keys only
bool pcKey(const char* name) {
  static const struct { const char* n; int code; } K[] = { { "VOLUP", 1 }, { "VOLDN", -1 }, { "PLAY", 2 }, { "MUTE", 3 }, { "NEXT", 4 }, { "PREV", 5 } };
  for (auto& k : K) if (!strcmp(name, k.n)) {
    char cmd[16]; snprintf(cmd, sizeof(cmd), "KEY %s", k.n);
    pcSend(cmd, k.code);
    return pcLive(millis());
  }
  return false;
}

void pcSendLine(const char* s) {
  if (!pcLive(millis())) return;                     // program not running - nobody to send to
  pcSendHostCmd(s);
}

// ---------- section ----------
static void pcSubtitle(char* out, size_t n) {
  if (pcLive(millis())) snprintf(out, n, L("%d%% cpu", "%d%% ЦП"), (int)g_pc.cpu);
  else                  snprintf(out, n, "%s", L("via USB", "по USB"));
}
static void pcEnter() { g_pcPage = 0; }
static void pcLeave() {}
static void pcClick() {
  if (g_pcPage == 3) pcSend("KEY PLAY", 2);          // on the music page: pause/play
  else if (g_pcPage == 2) pcCityNext();             // city: spotlight to the next tower
  // overview and cores: click does nothing (the wheel flips pages)
}
static void pcRotate(int dir) {
  if (g_pcPage == 3) { pcSend(dir > 0 ? "KEY VOLUP" : "KEY VOLDN", dir > 0 ? 1 : -1); return; }   // wheel = volume
  static uint32_t last = 0;
  if (millis() - last < 150) return;
  last = millis();
  g_pcPage = (g_pcPage + dir + PC_PAGES) % PC_PAGES;
}
static bool pcBack() {                               // side button on the music page goes to overview, not out of the section
  if (g_pcPage == 3) { g_pcPage = 0; return true; }
  return false;
}
static void pcDraw(uint32_t now) {
  g_uiPages = pcLive(now) ? PC_PAGES : 0; g_uiPage = g_pcPage;   // page dots (the section has no submenu)
  if (!pcLive(now)) drawPcWaiting(now);
  else if (g_pcPage == 0) drawPc(now);
  else if (g_pcPage == 1) drawPcCores(now);
  else if (g_pcPage == 2) drawPcCity(now);
  else drawPcMedia(now);
}

const Section pcSection = {
  LP("PC", "ПК"), 120, 220, 200, iconLaptop, pcSubtitle,
  pcEnter, pcLeave,
  0, nullptr, nullptr, nullptr, nullptr,
  pcClick, pcRotate, pcBack, nullptr, pcDraw,
};

// ---------- for the tablet (SSE stream, once a second) ----------
// {"live":1,"host":..,"cpu":..,"c":[..],"ram":..,"ru":..,"rt":..,"disk":..,"dr":..,"dw":..,"nd":..,"nu":..,
//  "bat":..,"plug":..,"up":..,"top":..,"trk":{...},"city":[...]}
void pcStreamJson(String& o) {
  uint32_t now = millis();
  const PcStat& p = g_pc;
  o.reserve(900);
  o = "{\"live\":"; o += pcLive(now) ? 1 : 0;
  if (!p.have) { o += '}'; return; }
  o += ",\"age\":"; o += msSince(now, p.t) / 1000;
  o += ",\"host\":"; jsonStr(o, p.host);
  o += ",\"cpu\":"; o += String(p.cpu, 1); o += ",\"ghz\":"; o += String(p.freq, 2);
  o += ",\"c\":[";
  for (int i = 0; i < p.nCores && i < PC_CORES; i++) { if (i) o += ','; o += p.core[i]; }
  o += "],\"ram\":"; o += String(p.ram, 1); o += ",\"ru\":"; o += String(p.ramU, 1); o += ",\"rt\":"; o += String(p.ramT, 1);
  o += ",\"disk\":"; o += String(p.disk, 0); o += ",\"dr\":"; o += String(p.dR, 1); o += ",\"dw\":"; o += String(p.dW, 1);
  o += ",\"nd\":"; o += String(p.nD, 0); o += ",\"nu\":"; o += String(p.nU, 0);
  o += ",\"bat\":"; o += p.bat; o += ",\"plug\":"; o += p.plug ? 1 : 0; o += ",\"up\":"; o += p.up;
  o += ",\"top\":"; jsonStr(o, p.top);
  o += ",\"vol\":"; o += p.vol; o += ",\"mute\":"; o += p.mute ? 1 : 0;
  if (p.trk) {
    int pos = p.pos;
    if (pos >= 0 && p.playing) pos += msSince(now, p.trkT) / 1000;   // extrapolate like the Media screen
    if (p.dur > 0 && pos > p.dur) pos = p.dur;
    o += ",\"trk\":{\"t\":"; jsonStr(o, p.title); o += ",\"a\":"; jsonStr(o, p.artist);
    o += ",\"app\":"; jsonStr(o, p.app); o += ",\"play\":"; o += p.playing ? 1 : 0;
    o += ",\"pos\":"; o += pos; o += ",\"dur\":"; o += p.dur; o += '}';
  }
  if (pcCityLive(now)) { o += ",\"city\":"; pcCityJson(o); }
  o += '}';
}
