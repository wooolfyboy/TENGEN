// ============================================================
//  nrf24_scan.cpp — Strictly RX-only nRF24L01+ 2.4 GHz spectrum scanner
// ============================================================
#include "subghz/nrf24_scan.h"
#include <math.h>
#include <string.h>

#ifdef ARDUINO
#include <Arduino.h>
#include <SPI.h>
#include "core/board.h"
#include "core/display.h"
#include "core/psram.h"
#include "core/radio_sched.h"
#endif

static inline float clampf(float v, float lo, float hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}

static inline int clampi(int v, int lo, int hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}

uint8_t nrf24SanitizeConfig(uint8_t cfg) {
  // Always mask IRQs (bits 6:4 = 0x70) and enforce PRIM_RX=1 (bit 0). Bit 7 = 0.
  return (uint8_t)((cfg | 0x71u) & 0x7Fu);
}

uint16_t nrf24ChanMhz(int ch) {
  int c = clampi(ch, 0, NRF_CH_COUNT - 1);
  return (uint16_t)(2400 + c);
}

int8_t nrf24DutyToDbm(float duty01) {
  float d = clampf(duty01, 0.0f, 1.0f);
  float db = (float)NRF_FLOOR_DBM + (float)(NRF_CEIL_DBM - NRF_FLOOR_DBM) * powf(d, 0.75f);
  int v = (int)lroundf(db);
  return (int8_t)clampi(v, NRF_FLOOR_DBM, NRF_CEIL_DBM);
}

void Nrf24Spectrum::reset(uint8_t (*wfBuf)[NRF_CH_COUNT]) {
  wf = wfBuf;
  for (int i = 0; i < NRF_CH_COUNT; i++) {
    curDbm[i]    = NRF_FLOOR_DBM;
    peakDbm[i]   = NRF_FLOOR_DBM;
    dutyPct[i]   = 0;
    dutyEma[i]   = 0.0f;
    passHits[i]  = 0;
    m_curPass[i] = 0;
  }
  passCount     = 0;
  wfHead        = 0;
  wfCount       = 0;
  peakCh        = 0;
  peakDutyPct   = 0;
  busyChannels  = 0;
  bandAvgPct    = 0;
  widebandAlert = false;
  sweeps        = 0;
}

void Nrf24Spectrum::recordChannel(int ch, bool rpdHit) {
  if (ch < 0 || ch >= NRF_CH_COUNT) return;
  m_curPass[ch] = rpdHit ? 1u : 0u;
}

void Nrf24Spectrum::commitPass() {
  static constexpr float ALPHA_UP   = 0.45f;
  static constexpr float ALPHA_DOWN = 0.22f;

  uint32_t sumPct = 0;
  uint8_t  busy   = 0;
  uint8_t  bestCh = 0;
  uint8_t  bestPct = 0;
  int8_t   bestDb  = NRF_FLOOR_DBM - 1;
  int      wbRun   = 0;
  bool     wbHit   = false;

  for (int i = 0; i < NRF_CH_COUNT; i++) {
    float sample = m_curPass[i] ? 1.0f : 0.0f;
    float alpha  = (sample > dutyEma[i]) ? ALPHA_UP : ALPHA_DOWN;
    dutyEma[i]   = clampf(dutyEma[i] + alpha * (sample - dutyEma[i]), 0.0f, 1.0f);
    if (m_curPass[i] && passHits[i] < 255) passHits[i]++;
    m_curPass[i] = 0;

    int pct = clampi((int)lroundf(dutyEma[i] * 100.0f), 0, 100);
    dutyPct[i] = (uint8_t)pct;
    curDbm[i]  = nrf24DutyToDbm(dutyEma[i]);
    if (curDbm[i] > peakDbm[i]) peakDbm[i] = curDbm[i];

    sumPct += (uint32_t)pct;
    if (pct >= 15) busy++;
    if (pct >= 60) {
      if (++wbRun >= 12) wbHit = true;
    } else {
      wbRun = 0;
    }
    if (curDbm[i] > bestDb || (curDbm[i] == bestDb && pct > bestPct)) {
      bestDb  = curDbm[i];
      bestPct = (uint8_t)pct;
      bestCh  = (uint8_t)i;
    }
  }

  peakCh        = bestCh;
  peakDutyPct   = bestPct;
  busyChannels  = busy;
  bandAvgPct    = (uint8_t)(sumPct / NRF_CH_COUNT);
  widebandAlert = wbHit;

  if (++passCount >= NRF_PASSES_PER_ROW) {
    passCount = 0;
    for (int i = 0; i < NRF_CH_COUNT; i++) {
      float passDuty = (float)passHits[i] / (float)NRF_PASSES_PER_ROW;
      float rowDuty  = 0.5f * passDuty + 0.5f * dutyEma[i];
      int8_t rowDbm  = nrf24DutyToDbm(rowDuty);
      if (wf) {
        wf[wfHead][i] = (uint8_t)clampi((int)rowDbm + 120, 0, 110);
      }
      if (peakDbm[i] > curDbm[i]) peakDbm[i]--;
      passHits[i] = 0;
    }
    wfHead = (wfHead + 1) % NRF_WF_ROWS;
    if (wfCount < NRF_WF_ROWS) wfCount++;
    sweeps++;
  }
}

#ifdef ARDUINO

bool    g_nrfOk     = false;
bool    g_nrfTried  = false;
bool    g_nrfOn     = false;
uint8_t g_nrfStatus = 0xFF;

static SPIClass*   s_nrfSpi = nullptr;
static SPISettings s_nrfSet(4000000, MSBFIRST, SPI_MODE0);
static uint8_t   (*s_nrfWf)[NRF_CH_COUNT] = nullptr;
static int         s_nrfChIdx = 0;

Nrf24Spectrum& nrf24Spec() {
  static Nrf24Spectrum s_spec;
  return s_spec;
}

static inline void nrfDeselAllOthers() {
  digitalWrite(PIN_TFT_CS,  HIGH);
  digitalWrite(PIN_SD_CS,   HIGH);
  digitalWrite(PIN_LORA_CS, HIGH);
}

static void nrfBeginSpi() {
  nrfDeselAllOthers();
  s_nrfSpi->beginTransaction(s_nrfSet);
  SET_BUS_READ_MODE;
  digitalWrite(PIN_NRF_CS, LOW);
}

static void nrfEndSpi() {
  digitalWrite(PIN_NRF_CS, HIGH);
  s_nrfSpi->endTransaction();
}

static uint8_t nrfCmd(uint8_t cmd) {
  nrfBeginSpi();
  uint8_t st = s_nrfSpi->transfer(cmd);
  nrfEndSpi();
  return st;
}

static uint8_t nrfReadReg(uint8_t reg) {
  nrfBeginSpi();
  s_nrfSpi->transfer(NRF_CMD_R_REG | (reg & 0x1Fu));
  uint8_t v = s_nrfSpi->transfer(NRF_CMD_NOP);
  nrfEndSpi();
  return v;
}

static void nrfWriteReg(uint8_t reg, uint8_t val) {
  if (reg == NRF_REG_CONFIG) val = nrf24SanitizeConfig(val);
  nrfBeginSpi();
  s_nrfSpi->transfer(NRF_CMD_W_REG | (reg & 0x1Fu));
  s_nrfSpi->transfer(val);
  nrfEndSpi();
}

bool nrf24Init() {
  s_nrfSpi = &tft.getSPIinstance();
  pinMode(PIN_NRF_CS, OUTPUT); digitalWrite(PIN_NRF_CS, HIGH);
  pinMode(PIN_NRF_CE, OUTPUT); digitalWrite(PIN_NRF_CE, LOW);
  delayMicroseconds(500);

  uint8_t st = nrfCmd(NRF_CMD_NOP);
  g_nrfStatus = st;
  if (st == 0xFF || (st & 0x80u) != 0) {
    g_nrfOk = false;
    return false;
  }

  // Probe RF_CH readback + safe RX CONFIG readback
  static const uint8_t kProbeCh[] = { 0x37, 0x5A, 0x02 };
  for (uint8_t ch : kProbeCh) {
    nrfWriteReg(NRF_REG_RF_CH, ch);
    if (nrfReadReg(NRF_REG_RF_CH) != ch) {
      g_nrfOk = false;
      return false;
    }
  }
  nrfWriteReg(NRF_REG_CONFIG, 0x71);   // PWR_UP=0, PRIM_RX=1, IRQ masked
  if (nrfReadReg(NRF_REG_CONFIG) != 0x71) {
    g_nrfOk = false;
    return false;
  }

  // Pure RX-only wideband carrier detector configuration
  nrfWriteReg(NRF_REG_EN_AA,      0x00);  // disable auto-ACK (strictly passive)
  nrfWriteReg(NRF_REG_EN_RXADDR,  0x00);  // disable RX data pipes (no demod overhead)
  nrfWriteReg(NRF_REG_SETUP_RETR, 0x00);  // disable auto-retransmit
  nrfWriteReg(NRF_REG_RF_SETUP,   0x01);  // 1 Mbps / minimum LNA gain setting reserved = 0x01
  nrfWriteReg(NRF_REG_DYNPD,      0x00);
  nrfWriteReg(NRF_REG_FEATURE,    0x00);
  nrfWriteReg(NRF_REG_STATUS,     0x70);  // clear sticky flags
  nrfCmd(NRF_CMD_FLUSH_RX);
  nrfWriteReg(NRF_REG_CONFIG,     0x73);  // PWR_UP=1, PRIM_RX=1
  delayMicroseconds(1500);

  if (!s_nrfWf) {
    s_nrfWf = (uint8_t(*)[NRF_CH_COUNT])psAlloc<uint8_t>((size_t)NRF_WF_ROWS * NRF_CH_COUNT);
  }
  nrf24Spec().reset(s_nrfWf);
  s_nrfChIdx = 0;
  g_nrfOk = true;
  return true;
}

bool nrf24Start() {
  if (!g_nrfTried) {
    g_nrfTried = true;
    g_nrfOk = nrf24Init();
  }
  if (!g_nrfOk) {
    g_nrfOn = false;
    return false;
  }
  if (!g_nrfOn) {
    digitalWrite(PIN_NRF_CE, LOW);
    nrfWriteReg(NRF_REG_CONFIG, 0x73);   // PWR_UP=1, PRIM_RX=1
    delayMicroseconds(1500);
  }
  g_nrfOn = true;
  return true;
}

void nrf24Tick() {
  if (!g_nrfOk || !g_nrfOn) return;
  Nrf24Spectrum& sp = nrf24Spec();

  for (int k = 0; k < NRF_CH_PER_TICK; k++) {
    int ch = s_nrfChIdx;
    nrfWriteReg(NRF_REG_RF_CH, (uint8_t)ch);
    digitalWrite(PIN_NRF_CE, HIGH);
    delayMicroseconds(170);              // PLL settle (130 us) + RPD integration window
    uint8_t rpd = nrfReadReg(NRF_REG_RPD) & 0x01u;
    digitalWrite(PIN_NRF_CE, LOW);
    sp.recordChannel(ch, rpd != 0);

    if (++s_nrfChIdx >= NRF_CH_COUNT) {
      s_nrfChIdx = 0;
      sp.commitPass();
    }
  }
}

void nrf24Sleep() {
  digitalWrite(PIN_NRF_CE, LOW);
  if (g_nrfOk) {
    nrfWriteReg(NRF_REG_CONFIG, 0x71);   // PWR_UP=0, PRIM_RX=1
  }
  g_nrfOn = false;
}

void nrf24SleepIfUnleased() {
  if (g_nrfOn && !radioHasGrant(R_NRF24)) {
    nrf24Sleep();
  }
}

#endif
