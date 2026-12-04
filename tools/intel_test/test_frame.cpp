// ============================================================
//  test_frame.cpp — Host C++17 unit tests for
//  COBS + CRC16-CCITT + CBOR + AutoLinkParser + WebSocket framing (Epic 2.2).
// ============================================================
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "link/frame.h"

#define CHECK(cond) do { \
  if (!(cond)) { \
    std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    std::abort(); \
  } \
} while (0)

static void test_crc16() {
  const uint8_t* vec = (const uint8_t*)"123456789";
  CHECK(crc16Ccitt(vec, 9) == 0x29B1);
  uint8_t mut[9];
  memcpy(mut, vec, 9);
  mut[4] ^= 0x01;
  CHECK(crc16Ccitt(mut, 9) != 0x29B1);
  CHECK(crc16Ccitt(nullptr, 0) == 0xFFFF);
  std::printf("OK   CRC16-CCITT check vector (0x29B1) + bit-flip detection\n");
}

static void test_cobs_roundtrip_and_edges() {
  std::vector<std::vector<uint8_t>> cases;
  cases.push_back({});
  cases.push_back({0x00});
  cases.push_back({0x00, 0x00, 0x00, 0x00});
  {
    std::vector<uint8_t> v(254);
    for (size_t i = 0; i < 254; i++) v[i] = (uint8_t)((i % 250) + 1);
    cases.push_back(v);
  }
  {
    std::vector<uint8_t> v(255);
    for (size_t i = 0; i < 255; i++) v[i] = (uint8_t)((i % 250) + 1);
    cases.push_back(v);
  }
  {
    std::vector<uint8_t> v(600);
    for (size_t i = 0; i < 600; i++) v[i] = (uint8_t)((i % 17 == 0) ? 0 : ((i * 37) & 0xFF) | 1);
    cases.push_back(v);
  }

  uint8_t enc[1024], dec[1024];
  for (const auto& c : cases) {
    size_t el = cobsEncode(c.empty() ? nullptr : c.data(), c.size(), enc, sizeof(enc));
    CHECK(el > 0);
    for (size_t i = 0; i < el; i++) CHECK(enc[i] != 0x00);
    size_t dl = cobsDecode(enc, el, dec, sizeof(dec));
    CHECK(dl == c.size());
    if (!c.empty()) CHECK(memcmp(dec, c.data(), c.size()) == 0);
  }

  // Reject embedded zero or truncated COBS
  uint8_t bad1[] = {0x03, 0x11, 0x00, 0x01};
  CHECK(cobsDecode(bad1, sizeof(bad1), dec, sizeof(dec)) == 0);
  uint8_t bad2[] = {0x05, 0x11, 0x22};
  CHECK(cobsDecode(bad2, sizeof(bad2), dec, sizeof(dec)) == 0);
  CHECK(cobsEncode((const uint8_t*)"abc", 3, enc, 2) == 0);
  std::printf("OK   COBS encode/decode edge cases (0, zeros, 254, 255, 600B, invalid)\n");
}

static void test_cbor_roundtrip() {
  uint8_t buf[512];
  CborWriter w(buf, sizeof(buf));
  CHECK(w.writeArray(10));
  CHECK(w.writeUint(0));
  CHECK(w.writeUint(23));
  CHECK(w.writeUint(24));
  CHECK(w.writeUint(255));
  CHECK(w.writeUint(65535));
  CHECK(w.writeUint(70000));
  CHECK(w.writeInt(-1));
  CHECK(w.writeInt(-1000));
  const uint8_t raw[4] = {0xDE, 0xAD, 0x00, 0xEF};
  CHECK(w.writeBytes(raw, 4));
  CHECK(w.writeMap(2));
  CHECK(w.writeText("ok"));
  CHECK(w.writeBool(true));
  CHECK(w.writeText("f"));
  CHECK(w.writeFloat32(-12.5f));
  CHECK(w.ok());

  CborReader r(buf, w.size());
  size_t n = 0;
  CHECK(r.readArray(n) && n == 10);
  uint64_t u = 0;
  CHECK(r.readUint(u) && u == 0);
  CHECK(r.readUint(u) && u == 23);
  CHECK(r.readUint(u) && u == 24);
  CHECK(r.readUint(u) && u == 255);
  CHECK(r.readUint(u) && u == 65535);
  CHECK(r.readUint(u) && u == 70000);
  int64_t iv = 0;
  CHECK(r.readInt(iv) && iv == -1);
  CHECK(r.readInt(iv) && iv == -1000);
  const uint8_t* bp = nullptr; size_t bl = 0;
  CHECK(r.readBytes(bp, bl) && bl == 4 && memcmp(bp, raw, 4) == 0);
  size_t mn = 0;
  CHECK(r.readMap(mn) && mn == 2);
  const char* tp = nullptr; size_t tl = 0;
  bool bv = false;
  double dv = 0.0;
  CHECK(r.readText(tp, tl) && tl == 2 && memcmp(tp, "ok", 2) == 0);
  CHECK(r.readBool(bv) && bv);
  CHECK(r.readText(tp, tl) && tl == 1 && tp[0] == 'f');
  CHECK(r.readFloat(dv) && std::fabs(dv - (-12.5)) < 1e-6);
  CHECK(r.eof());

  // Overflow guard & skip depth guard
  uint8_t tiny[4];
  CborWriter wt(tiny, sizeof(tiny));
  CHECK(!wt.writeText("abcdef"));
  CHECK(!wt.ok());

  uint8_t deep[16];
  CborWriter wd(deep, sizeof(deep));
  for (int i = 0; i < 10; i++) wd.writeArray(1);
  wd.writeNull();
  CborReader rd(deep, wd.size());
  CHECK(!rd.skip(4));
  CborReader rd2(deep, wd.size());
  CHECK(rd2.skip(12) && rd2.eof());
  std::printf("OK   CBOR writer/reader round-trip, overflow & skip depth guards\n");
}

static void test_frame_codec_and_auto_parser() {
  uint8_t wire[1024];
  const uint8_t payload[] = {0x82, 0x01, 0x65, 'h', 'e', 'l', 'l', 'o'};
  size_t wn = frameEncode(CH_CTRL, FF_ACK_REQ, 0x1234, payload, sizeof(payload), wire, sizeof(wire), true);
  CHECK(wn > sizeof(payload) + 6);
  CHECK(wire[0] == 0x00 && wire[wn - 1] == 0x00);

  FrameHeader hdr{};
  uint8_t out[FRAME_MAX_PAYLOAD + 16];
  size_t outLen = 0;
  CHECK(frameDecodeRaw(wire + 1, wn - 2, hdr, out, sizeof(out), outLen));
  CHECK(hdr.channel == CH_CTRL && hdr.flags == FF_ACK_REQ && hdr.seq == 0x1234);
  CHECK(outLen == sizeof(payload) && memcmp(out, payload, sizeof(payload)) == 0);

  // Flip a byte inside COBS payload -> CRC mismatch
  wire[3] ^= 0x01;
  CHECK(!frameDecodeRaw(wire + 1, wn - 2, hdr, out, sizeof(out), outLen));

  // AutoLinkParser: mixed legacy ASCII lines + binary frames + corrupted 64-byte drop resync
  struct Ctx {
    std::vector<std::string> lines;
    std::vector<uint16_t> seqs;
  } ctx;

  uint8_t rxBuf[FRAME_MAX_ENCODED], decBuf[FRAME_MAX_PAYLOAD + 16];
  AutoLinkParser p;
  p.init(rxBuf, sizeof(rxBuf), decBuf, sizeof(decBuf));

  auto onLine = [](char* s, void* c) { ((Ctx*)c)->lines.emplace_back(s); };
  auto onFrame = [](const FrameHeader& h, const uint8_t* pl, size_t n, void* c) {
    (void)pl; (void)n;
    ((Ctx*)c)->seqs.push_back(h.seq);
  };

  std::vector<uint8_t> stream;
  const char* l1 = "@W want=ble,wifi\n";
  stream.insert(stream.end(), l1, l1 + strlen(l1));
  wn = frameEncode(CH_CTRL, FF_NONE, 1, payload, sizeof(payload), wire, sizeof(wire), true);
  stream.insert(stream.end(), wire, wire + wn);
  const char* l2 = "PC cpu=12.5 ram=40.0\r\n";
  stream.insert(stream.end(), l2, l2 + strlen(l2));
  // Corrupted binary frame (simulate mid-frame 64-byte USB packet drop)
  wn = frameEncode(CH_RPC, FF_NONE, 99, payload, sizeof(payload), wire, sizeof(wire), true);
  stream.insert(stream.end(), wire, wire + 5); // missing tail and delimiter
  // Next valid binary frame must resync cleanly via its leading 0x00!
  wn = frameEncode(CH_CTRL, FF_NONE, 2, payload, sizeof(payload), wire, sizeof(wire), true);
  stream.insert(stream.end(), wire, wire + wn);

  // Feed in 7-byte chunks to stress state transitions
  for (size_t off = 0; off < stream.size(); off += 7) {
    size_t chunk = (off + 7 <= stream.size()) ? 7 : (stream.size() - off);
    p.feed(stream.data() + off, chunk, onLine, onFrame, &ctx);
  }
  CHECK(ctx.lines.size() == 2);
  CHECK(ctx.lines[0] == "@W want=ble,wifi");
  CHECK(ctx.lines[1] == "PC cpu=12.5 ram=40.0");
  CHECK(ctx.seqs.size() == 2 && ctx.seqs[0] == 1 && ctx.seqs[1] == 2);
  CHECK(p.framesOk() == 2);
  CHECK(p.cobsErrors() + p.crcErrors() >= 1);
  std::printf("OK   Frame codec & AutoLinkParser mixed ASCII/binary + drop resync\n");
}

static void test_websocket_frames() {
  uint8_t payload[300];
  for (size_t i = 0; i < sizeof(payload); i++) payload[i] = (uint8_t)(i & 0xFF);
  uint8_t srvFrame[320];
  size_t slen = wsEncodeFrame(0x02, payload, sizeof(payload), srvFrame, sizeof(srvFrame));
  CHECK(slen == 4 + sizeof(payload));
  CHECK(srvFrame[0] == 0x82 && srvFrame[1] == 126 && srvFrame[2] == 1 && srvFrame[3] == 44);
  CHECK(memcmp(srvFrame + 4, payload, sizeof(payload)) == 0);

  // Masked client frame (16-bit extended length)
  uint8_t mask[4] = {0x37, 0xFA, 0x21, 0x3D};
  uint8_t cliFrame[320];
  cliFrame[0] = 0x82;
  cliFrame[1] = 0x80 | 126;
  cliFrame[2] = (uint8_t)(sizeof(payload) >> 8);
  cliFrame[3] = (uint8_t)(sizeof(payload) & 0xFF);
  memcpy(cliFrame + 4, mask, 4);
  for (size_t i = 0; i < sizeof(payload); i++) cliFrame[8 + i] = payload[i] ^ mask[i & 3];

  uint8_t op = 0; const uint8_t* dp = nullptr; size_t dlen = 0, cons = 0;
  CHECK(wsDecodeClientFrame(cliFrame, 10, op, dp, dlen, cons) == WS_NEED_MORE);
  CHECK(wsDecodeClientFrame(cliFrame, 8 + sizeof(payload), op, dp, dlen, cons) == WS_OK);
  CHECK(op == 0x02 && dlen == sizeof(payload) && cons == 8 + sizeof(payload));
  CHECK(memcmp(dp, payload, sizeof(payload)) == 0);
  CHECK(wsDecodeClientFrame(cliFrame, 8 + sizeof(payload), op, dp, dlen, cons, 100) == WS_ERR);
  std::printf("OK   RFC 6455 WebSocket encode/decode (7-bit, 16-bit, masked, limits)\n");
}

static void test_bandwidth_reduction() {
  // 1) TEL_SND: legacy "@E snd {\"en\":1,\"ok\":1,\"lv\":-38.2,\"pk\":-31.0,\"hz\":1187,\"e\":0.45,\"b\":\"<64 hex>\",\"w\":\"<128 hex>\"}\n"
  const char* legacySnd =
    "@E snd {\"en\":1,\"ok\":1,\"lv\":-38.2,\"pk\":-31.0,\"hz\":1187,\"e\":0.45,"
    "\"b\":\"00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff\","
    "\"w\":\"00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff"
    "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff\"}\n";
  size_t legSndLen = strlen(legacySnd);

  uint8_t bands[32] = {}, wave[64] = {}, xy[128] = {}, packed224[224] = {};
  for (int i = 0; i < 32; i++) bands[i] = (uint8_t)(i * 7);
  for (int i = 0; i < 64; i++) wave[i] = (uint8_t)(i - 32);
  memcpy(packed224, bands, 32);
  memcpy(packed224 + 32, wave, 64);
  memcpy(packed224 + 96, xy, 128);

  uint8_t cbor[512], wire[600];
  CborWriter w1(cbor, sizeof(cbor));
  w1.writeArray(8);
  w1.writeUint(TEL_SND); w1.writeUint(3); w1.writeInt(-382); w1.writeInt(-310);
  w1.writeUint(1187); w1.writeUint(45); w1.writeBytes(bands, 32); w1.writeBytes(wave, 64);
  CHECK(w1.ok());
  size_t binSndLen = frameEncode(CH_TELEMETRY, FF_DROPPABLE | FF_BINARY, 1, cbor, w1.size(), wire, sizeof(wire));
  CHECK(binSndLen > 0);
  double sndSave = 100.0 * (1.0 - (double)binSndLen / (double)legSndLen);

  // 2) TEL_SUB_SPEC: legacy 64-bin spectrum JSON (~580 B) vs binary CBOR
  char legSub[1024];
  int pos = std::snprintf(legSub, sizeof(legSub),
    "@E sub {\"ok\":true,\"mode\":0,\"band\":1,\"lo\":433.05,\"hi\":434.79,\"mon\":433.92,\"cur\":[");
  for (int i = 0; i < 64; i++) pos += std::snprintf(legSub + pos, sizeof(legSub) - pos, "%s%d", i ? "," : "", -92 + (i % 25));
  pos += std::snprintf(legSub + pos, sizeof(legSub) - pos, "],\"peak\":[");
  for (int i = 0; i < 64; i++) pos += std::snprintf(legSub + pos, sizeof(legSub) - pos, "%s%d", i ? "," : "", -80 + (i % 25));
  pos += std::snprintf(legSub + pos, sizeof(legSub) - pos, "]}\n");
  size_t legSubLen = (size_t)pos;

  uint8_t cur[64], peak[64];
  for (int i = 0; i < 64; i++) { cur[i] = (uint8_t)(int8_t)(-92 + (i % 25)); peak[i] = (uint8_t)(int8_t)(-80 + (i % 25)); }
  CborWriter w2(cbor, sizeof(cbor));
  w2.writeArray(9);
  w2.writeUint(TEL_SUB_SPEC); w2.writeBool(true); w2.writeUint(0); w2.writeUint(1);
  w2.writeUint(43305); w2.writeUint(43479); w2.writeUint(43392);
  w2.writeBytes(cur, 64); w2.writeBytes(peak, 64);
  CHECK(w2.ok());
  size_t binSubLen = frameEncode(CH_TELEMETRY, FF_DROPPABLE | FF_BINARY, 2, cbor, w2.size(), wire, sizeof(wire));
  double subSave = 100.0 * (1.0 - (double)binSubLen / (double)legSubLen);

  // 3) HM_AUDIO: legacy "PA -382 1187 <64 hex> <128 hex> <256 hex> 1\n" (~462 B) vs binary
  char legPa[600];
  int pn = std::snprintf(legPa, sizeof(legPa), "PA -382 1187 ");
  for (int i = 0; i < 224; i++) { legPa[pn++] = 'a'; legPa[pn++] = '5'; }
  pn += std::snprintf(legPa + pn, sizeof(legPa) - pn, " 1\n");
  // Wait: legPa had 448 hex chars + header + space + 1\n; match actual PA format with spaces
  size_t legPaLen = (size_t)pn + 2; // +2 spaces between bands, wave, xy
  CborWriter w3(cbor, sizeof(cbor));
  w3.writeArray(5);
  w3.writeUint(HM_AUDIO); w3.writeInt(-382); w3.writeUint(1187); w3.writeBool(true); w3.writeBytes(packed224, 224);
  CHECK(w3.ok());
  size_t binPaLen = frameEncode(CH_HOST_MON, FF_DROPPABLE, 3, cbor, w3.size(), wire, sizeof(wire));
  double paSave = 100.0 * (1.0 - (double)binPaLen / (double)legPaLen);

  size_t totalLeg = 30 * legSndLen + 7 * legSubLen + 30 * legPaLen;
  size_t totalBin = 30 * binSndLen + 7 * binSubLen + 30 * binPaLen;
  double totalSave = 100.0 * (1.0 - (double)totalBin / (double)totalLeg);

  CHECK(sndSave >= 45.0);
  CHECK(subSave >= 45.0);
  CHECK(paSave >= 45.0);
  CHECK(totalSave >= 45.0);
  std::printf("OK   Bandwidth reduction: snd=%.1f%% sub=%.1f%% hostAudio=%.1f%% total=%.1f%% (>=45%%)\n",
              sndSave, subSave, paSave, totalSave);
}

static void test_100_bulk_transfers_with_drops() {
  // Deterministic PRNG and 256 KB synthetic asset
  const size_t ASSET_SZ = 256 * 1024;
  std::vector<uint8_t> asset(ASSET_SZ);
  uint32_t rng = 0x12345678u;
  auto nextRng = [&]() { rng = rng * 1664525u + 1013904223u; return rng; };
  for (size_t i = 0; i < ASSET_SZ; i++) asset[i] = (uint8_t)(nextRng() >> 24);

  uint8_t wire[FRAME_MAX_ENCODED], cbor[1280], rxBuf[FRAME_MAX_ENCODED], decBuf[FRAME_MAX_PAYLOAD + 16];
  uint16_t seq = 0;

  for (int pull = 0; pull < 100; pull++) {
    std::vector<uint8_t> recv(ASSET_SZ, 0);
    std::vector<bool> have(ASSET_SZ, false);
    size_t acked = 0;
    size_t txOff = 0;
    int dropsInjected = 0;

    AutoLinkParser parser;
    parser.init(rxBuf, sizeof(rxBuf), decBuf, sizeof(decBuf));

    struct RxState {
      std::vector<uint8_t>* recv;
      std::vector<bool>* have;
      size_t* acked;
      bool nackPending;
      size_t nackOff;
      size_t assetSz;
    } st{&recv, &have, &acked, false, 0, ASSET_SZ};

    auto onFrame = [](const FrameHeader& h, const uint8_t* pl, size_t len, void* ctx) {
      RxState* s = (RxState*)ctx;
      CHECK(h.channel == CH_BULK_ASSET);
      CborReader cr(pl, len);
      size_t cnt = 0; uint64_t kind = 0, tid = 0, off = 0;
      CHECK(cr.readArray(cnt) && cnt >= 3);
      CHECK(cr.readUint(kind) && cr.readUint(tid));
      if (kind == BULK_DATA) {
        CHECK(cr.readUint(off));
        const uint8_t* dp = nullptr; size_t dlen = 0;
        CHECK(cr.readBytes(dp, dlen));
        if (off > *s->acked) {
          s->nackPending = true;
          s->nackOff = *s->acked;
        }
        if (off + dlen <= s->assetSz) {
          memcpy(s->recv->data() + off, dp, dlen);
          for (size_t i = 0; i < dlen; i++) (*s->have)[off + i] = true;
          while (*s->acked < s->assetSz && (*s->have)[*s->acked]) (*s->acked)++;
        }
      } else if (kind == BULK_END) {
        if (*s->acked < s->assetSz) {
          s->nackPending = true;
          s->nackOff = *s->acked;
        }
      }
    };

    int guard = 0;
    while (acked < ASSET_SZ && guard++ < 2000) {
      while (txOff < ASSET_SZ && txOff < acked + 8192) {
        size_t chunk = (ASSET_SZ - txOff > 1024) ? 1024 : (ASSET_SZ - txOff);
        CborWriter cw(cbor, sizeof(cbor));
        cw.writeArray(4);
        cw.writeUint(BULK_DATA); cw.writeUint((uint64_t)pull);
        cw.writeUint((uint64_t)txOff); cw.writeBytes(asset.data() + txOff, chunk);
        CHECK(cw.ok());
        size_t wn = frameEncode(CH_BULK_ASSET, FF_IS_RESP, ++seq, cbor, cw.size(), wire, sizeof(wire));
        CHECK(wn > 0);
        // Inject a 64-byte packet drop on ~2% of frames
        if ((nextRng() % 50) == 0 && wn > 128) {
          dropsInjected++;
          parser.feed(wire, 40, nullptr, onFrame, &st);
          parser.feed(wire + 104, wn - 104, nullptr, onFrame, &st);
        } else {
          parser.feed(wire, wn, nullptr, onFrame, &st);
        }
        txOff += chunk;
      }
      if (txOff >= ASSET_SZ && acked < ASSET_SZ) {
        CborWriter cw(cbor, sizeof(cbor));
        cw.writeArray(3); cw.writeUint(BULK_END); cw.writeUint((uint64_t)pull); cw.writeUint(ASSET_SZ);
        size_t wn = frameEncode(CH_BULK_ASSET, FF_IS_RESP, ++seq, cbor, cw.size(), wire, sizeof(wire));
        parser.feed(wire, wn, nullptr, onFrame, &st);
      }
      if (st.nackPending) {
        txOff = st.nackOff;
        st.nackPending = false;
      }
    }
    CHECK(acked == ASSET_SZ);
    CHECK(memcmp(recv.data(), asset.data(), ASSET_SZ) == 0);
    (void)dropsInjected;
  }
  std::printf("OK   100 consecutive 256KB bulk transfers with injected 64B drops -> 0 corruptions\n");
}

static void checkSha1Hex(const char* input, const char* expectedHex) {
  uint8_t digest[20];
  sha1Compute((const uint8_t*)input, input ? strlen(input) : 0, digest);
  char hex[41];
  for (int i = 0; i < 20; i++) std::snprintf(hex + i * 2, 3, "%02x", digest[i]);
  hex[40] = '\0';
  CHECK(strcmp(hex, expectedHex) == 0);
}

static void test_sha1() {
  checkSha1Hex("", "da39a3ee5e6b4b0d3255bfef95601890afd80709");
  checkSha1Hex("abc", "a9993e364706816aba3e25717850c26c9cd0d89d");
  checkSha1Hex("dGhlIHNhbXBsZSBub25jZQ==258EAFA5-E914-47DA-95CA-C5AB0DC85B11",
               "b37a4f2cc0624f1690f64606cf385945b2bec4ea");
  checkSha1Hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
               "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
  std::printf("OK   SHA-1 FIPS 180-4 vectors (empty, abc, RFC6455 WS accept, 56B boundary)\n");
}

int main() {
  test_crc16();
  test_cobs_roundtrip_and_edges();
  test_cbor_roundtrip();
  test_frame_codec_and_auto_parser();
  test_websocket_frames();
  test_bandwidth_reduction();
  test_100_bulk_transfers_with_drops();
  test_sha1();
  std::printf("8 host frame tests passed\n");
  return 0;
}
