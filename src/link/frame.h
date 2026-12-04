// ============================================================
//  frame.h — Multiplexed Binary Framing (COBS + CRC16-CCITT + CBOR)
//  plus RFC 6455 WebSocket frame helpers and USB auto-detect parser.
//  Zero Arduino dependencies: shared by ESP32-S3 firmware and host tests.
// ============================================================
#pragma once
#include <stddef.h>
#include <stdint.h>

static constexpr uint8_t FRAME_PROTO_VER = 2;
static constexpr size_t  FRAME_MAX_PAYLOAD = 12288;
static constexpr size_t  FRAME_MAX_ENCODED = 12400;

enum FrameChannel : uint8_t {
  CH_TELEMETRY  = 0x01,
  CH_RPC        = 0x02,
  CH_BULK_ASSET = 0x03,
  CH_HOST_MON   = 0x04,
  CH_CTRL       = 0x05,
};

enum FrameFlags : uint8_t {
  FF_NONE      = 0x00,
  FF_DROPPABLE = 0x01,
  FF_ACK_REQ   = 0x02,
  FF_IS_RESP   = 0x04,
  FF_BINARY    = 0x08,
};

enum TelemetryKind : uint8_t {
  TEL_JSON     = 0,
  TEL_SND      = 1,
  TEL_SUB_SPEC = 2,
};

enum BulkKind : uint8_t {
  BULK_REQ  = 0,
  BULK_META = 1,
  BULK_DATA = 2,
  BULK_ACK  = 3,
  BULK_NACK = 4,
  BULK_END  = 5,
};

enum HostMonKind : uint8_t {
  HM_PC    = 1,
  HM_VOL   = 2,
  HM_MEDIA = 3,
  HM_AUDIO = 4,
  HM_CITY  = 5,
  HM_TLE   = 6,
  HM_KEY   = 10,
  HM_AUD   = 11,
};

enum CtrlKind : uint8_t {
  CTRL_HELLO = 1,
  CTRL_WANT  = 2,
  CTRL_HINT  = 3,
  CTRL_PING  = 4,
  CTRL_PONG  = 5,
};

struct FrameHeader {
  uint8_t  channel;
  uint8_t  flags;
  uint16_t seq;
};

// CRC16-CCITT (FALSE): poly 0x1021, init 0xFFFF, "123456789" -> 0x29B1
uint16_t crc16Ccitt(const uint8_t* data, size_t len);

// COBS encode/decode. Returns encoded/decoded length, or 0 on error/overflow.
size_t cobsEncode(const uint8_t* src, size_t len, uint8_t* dst, size_t dstCap);
size_t cobsDecode(const uint8_t* src, size_t len, uint8_t* dst, size_t dstCap);

// Wire format: [0x00][COBS(channel:u8 | flags:u8 | seq:u16_le | payload | crc16:u16_le)][0x00]
// Streaming COBS encoding across header+payload+crc without a second 12 KB copy buffer.
size_t frameEncode(uint8_t channel, uint8_t flags, uint16_t seq,
                   const uint8_t* payload, size_t payloadLen,
                   uint8_t* out, size_t outCap, bool leadingZero = true);

// Decode a COBS-encoded frame body (without 0x00 delimiters).
bool frameDecodeRaw(const uint8_t* cobsData, size_t cobsLen,
                    FrameHeader& hdrOut, uint8_t* payloadOut,
                    size_t payloadCap, size_t& payloadLenOut);

// Minimal RFC 8949 CBOR writer (caller-owned buffer, zero heap)
class CborWriter {
 public:
  CborWriter(uint8_t* buf, size_t cap) : m_buf(buf), m_cap(cap), m_pos(0), m_ok(buf != nullptr) {}

  bool   ok() const   { return m_ok; }
  size_t size() const { return m_pos; }

  bool writeUint(uint64_t v);
  bool writeInt(int64_t v);
  bool writeBytes(const uint8_t* data, size_t len);
  bool writeText(const char* s, size_t len);
  bool writeText(const char* s);
  bool writeArray(size_t count);
  bool writeMap(size_t count);
  bool writeBool(bool v);
  bool writeNull();
  bool writeFloat32(float v);

 private:
  bool writeHead(uint8_t major, uint64_t val);
  bool writeRaw(const uint8_t* p, size_t n);

  uint8_t* m_buf;
  size_t   m_cap;
  size_t   m_pos;
  bool     m_ok;
};

// Minimal RFC 8949 CBOR reader (caller-owned buffer, zero heap)
class CborReader {
 public:
  CborReader(const uint8_t* buf, size_t len) : m_buf(buf), m_len(len), m_pos(0) {}

  bool    eof() const       { return m_pos >= m_len; }
  size_t  remaining() const { return m_pos < m_len ? m_len - m_pos : 0; }
  uint8_t peekMajor() const { return eof() ? 0xFF : (uint8_t)(m_buf[m_pos] >> 5); }

  bool readUint(uint64_t& out);
  bool readInt(int64_t& out);
  bool readBytes(const uint8_t*& out, size_t& lenOut);
  bool readText(const char*& out, size_t& lenOut);
  bool readArray(size_t& countOut);
  bool readMap(size_t& countOut);
  bool readBool(bool& out);
  bool readFloat(double& out);
  bool skip(int maxDepth = 8);

 private:
  bool readHead(uint8_t& majorOut, uint64_t& valOut);

  const uint8_t* m_buf;
  size_t         m_len;
  size_t         m_pos;
};

// Incremental USB stream splitter: auto-detects legacy ASCII lines vs COBS binary frames
class AutoLinkParser {
 public:
  typedef void (*LineCb)(char* line, void* ctx);
  typedef void (*FrameCb)(const FrameHeader& hdr, const uint8_t* payload, size_t len, void* ctx);

  void init(uint8_t* rxBuf, size_t rxCap, uint8_t* decBuf, size_t decCap);
  void reset();
  void feed(const uint8_t* data, size_t len, LineCb onLine, FrameCb onFrame, void* ctx);

  uint32_t framesOk() const   { return m_framesOk; }
  uint32_t crcErrors() const  { return m_crcErrors; }
  uint32_t cobsErrors() const { return m_cobsErrors; }

 private:
  enum State : uint8_t {
    ST_IDLE = 0,
    ST_TEXT,
    ST_TEXT_DISCARD,
    ST_BIN,
    ST_BIN_DISCARD,
  };

  uint8_t* m_rx = nullptr;
  size_t   m_rxCap = 0;
  size_t   m_rxLen = 0;
  uint8_t* m_dec = nullptr;
  size_t   m_decCap = 0;
  State    m_state = ST_IDLE;
  uint32_t m_framesOk = 0;
  uint32_t m_crcErrors = 0;
  uint32_t m_cobsErrors = 0;
};

// RFC 6455 WebSocket frame helpers (unmasked server->client encode, masked client->server decode)
enum WsParseRes : int8_t {
  WS_NEED_MORE = 0,
  WS_OK        = 1,
  WS_ERR       = -1,
};

size_t wsEncodeFrame(uint8_t opcode, const uint8_t* payload, size_t len,
                     uint8_t* out, size_t outCap);

WsParseRes wsDecodeClientFrame(uint8_t* buf, size_t bufLen,
                               uint8_t& opcodeOut,
                               const uint8_t*& payloadOut,
                               size_t& payloadLenOut,
                               size_t& consumedOut,
                               size_t maxPayload = FRAME_MAX_PAYLOAD);

// Self-contained FIPS 180-4 SHA-1 digest (used for RFC 6455 Sec-WebSocket-Accept)
void sha1Compute(const uint8_t* data, size_t len, uint8_t out[20]);
