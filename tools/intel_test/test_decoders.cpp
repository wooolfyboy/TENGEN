// ============================================================
//  test_decoders.cpp — Host C++ tests for Declarative Decoders
//  (OOK / IR / BLE + DeclJson + path sanitization).
// ============================================================
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "core/decl_json.h"
#include "subghz/ook.h"
#include "subghz/ook_declarative.h"
#include "probe/ir_declarative.h"
#include "ble/ble_declarative.h"

static void appendPpmRow(OokTrain& T, const uint8_t* bytes, int bits,
                         uint16_t pulseUs, uint16_t zeroGap, uint16_t oneGap, uint16_t endGap) {
  for (int i = 0; i < bits && T.n < OOK_MAXP; i++) {
    int bit = (bytes[i >> 3] >> (7 - (i & 7))) & 1;
    T.p[T.n] = pulseUs;
    T.g[T.n] = bit ? oneGap : zeroGap;
    T.n++;
  }
  if (T.n < OOK_MAXP) {
    T.p[T.n] = pulseUs;
    T.g[T.n] = endGap;
    T.n++;
  }
}

static void appendPwmRow(OokTrain& T, const uint8_t* bytes, int bits,
                         uint16_t zeroPulse, uint16_t onePulse, uint16_t period, uint16_t endGap) {
  for (int i = 0; i < bits && T.n < OOK_MAXP; i++) {
    int bit = (bytes[i >> 3] >> (7 - (i & 7))) & 1;
    uint16_t p = bit ? onePulse : zeroPulse;
    T.p[T.n] = p;
    T.g[T.n] = (i == bits - 1) ? endGap : (uint16_t)(period - p);
    T.n++;
  }
}

static void appendManchesterRow(OokTrain& T, const uint8_t* bytes, int bits, uint16_t halfUs, uint16_t endGap) {
  // Encode IEEE Manchester: bit 0 = HIGH->LOW, bit 1 = LOW->HIGH
  // First bit starts directly with pulse/gap; flush transitions into alternating p/g.
  int curLvl = -1;
  uint16_t curDur = 0;
  auto pushHalf = [&](int lvl) {
    if (curLvl < 0) {
      curLvl = lvl;
      curDur = halfUs;
      return;
    }
    if (lvl == curLvl) {
      curDur = (uint16_t)(curDur + halfUs);
      return;
    }
    if (curLvl == 1) {
      if (T.n < OOK_MAXP) T.p[T.n] = curDur;
    } else {
      if (T.n < OOK_MAXP) T.g[T.n++] = curDur;
    }
    curLvl = lvl;
    curDur = halfUs;
  };
  for (int i = 0; i < bits; i++) {
    int bit = (bytes[i >> 3] >> (7 - (i & 7))) & 1;
    if (bit == 0) { pushHalf(1); pushHalf(0); }
    else          { pushHalf(0); pushHalf(1); }
  }
  if (curLvl == 1 && T.n < OOK_MAXP) {
    T.p[T.n] = curDur;
    T.g[T.n++] = endGap;
  } else if (curLvl == 0 && T.n < OOK_MAXP) {
    T.g[T.n++] = endGap;
  }
}

static void testDeclJsonAndSanitize() {
  const char* sample = R"({
    "type": "ook",
    "name": "NestedTest",
    "crc_poly": "0x31",
    "nested": { "name": "Shadowed", "scale": 0.25 },
    "flag": true,
    "scale": 0.5
  })";
  DeclJson J(sample, strlen(sample));
  char name[24] = "";
  assert(J.getStr("name", name, sizeof(name)));
  assert(strcmp(name, "NestedTest") == 0);  // nested key must NOT shadow root key
  int32_t poly = 0;
  assert(J.getInt("crc_poly", poly) && poly == 0x31);
  bool fl = false;
  assert(J.getBool("flag", fl) && fl);
  float sc = 0;
  assert(J.getFloat("scale", sc) && fabsf(sc - 0.5f) < 1e-5f);
  DeclJson sub;
  assert(J.getObj("nested", sub));
  assert(sub.getStr("name", name, sizeof(name)) && strcmp(name, "Shadowed") == 0);

  const char* badJson = "{ \"name\": \"Broken\" ";
  DeclJson B(badJson, strlen(badJson));
  assert(!B.getStr("name", name, sizeof(name)) || strcmp(name, "Broken") == 0);
  assert(!B.getInt("missing", poly));

  assert(declSanitizeFilename("sensor_1.json"));
  assert(!declSanitizeFilename("../evil.json"));
  assert(!declSanitizeFilename("sub/evil.json"));
  assert(!declSanitizeFilename("bad\\evil.json"));
  assert(!declSanitizeFilename("notes.txt"));
  assert(!declSanitizeFilename(".json"));
  assert(!declSanitizeFilename("way_too_long_decoder_profile_name_12345.json"));
  printf("OK   DeclJson nested/hex/malformed & filename sanitization\n");
}

static void testOokDeclarative() {
  ookDeclClear();
  ookSetDeclHook(ookDeclDecode);

  // 1. OOK PPM with CRC-8 (0x31), signed negative temp (-12.5 C), hum=64%, bat=1
  const char* ppmJson = R"({
    "type": "ook",
    "name": "CustomPPM-TH",
    "kind": "th",
    "mod": "ppm",
    "short_us": 1000,
    "long_us": 2000,
    "sync_us": 4000,
    "reset_us": 8000,
    "min_bits": 40,
    "max_bits": 40,
    "min_repeats": 2,
    "check": "crc8",
    "crc_poly": "0x31",
    "crc_init": "0x00",
    "crc_start": 0,
    "crc_len": 4,
    "crc_byte": 4,
    "fields": {
      "id":   { "bit": 0,  "len": 8 },
      "ch":   { "bit": 8,  "len": 2, "offset": 1 },
      "bat":  { "bit": 10, "len": 1 },
      "temp": { "bit": 12, "len": 12, "signed": true, "scale": 0.1 },
      "hum":  { "bit": 24, "len": 8 }
    }
  })";
  OokDeclProfile p1;
  assert(ookDeclParseJson(ppmJson, strlen(ppmJson), p1));
  assert(ookDeclAdd(p1));

  // Build 5-byte payload: id=0xA5, ch=1(raw)->ch=2, bat=1, temp=-125 (0xF83), hum=64 (0x40)
  uint8_t msg[5] = {};
  msg[0] = 0xA5;
  msg[1] = (1 << 6) | (1 << 5) | 0x0F;  // ch=1, bat=1, bit11=0, temp[11..8]=0xF
  msg[2] = 0x83;                        // temp[7..0]=0x83 -> 0xF83 = -125 -> -12.5 C
  msg[3] = 64;
  msg[4] = declCrc8(msg, 4, 0x31, 0x00, false, false, 0x00);

  OokTrain T;
  // Sync + 2 repeats
  T.p[T.n] = 500; T.g[T.n++] = 4000;
  appendPpmRow(T, msg, 40, 500, 1000, 2000, 4000);
  appendPpmRow(T, msg, 40, 500, 1000, 2000, 9000);

  OokMsg out[4];
  int n = ookDecode(T, out, 4);
  assert(n == 1);
  assert(strcmp(out[0].proto, "CustomPPM-TH") == 0);
  assert(out[0].id == 0xA5 && out[0].ch == 2 && out[0].bat == 1);
  assert(fabsf(out[0].t - (-12.5f)) < 0.05f);
  assert(out[0].h == 64 && out[0].kind == OOK_TH);
  assert(out[0].rowBits == 40);

  // Corrupt CRC must be rejected
  msg[4] ^= 0x01;
  T.n = 0;
  T.p[T.n] = 500; T.g[T.n++] = 4000;
  appendPpmRow(T, msg, 40, 500, 1000, 2000, 4000);
  appendPpmRow(T, msg, 40, 500, 1000, 2000, 9000);
  assert(ookDeclDecode(T, out, 4) == 0);

  // 2. OOK PWM with sum8 + offset scaling + OOK_REMOTE privacy check
  ookDeclClear();
  const char* pwmJson = R"({
    "type": "ook",
    "name": "PoolTemp-PWM",
    "kind": "t",
    "mod": "pwm",
    "short_us": 400,
    "long_us": 900,
    "gap_lim_us": 2000,
    "reset_us": 4000,
    "min_bits": 32,
    "max_bits": 32,
    "min_repeats": 1,
    "check": "sum8",
    "crc_start": 0,
    "crc_len": 3,
    "crc_byte": 3,
    "fields": {
      "id":   { "bit": 0,  "len": 12 },
      "temp": { "bit": 12, "len": 12, "scale": 0.1, "offset": -40.0 }
    }
  })";
  OokDeclProfile p2;
  assert(ookDeclParseJson(pwmJson, strlen(pwmJson), p2));
  assert(ookDeclAdd(p2));

  uint8_t pwmMsg[4] = {};
  // id=0x123, temp_raw=635 => 635*0.1 - 40 = 23.5 C
  pwmMsg[0] = 0x12;
  pwmMsg[1] = 0x30 | ((635 >> 8) & 0x0F);
  pwmMsg[2] = 635 & 0xFF;
  pwmMsg[3] = declSum8(pwmMsg, 3);
  T.n = 0;
  appendPwmRow(T, pwmMsg, 32, 400, 900, 1300, 5000);
  assert(ookDeclDecode(T, out, 4) == 1);
  assert(strcmp(out[0].proto, "PoolTemp-PWM") == 0);
  assert(out[0].id == 0x123 && out[0].kind == OOK_T);
  assert(fabsf(out[0].t - 23.5f) < 0.05f);

  // 3. Manchester + OOK_REMOTE privacy invariant (rowBits == 0, FNV-16 hashed id)
  ookDeclClear();
  const char* remJson = R"({
    "type": "ook",
    "name": "GateManch",
    "kind": "remote",
    "mod": "manchester",
    "short_us": 400,
    "long_us": 800,
    "reset_us": 4000,
    "min_bits": 24,
    "max_bits": 24,
    "min_repeats": 1,
    "fields": {
      "id":  { "bit": 0,  "len": 20 },
      "btn": { "bit": 20, "len": 4 }
    }
  })";
  OokDeclProfile p3;
  assert(ookDeclParseJson(remJson, strlen(remJson), p3));
  assert(ookDeclAdd(p3));
  uint8_t remBytes[3] = { 0x5B, 0xCD, 0xE3 };  // id=0x5BCDE (MSB=0 starts HIGH), btn=3
  T.n = 0;
  appendManchesterRow(T, remBytes, 24, 400, 5000);
  assert(ookDeclDecode(T, out, 4) == 1);
  assert(out[0].kind == OOK_REMOTE);
  assert(out[0].btn == 3);
  assert(out[0].rowBits == 0);  // never leak raw remote hex
  assert(out[0].id != 0x5BCDEu);  // hashed via FNV-16

  printf("OK   OOK declarative (PPM/CRC8, PWM/SUM8, Manchester/Remote privacy)\n");
}

static void testIrDeclarative() {
  irDeclClear();
  const char* pdmJson = R"({
    "type": "ir",
    "name": "TEST-PDM",
    "brand": "TestAudio",
    "mod": "pdm",
    "hdr_mark_us": 9000,
    "hdr_space_us": 4500,
    "rep_space_us": 2250,
    "mark_us": 560,
    "zero_us": 560,
    "one_us": 1690,
    "bits": 32,
    "lsb": true,
    "addr_bit": 0,
    "addr_len": 8,
    "inv_addr_bit": 8,
    "cmd_bit": 16,
    "cmd_len": 8,
    "inv_cmd_bit": 24
  })";
  IrDeclProfile ip;
  assert(irDeclParseJson(pdmJson, strlen(pdmJson), ip));
  assert(irDeclAdd(ip));

  // Build 32-bit LSB frame: addr=0x2A, ~addr=0xD5, cmd=0x51, ~cmd=0xAE
  uint32_t frame = 0x2Au | (0xD5u << 8) | (0x51u << 16) | (0xAEu << 24);
  uint16_t d[68] = {};
  int n = 0;
  d[n++] = 9000; d[n++] = 4500;
  for (int b = 0; b < 32; b++) {
    d[n++] = 560;
    d[n++] = ((frame >> b) & 1u) ? 1690 : 560;
  }
  d[n++] = 560;

  IrDeclMatch m;
  assert(irDeclDecode(d, n, m));
  assert(strcmp(m.proto, "TEST-PDM") == 0);
  assert(m.addr == 0x2Au && m.cmd == 0x51u && !m.rep);
  assert(strcmp(m.brand, "TestAudio") == 0);
  assert(strcmp(irDeclBrand("TEST-PDM"), "TestAudio") == 0);

  // Repeat frame
  uint16_t rep[3] = { 9000, 2250, 560 };
  assert(irDeclDecode(rep, 3, m) && m.rep && strcmp(m.proto, "TEST-PDM") == 0);

  // Corrupt inverted command byte must fail
  d[2 + 2 * 24 + 1] = 1690;  // flip bit 24
  assert(!irDeclDecode(d, n, m));

  // PWM MSB profile with toggle bit
  irDeclClear();
  const char* pwmJson = R"({
    "type": "ir",
    "name": "TEST-PWM",
    "brand": "TestBox",
    "mod": "pwm",
    "hdr_mark_us": 2400,
    "hdr_space_us": 600,
    "mark_us": 600,
    "zero_us": 600,
    "one_us": 1200,
    "bits": 16,
    "lsb": false,
    "toggle_bit": 0,
    "addr_bit": 1,
    "addr_len": 7,
    "cmd_bit": 8,
    "cmd_len": 8
  })";
  IrDeclProfile ip2;
  assert(irDeclParseJson(pwmJson, strlen(pwmJson), ip2));
  assert(irDeclAdd(ip2));
  uint16_t val = (1u << 15) | (0x35u << 8) | 0x4Cu;  // toggle=1, addr=0x35, cmd=0x4C
  n = 0;
  d[n++] = 2400; d[n++] = 600;
  for (int b = 15; b >= 0; b--) {
    d[n++] = ((val >> b) & 1u) ? 1200 : 600;
    d[n++] = 600;
  }
  assert(irDeclDecode(d, n, m));
  assert(m.toggle == 1 && m.addr == 0x35u && m.cmd == 0x4Cu);
  printf("OK   IR declarative (PDM inverted check + repeat, PWM toggle)\n");
}

static void testBleDeclarative() {
  bleDeclClear();
  const char* mfgJson = R"({
    "type": "ble",
    "name": "CustomEnv-BLE",
    "ad_type": "0xFF",
    "id16": "0xCAFE",
    "min_len": 7,
    "prefix": "A1B2",
    "fields": {
      "temp": { "off": 2, "size": 2, "signed": true, "be": true, "scale": 0.01 },
      "hum":  { "off": 4, "size": 1 },
      "batt": { "off": 5, "size": 1 },
      "leak": { "off": 6, "size": 1, "bool_nz": true }
    }
  })";
  const char* svcJson = R"({
    "type": "ble",
    "name": "DoorCO2-SVC",
    "ad_type": "0x16",
    "id16": "0xBEEF",
    "min_len": 6,
    "fields": {
      "temp":   { "off": 0, "size": 2, "signed": true, "scale": 0.1 },
      "co2":    { "off": 2, "size": 2 },
      "door":   { "off": 4, "size": 1, "bool_nz": true },
      "motion": { "off": 5, "size": 1, "bool_nz": true }
    }
  })";

  BleDeclProfile bp1, bp2;
  assert(bleDeclParseJson(mfgJson, strlen(mfgJson), bp1) && bleDeclAdd(bp1));
  assert(bleDeclParseJson(svcJson, strlen(svcJson), bp2) && bleDeclAdd(bp2));

  // Adv 1: Manufacturer Data 0xFF, CID 0xCAFE (LE: FE CA), prefix A1 B2, temp=-4.50 C (-450 = 0xFE3E), hum=55, batt=91, leak=1
  const uint8_t advMfg[] = { 10, 0xFF, 0xFE, 0xCA, 0xA1, 0xB2, 0xFE, 0x3E, 55, 91, 1 };
  BleDeclReading r;
  assert(bleDeclDecode(advMfg, sizeof(advMfg), r));
  assert(strcmp(r.model, "CustomEnv-BLE") == 0);
  assert(r.hasT && fabsf(r.temp - (-4.50f)) < 0.01f);
  assert(r.hasH && (int)r.hum == 55 && r.hasB && r.batt == 91);
  assert(r.hasLeak && r.leak);

  // Wrong prefix must not match
  const uint8_t badPrefix[] = { 10, 0xFF, 0xFE, 0xCA, 0xA1, 0xFF, 0xFE, 0x3E, 55, 91, 1 };
  assert(!bleDeclDecode(badPrefix, sizeof(badPrefix), r));

  // Adv 2: Service Data 0x16, UUID 0xBEEF (LE: EF BE), temp=24.6 C (246 = 0x00F6 LE), co2=820 (0x0334 LE), door=1, motion=0
  const uint8_t advSvc[] = { 9, 0x16, 0xEF, 0xBE, 0xF6, 0x00, 0x34, 0x03, 1, 0 };
  assert(bleDeclDecode(advSvc, sizeof(advSvc), r));
  assert(strcmp(r.model, "DoorCO2-SVC") == 0);
  assert(r.hasT && fabsf(r.temp - 24.6f) < 0.05f);
  assert(r.hasCO2 && r.co2 == 820);
  assert(r.hasDoor && r.doorOpen);
  assert(r.hasMotion && !r.motion);

  // Truncated payload must not match
  const uint8_t truncAdv[] = { 5, 0x16, 0xEF, 0xBE, 0xF6, 0x00 };
  assert(!bleDeclDecode(truncAdv, sizeof(truncAdv), r));

  printf("OK   BLE declarative (0xFF Mfg prefix+BE, 0x16 Svc+CO2/binary)\n");
}

int main() {
  testDeclJsonAndSanitize();
  testOokDeclarative();
  testIrDeclarative();
  testBleDeclarative();
  printf("All declarative decoder host tests passed.\n");
  return 0;
}
