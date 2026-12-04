// ============================================================
//  nrf24_scan.h — Strictly RX-only nRF24L01+ 2.4 GHz spectrum scanner
//
//  SAFETY INVARIANT: PRIM_RX is forced HIGH in hardware register writes
//  and TX payload / W_TX_PAYLOAD commands are never present.
//  Core math (Nrf24Spectrum) has zero Arduino dependencies for host tests.
// ============================================================
#pragma once
#include <stdint.h>
#include <stddef.h>

static constexpr int     NRF_CH_COUNT       = 126;   // 2400..2525 MHz, 1 MHz step
static constexpr int     NRF_WF_ROWS        = 56;    // waterfall history rows (PSRAM)
static constexpr int     NRF_PASSES_PER_ROW = 4;     // RPD passes averaged per waterfall row
static constexpr int     NRF_CH_PER_TICK    = 32;    // channels swept per loop() pass (~6 ms)
static constexpr int8_t  NRF_FLOOR_DBM      = -110;
static constexpr int8_t  NRF_CEIL_DBM       = -40;

// nRF24L01+ register map & read/RX-only SPI commands (no TX commands exist)
static constexpr uint8_t NRF_REG_CONFIG     = 0x00;
static constexpr uint8_t NRF_REG_EN_AA      = 0x01;
static constexpr uint8_t NRF_REG_EN_RXADDR  = 0x02;
static constexpr uint8_t NRF_REG_SETUP_AW   = 0x03;
static constexpr uint8_t NRF_REG_SETUP_RETR = 0x04;
static constexpr uint8_t NRF_REG_RF_CH      = 0x05;
static constexpr uint8_t NRF_REG_RF_SETUP   = 0x06;
static constexpr uint8_t NRF_REG_STATUS     = 0x07;
static constexpr uint8_t NRF_REG_RPD        = 0x09;
static constexpr uint8_t NRF_REG_DYNPD      = 0x1C;
static constexpr uint8_t NRF_REG_FEATURE    = 0x1D;

static constexpr uint8_t NRF_CMD_R_REG      = 0x00;
static constexpr uint8_t NRF_CMD_W_REG      = 0x20;
static constexpr uint8_t NRF_CMD_FLUSH_RX   = 0xE2;
static constexpr uint8_t NRF_CMD_NOP        = 0xFF;

// Force PRIM_RX=1 (bit 0) and mask all IRQs (bits 6:4), bit 7 reserved 0.
uint8_t  nrf24SanitizeConfig(uint8_t cfg);
uint16_t nrf24ChanMhz(int ch);
int8_t   nrf24DutyToDbm(float duty01);

class Nrf24Spectrum {
public:
  int8_t   curDbm[NRF_CH_COUNT];
  int8_t   peakDbm[NRF_CH_COUNT];
  uint8_t  dutyPct[NRF_CH_COUNT];
  float    dutyEma[NRF_CH_COUNT];
  uint8_t  passHits[NRF_CH_COUNT];
  uint8_t  passCount     = 0;
  uint8_t  (*wf)[NRF_CH_COUNT] = nullptr;
  int      wfHead        = 0;
  int      wfCount       = 0;
  uint8_t  peakCh        = 0;
  uint8_t  peakDutyPct   = 0;
  uint8_t  busyChannels  = 0;
  uint8_t  bandAvgPct    = 0;
  bool     widebandAlert = false;
  uint32_t sweeps        = 0;

  void reset(uint8_t (*wfBuf)[NRF_CH_COUNT] = nullptr);
  void recordChannel(int ch, bool rpdHit);
  void commitPass();

private:
  uint8_t m_curPass[NRF_CH_COUNT];
};

#ifdef ARDUINO
extern bool    g_nrfOk, g_nrfTried, g_nrfOn;
extern uint8_t g_nrfStatus;

Nrf24Spectrum& nrf24Spec();
bool nrf24Init();
bool nrf24Start();
void nrf24Tick();
void nrf24Sleep();
void nrf24SleepIfUnleased();
#endif
