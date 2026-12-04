// ============================================================
//  frame.cpp — COBS, CRC16-CCITT, CBOR, AutoLinkParser, WebSocket framing.
// ============================================================
#include "link/frame.h"
#include <string.h>

static uint16_t crc16Update(uint16_t crc, const uint8_t* data, size_t len) {
  for (size_t i = 0; i < len; i++) {
    crc ^= (uint16_t)data[i] << 8;
    for (int b = 0; b < 8; b++) {
      crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
    }
  }
  return crc;
}

uint16_t crc16Ccitt(const uint8_t* data, size_t len) {
  if (!data && len) return 0xFFFF;
  return crc16Update(0xFFFF, data, len);
}

size_t cobsEncode(const uint8_t* src, size_t len, uint8_t* dst, size_t dstCap) {
  if (!dst || dstCap == 0) return 0;
  if (!src && len) return 0;

  size_t readIdx = 0;
  size_t writeIdx = 1;
  size_t codeIdx = 0;
  uint8_t code = 1;

  while (readIdx < len) {
    uint8_t b = src[readIdx++];
    if (b == 0) {
      if (codeIdx >= dstCap) return 0;
      dst[codeIdx] = code;
      codeIdx = writeIdx++;
      if (writeIdx > dstCap) return 0;
      code = 1;
    } else {
      if (writeIdx >= dstCap) return 0;
      dst[writeIdx++] = b;
      code++;
      if (code == 0xFF) {
        if (codeIdx >= dstCap) return 0;
        dst[codeIdx] = code;
        codeIdx = writeIdx++;
        if (writeIdx > dstCap) return 0;
        code = 1;
      }
    }
  }
  if (codeIdx >= dstCap) return 0;
  dst[codeIdx] = code;
  return writeIdx;
}

size_t cobsDecode(const uint8_t* src, size_t len, uint8_t* dst, size_t dstCap) {
  if (!src || !dst || len == 0) return 0;

  size_t readIdx = 0;
  size_t writeIdx = 0;

  while (readIdx < len) {
    uint8_t code = src[readIdx++];
    if (code == 0) return 0;
    size_t copyLen = (size_t)(code - 1);
    if (readIdx + copyLen > len) return 0;
    if (writeIdx + copyLen > dstCap) return 0;
    for (size_t i = 0; i < copyLen; i++) {
      uint8_t b = src[readIdx++];
      if (b == 0) return 0;
      dst[writeIdx++] = b;
    }
    if (code < 0xFF && readIdx < len) {
      if (writeIdx >= dstCap) return 0;
      dst[writeIdx++] = 0;
    }
  }
  return writeIdx;
}

size_t frameEncode(uint8_t channel, uint8_t flags, uint16_t seq,
                   const uint8_t* payload, size_t payloadLen,
                   uint8_t* out, size_t outCap, bool leadingZero) {
  if (!out) return 0;
  if (payloadLen > FRAME_MAX_PAYLOAD) return 0;
  if (!payload && payloadLen) return 0;

  uint8_t hdr[4] = {
    channel,
    flags,
    (uint8_t)(seq & 0xFF),
    (uint8_t)((seq >> 8) & 0xFF),
  };
  uint16_t crc = crc16Update(0xFFFF, hdr, sizeof(hdr));
  if (payloadLen) crc = crc16Update(crc, payload, payloadLen);
  uint8_t crcBuf[2] = {
    (uint8_t)(crc & 0xFF),
    (uint8_t)((crc >> 8) & 0xFF),
  };

  size_t pos = 0;
  if (leadingZero) {
    if (pos >= outCap) return 0;
    out[pos++] = 0x00;
  }

  size_t codeIdx = pos++;
  if (pos > outCap) return 0;
  uint8_t code = 1;

  auto feedSeg = [&](const uint8_t* seg, size_t n) -> bool {
    for (size_t i = 0; i < n; i++) {
      uint8_t b = seg[i];
      if (b == 0) {
        if (codeIdx >= outCap) return false;
        out[codeIdx] = code;
        codeIdx = pos++;
        if (pos > outCap) return false;
        code = 1;
      } else {
        if (pos >= outCap) return false;
        out[pos++] = b;
        code++;
        if (code == 0xFF) {
          if (codeIdx >= outCap) return false;
          out[codeIdx] = code;
          codeIdx = pos++;
          if (pos > outCap) return false;
          code = 1;
        }
      }
    }
    return true;
  };

  if (!feedSeg(hdr, sizeof(hdr))) return 0;
  if (payloadLen && !feedSeg(payload, payloadLen)) return 0;
  if (!feedSeg(crcBuf, sizeof(crcBuf))) return 0;

  if (codeIdx >= outCap) return 0;
  out[codeIdx] = code;
  if (pos >= outCap) return 0;
  out[pos++] = 0x00;
  return pos;
}

static int frameDecodeDetailed(const uint8_t* cobsData, size_t cobsLen,
                               FrameHeader& hdrOut, uint8_t* payloadOut,
                               size_t payloadCap, size_t& payloadLenOut) {
  if (!cobsData || cobsLen == 0 || !payloadOut) return -1;
  // Minimum raw frame is 4 (header) + 2 (crc16) = 6 bytes.
  // payloadOut needs to temporarily hold header + payload + crc, OR we decode into payloadOut
  // only if payloadCap >= 6, wait: what if caller passed payloadCap == payloadLen?
  // Wait: to avoid stack allocation of 12 KB, decode directly into payloadOut if payloadCap >= cobsLen,
  // otherwise fail. Let's check: callers pass decBuf of size FRAME_MAX_PAYLOAD + 16, or we can
  // handle smaller payloadCap cleanly with a small stack buffer when cobsLen <= 512.
  uint8_t smallBuf[512];
  uint8_t* raw = payloadOut;
  size_t rawCap = payloadCap;
  bool usedSmall = false;
  if (cobsLen <= sizeof(smallBuf)) {
    raw = smallBuf;
    rawCap = sizeof(smallBuf);
    usedSmall = true;
  }

  size_t rawLen = cobsDecode(cobsData, cobsLen, raw, rawCap);
  if (rawLen < 6) return -1;

  size_t pLen = rawLen - 6;
  if (pLen > payloadCap) return -1;

  uint16_t wantCrc = (uint16_t)raw[rawLen - 2] | ((uint16_t)raw[rawLen - 1] << 8);
  uint16_t gotCrc = crc16Ccitt(raw, rawLen - 2);
  if (wantCrc != gotCrc) return -2;

  hdrOut.channel = raw[0];
  hdrOut.flags   = raw[1];
  hdrOut.seq     = (uint16_t)raw[2] | ((uint16_t)raw[3] << 8);
  payloadLenOut  = pLen;

  if (pLen > 0) {
    if (usedSmall) {
      memcpy(payloadOut, raw + 4, pLen);
    } else {
      memmove(payloadOut, raw + 4, pLen);
    }
  }
  return 0;
}

bool frameDecodeRaw(const uint8_t* cobsData, size_t cobsLen,
                    FrameHeader& hdrOut, uint8_t* payloadOut,
                    size_t payloadCap, size_t& payloadLenOut) {
  return frameDecodeDetailed(cobsData, cobsLen, hdrOut, payloadOut, payloadCap, payloadLenOut) == 0;
}

// ============================================================
//  CborWriter
// ============================================================
bool CborWriter::writeRaw(const uint8_t* p, size_t n) {
  if (!m_ok || m_pos + n > m_cap) {
    m_ok = false;
    return false;
  }
  if (n) memcpy(m_buf + m_pos, p, n);
  m_pos += n;
  return true;
}

bool CborWriter::writeHead(uint8_t major, uint64_t val) {
  if (!m_ok) return false;
  uint8_t m = (uint8_t)(major << 5);
  if (val < 24) {
    uint8_t b = (uint8_t)(m | val);
    return writeRaw(&b, 1);
  }
  if (val <= 0xFF) {
    uint8_t b[2] = { (uint8_t)(m | 24), (uint8_t)val };
    return writeRaw(b, 2);
  }
  if (val <= 0xFFFF) {
    uint8_t b[3] = { (uint8_t)(m | 25), (uint8_t)(val >> 8), (uint8_t)val };
    return writeRaw(b, 3);
  }
  if (val <= 0xFFFFFFFFULL) {
    uint8_t b[5] = {
      (uint8_t)(m | 26),
      (uint8_t)(val >> 24), (uint8_t)(val >> 16), (uint8_t)(val >> 8), (uint8_t)val
    };
    return writeRaw(b, 5);
  }
  uint8_t b[9] = {
    (uint8_t)(m | 27),
    (uint8_t)(val >> 56), (uint8_t)(val >> 48), (uint8_t)(val >> 40), (uint8_t)(val >> 32),
    (uint8_t)(val >> 24), (uint8_t)(val >> 16), (uint8_t)(val >> 8),  (uint8_t)val
  };
  return writeRaw(b, 9);
}

bool CborWriter::writeUint(uint64_t v) { return writeHead(0, v); }

bool CborWriter::writeInt(int64_t v) {
  if (v >= 0) return writeHead(0, (uint64_t)v);
  uint64_t mag = (uint64_t)(-(v + 1));
  return writeHead(1, mag);
}

bool CborWriter::writeBytes(const uint8_t* data, size_t len) {
  if (!data && len) { m_ok = false; return false; }
  return writeHead(2, len) && writeRaw(data, len);
}

bool CborWriter::writeText(const char* s, size_t len) {
  if (!s && len) { m_ok = false; return false; }
  return writeHead(3, len) && writeRaw((const uint8_t*)s, len);
}

bool CborWriter::writeText(const char* s) {
  if (!s) return writeText("", 0);
  return writeText(s, strlen(s));
}

bool CborWriter::writeArray(size_t count) { return writeHead(4, count); }
bool CborWriter::writeMap(size_t count)   { return writeHead(5, count); }

bool CborWriter::writeBool(bool v) {
  uint8_t b = v ? 0xF5 : 0xF4;
  return writeRaw(&b, 1);
}

bool CborWriter::writeNull() {
  uint8_t b = 0xF6;
  return writeRaw(&b, 1);
}

bool CborWriter::writeFloat32(float v) {
  uint32_t u = 0;
  memcpy(&u, &v, 4);
  uint8_t b[5] = {
    0xFA,
    (uint8_t)(u >> 24), (uint8_t)(u >> 16), (uint8_t)(u >> 8), (uint8_t)u
  };
  return writeRaw(b, 5);
}

// ============================================================
//  CborReader
// ============================================================
bool CborReader::readHead(uint8_t& majorOut, uint64_t& valOut) {
  if (!m_buf || m_pos >= m_len) return false;
  uint8_t ib = m_buf[m_pos++];
  majorOut = (uint8_t)(ib >> 5);
  uint8_t ai = (uint8_t)(ib & 0x1F);
  if (ai < 24) {
    valOut = ai;
    return true;
  }
  if (ai == 24) {
    if (m_pos + 1 > m_len) return false;
    valOut = m_buf[m_pos++];
    return true;
  }
  if (ai == 25) {
    if (m_pos + 2 > m_len) return false;
    valOut = ((uint64_t)m_buf[m_pos] << 8) | m_buf[m_pos + 1];
    m_pos += 2;
    return true;
  }
  if (ai == 26) {
    if (m_pos + 4 > m_len) return false;
    valOut = ((uint64_t)m_buf[m_pos] << 24) | ((uint64_t)m_buf[m_pos + 1] << 16) |
             ((uint64_t)m_buf[m_pos + 2] << 8) | m_buf[m_pos + 3];
    m_pos += 4;
    return true;
  }
  if (ai == 27) {
    if (m_pos + 8 > m_len) return false;
    valOut = ((uint64_t)m_buf[m_pos] << 56) | ((uint64_t)m_buf[m_pos + 1] << 48) |
             ((uint64_t)m_buf[m_pos + 2] << 40) | ((uint64_t)m_buf[m_pos + 3] << 32) |
             ((uint64_t)m_buf[m_pos + 4] << 24) | ((uint64_t)m_buf[m_pos + 5] << 16) |
             ((uint64_t)m_buf[m_pos + 6] << 8)  | m_buf[m_pos + 7];
    m_pos += 8;
    return true;
  }
  return false;
}

bool CborReader::readUint(uint64_t& out) {
  size_t saved = m_pos;
  uint8_t maj = 0; uint64_t val = 0;
  if (!readHead(maj, val) || maj != 0) { m_pos = saved; return false; }
  out = val;
  return true;
}

bool CborReader::readInt(int64_t& out) {
  size_t saved = m_pos;
  uint8_t maj = 0; uint64_t val = 0;
  if (!readHead(maj, val)) { m_pos = saved; return false; }
  if (maj == 0) {
    if (val > 0x7FFFFFFFFFFFFFFFULL) { m_pos = saved; return false; }
    out = (int64_t)val;
    return true;
  }
  if (maj == 1) {
    if (val > 0x7FFFFFFFFFFFFFFFULL) { m_pos = saved; return false; }
    out = -1 - (int64_t)val;
    return true;
  }
  m_pos = saved;
  return false;
}

bool CborReader::readBytes(const uint8_t*& out, size_t& lenOut) {
  size_t saved = m_pos;
  uint8_t maj = 0; uint64_t val = 0;
  if (!readHead(maj, val) || maj != 2 || val > m_len - m_pos) { m_pos = saved; return false; }
  out = m_buf + m_pos;
  lenOut = (size_t)val;
  m_pos += lenOut;
  return true;
}

bool CborReader::readText(const char*& out, size_t& lenOut) {
  size_t saved = m_pos;
  uint8_t maj = 0; uint64_t val = 0;
  if (!readHead(maj, val) || maj != 3 || val > m_len - m_pos) { m_pos = saved; return false; }
  out = (const char*)(m_buf + m_pos);
  lenOut = (size_t)val;
  m_pos += lenOut;
  return true;
}

bool CborReader::readArray(size_t& countOut) {
  size_t saved = m_pos;
  uint8_t maj = 0; uint64_t val = 0;
  if (!readHead(maj, val) || maj != 4) { m_pos = saved; return false; }
  countOut = (size_t)val;
  return true;
}

bool CborReader::readMap(size_t& countOut) {
  size_t saved = m_pos;
  uint8_t maj = 0; uint64_t val = 0;
  if (!readHead(maj, val) || maj != 5) { m_pos = saved; return false; }
  countOut = (size_t)val;
  return true;
}

bool CborReader::readBool(bool& out) {
  if (!m_buf || m_pos >= m_len) return false;
  uint8_t b = m_buf[m_pos];
  if (b == 0xF4) { out = false; m_pos++; return true; }
  if (b == 0xF5) { out = true;  m_pos++; return true; }
  return false;
}

static double decodeFloat16(uint16_t h) {
  uint32_t s = (uint32_t)(h >> 15) & 1;
  uint32_t e = (uint32_t)(h >> 10) & 0x1F;
  uint32_t f = (uint32_t)h & 0x3FF;
  double val;
  if (e == 0) {
    val = (double)f * (1.0 / (double)(1 << 24));
  } else if (e == 31) {
    val = f ? (0.0 / 0.0) : (1.0 / 0.0);
  } else {
    uint32_t u = (s << 31) | ((e + 112) << 23) | (f << 13);
    float fv = 0.0f;
    memcpy(&fv, &u, 4);
    return (double)fv;
  }
  return s ? -val : val;
}

bool CborReader::readFloat(double& out) {
  if (!m_buf || m_pos >= m_len) return false;
  uint8_t ib = m_buf[m_pos];
  uint8_t maj = (uint8_t)(ib >> 5);
  uint8_t ai = (uint8_t)(ib & 0x1F);
  if (maj == 0 || maj == 1) {
    int64_t iv = 0;
    if (!readInt(iv)) return false;
    out = (double)iv;
    return true;
  }
  if (maj != 7) return false;
  if (ai == 25) {
    if (m_pos + 3 > m_len) return false;
    uint16_t h = ((uint16_t)m_buf[m_pos + 1] << 8) | m_buf[m_pos + 2];
    m_pos += 3;
    out = decodeFloat16(h);
    return true;
  }
  if (ai == 26) {
    if (m_pos + 5 > m_len) return false;
    uint32_t u = ((uint32_t)m_buf[m_pos + 1] << 24) | ((uint32_t)m_buf[m_pos + 2] << 16) |
                 ((uint32_t)m_buf[m_pos + 3] << 8)  | m_buf[m_pos + 4];
    float fv = 0.0f;
    memcpy(&fv, &u, 4);
    m_pos += 5;
    out = (double)fv;
    return true;
  }
  if (ai == 27) {
    if (m_pos + 9 > m_len) return false;
    uint64_t u = ((uint64_t)m_buf[m_pos + 1] << 56) | ((uint64_t)m_buf[m_pos + 2] << 48) |
                 ((uint64_t)m_buf[m_pos + 3] << 40) | ((uint64_t)m_buf[m_pos + 4] << 32) |
                 ((uint64_t)m_buf[m_pos + 5] << 24) | ((uint64_t)m_buf[m_pos + 6] << 16) |
                 ((uint64_t)m_buf[m_pos + 7] << 8)  | m_buf[m_pos + 8];
    double dv = 0.0;
    memcpy(&dv, &u, 8);
    m_pos += 9;
    out = dv;
    return true;
  }
  return false;
}

bool CborReader::skip(int maxDepth) {
  if (maxDepth <= 0) return false;
  uint8_t maj = 0; uint64_t val = 0;
  if (!readHead(maj, val)) return false;
  switch (maj) {
    case 0:
    case 1:
    case 7:
      return true;
    case 2:
    case 3:
      if (val > m_len - m_pos) return false;
      m_pos += (size_t)val;
      return true;
    case 4:
      for (uint64_t i = 0; i < val; i++) {
        if (!skip(maxDepth - 1)) return false;
      }
      return true;
    case 5:
      for (uint64_t i = 0; i < val; i++) {
        if (!skip(maxDepth - 1) || !skip(maxDepth - 1)) return false;
      }
      return true;
    case 6:
      return skip(maxDepth - 1);
    default:
      return false;
  }
}

// ============================================================
//  AutoLinkParser
// ============================================================
void AutoLinkParser::init(uint8_t* rxBuf, size_t rxCap, uint8_t* decBuf, size_t decCap) {
  m_rx = rxBuf;
  m_rxCap = rxCap;
  m_dec = decBuf;
  m_decCap = decCap;
  reset();
}

void AutoLinkParser::reset() {
  m_rxLen = 0;
  m_state = ST_IDLE;
  m_framesOk = 0;
  m_crcErrors = 0;
  m_cobsErrors = 0;
}

void AutoLinkParser::feed(const uint8_t* data, size_t len, LineCb onLine, FrameCb onFrame, void* ctx) {
  if (!data || !m_rx || m_rxCap < 2 || !m_dec || m_decCap < 6) return;
  for (size_t i = 0; i < len; i++) {
    uint8_t b = data[i];
    switch (m_state) {
      case ST_IDLE:
        if (b == 0x00) {
          m_rxLen = 0;
          m_state = ST_BIN;
        } else if (b != '\r' && b != '\n') {
          m_rx[0] = b;
          m_rxLen = 1;
          m_state = ST_TEXT;
        }
        break;

      case ST_TEXT:
        if (b == '\r' || b == '\n') {
          if (m_rxLen > 0) {
            m_rx[m_rxLen] = 0;
            if (onLine) onLine((char*)m_rx, ctx);
          }
          m_rxLen = 0;
          m_state = ST_IDLE;
        } else if (b == 0x00) {
          // Binary sync byte arrived mid-line: abort partial text and enter binary mode
          m_rxLen = 0;
          m_state = ST_BIN;
        } else {
          if (m_rxLen + 1 < m_rxCap && m_rxLen < 1023) {
            m_rx[m_rxLen++] = b;
          } else {
            m_rxLen = 0;
            m_state = ST_TEXT_DISCARD;
          }
        }
        break;

      case ST_TEXT_DISCARD:
        if (b == '\r' || b == '\n') {
          m_rxLen = 0;
          m_state = ST_IDLE;
        } else if (b == 0x00) {
          m_rxLen = 0;
          m_state = ST_BIN;
        }
        break;

      case ST_BIN:
        if (b == 0x00) {
          if (m_rxLen > 0) {
            FrameHeader hdr{};
            size_t pLen = 0;
            int rc = frameDecodeDetailed(m_rx, m_rxLen, hdr, m_dec, m_decCap, pLen);
            if (rc == 0) {
              m_framesOk++;
              if (onFrame) onFrame(hdr, m_dec, pLen, ctx);
              m_rxLen = 0;
              m_state = ST_IDLE;
            } else {
              if (rc == -2) m_crcErrors++;
              else m_cobsErrors++;
              // Keep ST_BIN so a leading 0x00 of the immediately following frame
              // can still delimit the next valid COBS frame cleanly.
              m_rxLen = 0;
            }
          }
          // If m_rxLen == 0, stay in ST_BIN (handles consecutive 0x00 delimiters)
        } else {
          if (m_rxLen < m_rxCap) {
            m_rx[m_rxLen++] = b;
          } else {
            m_rxLen = 0;
            m_cobsErrors++;
            m_state = ST_BIN_DISCARD;
          }
        }
        break;

      case ST_BIN_DISCARD:
        if (b == 0x00) {
          m_rxLen = 0;
          m_state = ST_BIN;
        }
        break;
    }
  }
}

// ============================================================
//  RFC 6455 WebSocket Frame Helpers
// ============================================================
size_t wsEncodeFrame(uint8_t opcode, const uint8_t* payload, size_t len,
                     uint8_t* out, size_t outCap) {
  if (!out) return 0;
  if (!payload && len) return 0;
  if (len > 65535) return 0;

  size_t hdrLen = (len < 126) ? 2 : 4;
  if (hdrLen + len > outCap) return 0;

  out[0] = (uint8_t)(0x80 | (opcode & 0x0F));
  if (len < 126) {
    out[1] = (uint8_t)len;
  } else {
    out[1] = 126;
    out[2] = (uint8_t)(len >> 8);
    out[3] = (uint8_t)(len & 0xFF);
  }
  if (len) memcpy(out + hdrLen, payload, len);
  return hdrLen + len;
}

WsParseRes wsDecodeClientFrame(uint8_t* buf, size_t bufLen,
                               uint8_t& opcodeOut,
                               const uint8_t*& payloadOut,
                               size_t& payloadLenOut,
                               size_t& consumedOut,
                               size_t maxPayload) {
  if (!buf || bufLen < 2) return WS_NEED_MORE;
  uint8_t b0 = buf[0];
  uint8_t b1 = buf[1];
  bool fin = (b0 & 0x80) != 0;
  uint8_t rsv = (b0 & 0x70);
  uint8_t opcode = (uint8_t)(b0 & 0x0F);
  bool masked = (b1 & 0x80) != 0;
  uint64_t plen = (uint64_t)(b1 & 0x7F);

  if (rsv != 0 || !fin || !masked) return WS_ERR;

  size_t pos = 2;
  if (plen == 126) {
    if (bufLen < pos + 2) return WS_NEED_MORE;
    plen = ((uint64_t)buf[pos] << 8) | buf[pos + 1];
    pos += 2;
  } else if (plen == 127) {
    if (bufLen < pos + 8) return WS_NEED_MORE;
    plen = 0;
    for (int i = 0; i < 8; i++) plen = (plen << 8) | buf[pos + i];
    pos += 8;
  }

  if (plen > maxPayload) return WS_ERR;
  if (bufLen < pos + 4 + (size_t)plen) return WS_NEED_MORE;

  const uint8_t* mask = buf + pos;
  pos += 4;
  uint8_t* data = buf + pos;
  for (size_t i = 0; i < (size_t)plen; i++) {
    data[i] ^= mask[i & 3];
  }

  opcodeOut = opcode;
  payloadOut = data;
  payloadLenOut = (size_t)plen;
  consumedOut = pos + (size_t)plen;
  return WS_OK;
}

static inline uint32_t rol32(uint32_t v, unsigned n) {
  return (v << n) | (v >> (32u - n));
}

static void sha1ProcessBlock(uint32_t h[5], const uint8_t blk[64]) {
  uint32_t w[80];
  for (int i = 0; i < 16; i++) {
    int o = i * 4;
    w[i] = ((uint32_t)blk[o] << 24) | ((uint32_t)blk[o + 1] << 16) |
           ((uint32_t)blk[o + 2] << 8) | (uint32_t)blk[o + 3];
  }
  for (int i = 16; i < 80; i++) {
    w[i] = rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
  }

  uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
  for (int i = 0; i < 80; i++) {
    uint32_t f, k;
    if (i < 20)      { f = (b & c) | ((~b) & d);           k = 0x5A827999u; }
    else if (i < 40) { f = b ^ c ^ d;                      k = 0x6ED9EBA1u; }
    else if (i < 60) { f = (b & c) | (b & d) | (c & d);    k = 0x8F1BBCDCu; }
    else             { f = b ^ c ^ d;                      k = 0xCA62C1D6u; }
    uint32_t temp = rol32(a, 5) + f + e + k + w[i];
    e = d; d = c; c = rol32(b, 30); b = a; a = temp;
  }

  h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
}

void sha1Compute(const uint8_t* data, size_t len, uint8_t out[20]) {
  if (!out) return;
  uint32_t h[5] = {
    0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u
  };
  if (!data) len = 0;

  size_t off = 0;
  while (off + 64 <= len) {
    sha1ProcessBlock(h, data + off);
    off += 64;
  }

  uint8_t blk[64];
  size_t rem = len - off;
  memset(blk, 0, sizeof(blk));
  if (rem) memcpy(blk, data + off, rem);
  blk[rem] = 0x80;

  if (rem >= 56) {
    sha1ProcessBlock(h, blk);
    memset(blk, 0, sizeof(blk));
  }

  uint64_t bitLen = ((uint64_t)len) << 3;
  for (int i = 0; i < 8; i++) {
    blk[56 + i] = (uint8_t)((bitLen >> (56 - i * 8)) & 0xFFu);
  }
  sha1ProcessBlock(h, blk);

  for (int i = 0; i < 5; i++) {
    out[i * 4]     = (uint8_t)((h[i] >> 24) & 0xFFu);
    out[i * 4 + 1] = (uint8_t)((h[i] >> 16) & 0xFFu);
    out[i * 4 + 2] = (uint8_t)((h[i] >> 8)  & 0xFFu);
    out[i * 4 + 3] = (uint8_t)(h[i]         & 0xFFu);
  }
}
