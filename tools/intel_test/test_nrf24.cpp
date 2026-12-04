// ============================================================
//  test_nrf24.cpp — Host C++17 unit tests for Epic 2.4
//  RX-only nRF24L01+ 2.4 GHz spectrum engine & RadioScheduler lease
// ============================================================
#include <cstdio>
#include <cstdlib>
#include "subghz/nrf24_scan.h"
#include "core/radio_sched.h"

#define CHECK(cond) do { \
  if (!(cond)) { \
    std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    std::abort(); \
  } \
} while (0)

static void test_rx_only_config_sanitizer() {
  // Even if caller passes TX-looking bytes (PRIM_RX=0 or unmasked IRQs),
  // PRIM_RX (bit 0) and IRQ masks (bits 6:4) are ALWAYS forced.
  CHECK(nrf24SanitizeConfig(0x00) == 0x71);
  CHECK(nrf24SanitizeConfig(0x02) == 0x73); // PWR_UP=1, PRIM_RX=1
  CHECK(nrf24SanitizeConfig(0x0A) == 0x7B); // PWR_UP=1, EN_CRC=1, PRIM_RX=1
  CHECK(nrf24SanitizeConfig(0xFE) == 0x7F); // bit 7 stays 0, PRIM_RX=1
  std::printf("OK   nrf24SanitizeConfig enforces PRIM_RX=1 and masked IRQs\n");
}

static void test_channel_frequency_mapping() {
  CHECK(nrf24ChanMhz(-10) == 2400);
  CHECK(nrf24ChanMhz(0)   == 2400);
  CHECK(nrf24ChanMhz(12)  == 2412); // Wi-Fi Ch 1
  CHECK(nrf24ChanMhz(37)  == 2437); // Wi-Fi Ch 6
  CHECK(nrf24ChanMhz(62)  == 2462); // Wi-Fi Ch 11
  CHECK(nrf24ChanMhz(125) == 2525);
  CHECK(nrf24ChanMhz(999) == 2525);
  std::printf("OK   nrf24ChanMhz 2400..2525 MHz mapping and clamping\n");
}

static void test_multipass_rpd_duty_and_peak_decay() {
  static uint8_t wf[NRF_WF_ROWS][NRF_CH_COUNT];
  Nrf24Spectrum sp;
  sp.reset(wf);

  // Check boundary duty->dBm curve anchors
  CHECK(nrf24DutyToDbm(0.0f) == -110);
  CHECK(nrf24DutyToDbm(1.0f) == -40);

  // Feed 16 passes: ch10=0%, ch37=25% (every 4th), ch62=50% (every 2nd), ch90=100%
  for (int p = 0; p < 16; p++) {
    sp.recordChannel(10, false);
    sp.recordChannel(37, (p % 4) == 0);
    sp.recordChannel(62, (p % 2) == 0);
    sp.recordChannel(90, true);
    sp.commitPass();
  }

  CHECK(sp.curDbm[10] == -110);
  CHECK(sp.dutyPct[10] == 0);
  CHECK(sp.curDbm[90] >= -41);
  CHECK(sp.dutyPct[90] >= 99);
  CHECK(sp.curDbm[10] < sp.curDbm[37]);
  CHECK(sp.curDbm[37] < sp.curDbm[62]);
  CHECK(sp.curDbm[62] < sp.curDbm[90]);
  CHECK(sp.dutyPct[37] > 15 && sp.dutyPct[37] < sp.dutyPct[62]);
  CHECK(sp.dutyPct[62] < sp.dutyPct[90]);

  const int8_t spikePeak = sp.peakDbm[90];
  CHECK(spikePeak >= -41);

  // Now 24 quiet passes (6 waterfall rows): peakDbm must hold >= curDbm yet decay below spikePeak
  for (int p = 0; p < 24; p++) {
    sp.commitPass();
  }
  CHECK(sp.curDbm[90] < -95);
  CHECK(sp.peakDbm[90] < spikePeak);
  CHECK(sp.peakDbm[90] >= sp.curDbm[90]);

  std::printf("OK   multi-pass RPD duty averaging and peak-hold decay verified\n");
}

static void test_waterfall_ring_wraparound() {
  static uint8_t wf[NRF_WF_ROWS][NRF_CH_COUNT];
  Nrf24Spectrum sp;
  sp.reset(wf);

  const int totalRows = NRF_WF_ROWS + 8;
  for (int r = 0; r < totalRows; r++) {
    for (int sub = 0; sub < NRF_PASSES_PER_ROW; sub++) {
      // Early rows light up ch 5; last 4 rows light up ch 100
      if (r < totalRows - 4) sp.recordChannel(5, true);
      else                   sp.recordChannel(100, true);
      sp.commitPass();
    }
  }

  CHECK(sp.wfCount == NRF_WF_ROWS);
  CHECK(sp.sweeps == (uint32_t)totalRows);
  CHECK(sp.wfHead == (totalRows % NRF_WF_ROWS));

  int newest = (sp.wfHead - 1 + NRF_WF_ROWS) % NRF_WF_ROWS;
  int older  = (sp.wfHead - 10 + NRF_WF_ROWS) % NRF_WF_ROWS;
  CHECK(wf[newest][100] > wf[newest][5]);
  CHECK(wf[older][5] > wf[older][100]);
  std::printf("OK   waterfall PSRAM ring wraparound across %d rows verified\n", totalRows);
}

static void test_wideband_emitter_detection() {
  static uint8_t wf[NRF_WF_ROWS][NRF_CH_COUNT];
  Nrf24Spectrum sp;
  sp.reset(wf);

  // 20 MHz contiguous wideband emitter (e.g. analog FPV / microwave) on ch 40..59
  for (int p = 0; p < 8; p++) {
    for (int c = 40; c <= 59; c++) sp.recordChannel(c, true);
    sp.commitPass();
  }
  CHECK(sp.widebandAlert == true);
  CHECK(sp.busyChannels >= 20);
  CHECK(sp.peakCh >= 40 && sp.peakCh <= 59);

  // Narrow 2-channel emitter must not trigger wideband alert
  sp.reset(wf);
  for (int p = 0; p < 8; p++) {
    sp.recordChannel(80, true);
    sp.recordChannel(81, true);
    sp.commitPass();
  }
  CHECK(sp.widebandAlert == false);
  CHECK(sp.busyChannels == 2);
  CHECK(sp.peakCh == 80 || sp.peakCh == 81);
  std::printf("OK   wideband vs narrowband 2.4 GHz occupancy detection verified\n");
}

static void test_radio_scheduler_nrf24_coexistence() {
  RadioScheduler sched;
  sched.reset();

  // R_NRF24 on dedicated chip coexists with Wi-Fi AP + BLE on ESP32
  sched.lease(RC_WEB_SSE, R_WIFI_AP | R_BLE | R_NRF24, RP_NORMAL, 0, 0, 0);
  RadioGrant g = sched.tick(100);
  CHECK((g.activeMask & R_NRF24) != 0);
  CHECK((g.activeMask & R_WIFI_AP) != 0);
  CHECK((g.activeMask & R_BLE) != 0);

  // Exclusive OTA preempts R_NRF24 cleanly and restores on release
  sched.lease(RC_OTA, R_WIFI_AP, RP_EXCLUSIVE, 0, 0, 200);
  g = sched.tick(200);
  CHECK(g.exclusive);
  CHECK((g.activeMask & R_NRF24) == 0);

  sched.release(RC_OTA);
  g = sched.tick(300);
  CHECK(!g.exclusive);
  CHECK((g.activeMask & R_NRF24) != 0);
  std::printf("OK   RadioScheduler R_NRF24 coexistence and OTA preemption verified\n");
}

int main() {
  test_rx_only_config_sanitizer();
  test_channel_frequency_mapping();
  test_multipass_rpd_duty_and_peak_decay();
  test_waterfall_ring_wraparound();
  test_wideband_emitter_detection();
  test_radio_scheduler_nrf24_coexistence();
  std::printf("All 6 host nRF24 spectrum tests passed.\n");
  return 0;
}
