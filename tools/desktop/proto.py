# -*- coding: utf-8 -*-
"""TENGEN binary framing protocol: COBS + CRC16-CCITT + CBOR + RFC 6455 WebSocket.
Matches src/link/frame.h / src/link/frame.cpp byte-for-byte. Zero external deps.
"""
import base64
import hashlib
import os
import socket
import struct

PROTO_VER = 2
MAX_PAYLOAD = 12288
MAX_ENCODED = 12400

CH_TELEMETRY = 0x01
CH_RPC = 0x02
CH_BULK_ASSET = 0x03
CH_HOST_MON = 0x04
CH_CTRL = 0x05

FF_NONE = 0x00
FF_DROPPABLE = 0x01
FF_ACK_REQ = 0x02
FF_IS_RESP = 0x04
FF_BINARY = 0x08

TEL_JSON = 0
TEL_SND = 1
TEL_SUB_SPEC = 2

BULK_REQ = 0
BULK_META = 1
BULK_DATA = 2
BULK_ACK = 3
BULK_NACK = 4
BULK_END = 5

HM_PC = 1
HM_VOL = 2
HM_MEDIA = 3
HM_AUDIO = 4
HM_CITY = 5
HM_TLE = 6
HM_KEY = 10
HM_AUD = 11

CTRL_HELLO = 1
CTRL_WANT = 2
CTRL_HINT = 3
CTRL_PING = 4
CTRL_PONG = 5


def _make_crc16_tab():
    tab = []
    for i in range(256):
        c = i << 8
        for _ in range(8):
            c = ((c << 1) ^ 0x1021) & 0xFFFF if (c & 0x8000) else (c << 1) & 0xFFFF
        tab.append(c)
    return tuple(tab)


_CRC16_TAB = _make_crc16_tab()


def crc16_ccitt(data: bytes) -> int:
    crc = 0xFFFF
    tab = _CRC16_TAB
    for b in data:
        crc = ((crc << 8) ^ tab[((crc >> 8) ^ b) & 0xFF]) & 0xFFFF
    return crc


def cobs_encode(data: bytes) -> bytes:
    out = bytearray([0])
    code_idx = 0
    code = 1
    for b in data:
        if b == 0:
            out[code_idx] = code
            code_idx = len(out)
            out.append(0)
            code = 1
        else:
            out.append(b)
            code += 1
            if code == 0xFF:
                out[code_idx] = code
                code_idx = len(out)
                out.append(0)
                code = 1
    out[code_idx] = code
    return bytes(out)


def cobs_decode(data: bytes):
    if not data:
        return None
    out = bytearray()
    i = 0
    n = len(data)
    while i < n:
        code = data[i]
        if code == 0:
            return None
        i += 1
        copy_len = code - 1
        if i + copy_len > n:
            return None
        seg = data[i:i + copy_len]
        if 0 in seg:
            return None
        out.extend(seg)
        i += copy_len
        if code < 0xFF and i < n:
            out.append(0)
    return bytes(out)


def _cbor_head(major: int, val: int) -> bytes:
    m = major << 5
    if val < 24:
        return bytes([m | val])
    if val <= 0xFF:
        return bytes([m | 24, val])
    if val <= 0xFFFF:
        return struct.pack(">BH", m | 25, val)
    if val <= 0xFFFFFFFF:
        return struct.pack(">BI", m | 26, val)
    return struct.pack(">BQ", m | 27, val)


def _cbor_enc_into(obj, out: bytearray):
    if obj is None:
        out.append(0xF6)
    elif isinstance(obj, bool):
        out.append(0xF5 if obj else 0xF4)
    elif isinstance(obj, int):
        if obj >= 0:
            out.extend(_cbor_head(0, obj))
        else:
            out.extend(_cbor_head(1, -1 - obj))
    elif isinstance(obj, float):
        out.append(0xFB)
        out.extend(struct.pack(">d", obj))
    elif isinstance(obj, (bytes, bytearray, memoryview)):
        b = bytes(obj)
        out.extend(_cbor_head(2, len(b)))
        out.extend(b)
    elif isinstance(obj, str):
        b = obj.encode("utf-8")
        out.extend(_cbor_head(3, len(b)))
        out.extend(b)
    elif isinstance(obj, (list, tuple)):
        out.extend(_cbor_head(4, len(obj)))
        for item in obj:
            _cbor_enc_into(item, out)
    elif isinstance(obj, dict):
        out.extend(_cbor_head(5, len(obj)))
        for k, v in obj.items():
            _cbor_enc_into(k, out)
            _cbor_enc_into(v, out)
    else:
        raise TypeError("unsupported CBOR type: %r" % (type(obj),))


def cbor_encode(obj) -> bytes:
    out = bytearray()
    _cbor_enc_into(obj, out)
    return bytes(out)


def _cbor_dec_at(buf: bytes, pos: int):
    if pos >= len(buf):
        raise ValueError("truncated CBOR")
    ib = buf[pos]
    pos += 1
    maj = ib >> 5
    ai = ib & 0x1F

    def read_arg(p):
        if ai < 24:
            return ai, p
        if ai == 24:
            if p + 1 > len(buf):
                raise ValueError("truncated CBOR arg1")
            return buf[p], p + 1
        if ai == 25:
            if p + 2 > len(buf):
                raise ValueError("truncated CBOR arg2")
            return struct.unpack_from(">H", buf, p)[0], p + 2
        if ai == 26:
            if p + 4 > len(buf):
                raise ValueError("truncated CBOR arg4")
            return struct.unpack_from(">I", buf, p)[0], p + 4
        if ai == 27:
            if p + 8 > len(buf):
                raise ValueError("truncated CBOR arg8")
            return struct.unpack_from(">Q", buf, p)[0], p + 8
        raise ValueError("unsupported CBOR ai %d" % ai)

    if maj == 0:
        v, pos = read_arg(pos)
        return v, pos
    if maj == 1:
        v, pos = read_arg(pos)
        return -1 - v, pos
    if maj == 2:
        n, pos = read_arg(pos)
        if pos + n > len(buf):
            raise ValueError("truncated CBOR bytes")
        return buf[pos:pos + n], pos + n
    if maj == 3:
        n, pos = read_arg(pos)
        if pos + n > len(buf):
            raise ValueError("truncated CBOR text")
        return buf[pos:pos + n].decode("utf-8", "replace"), pos + n
    if maj == 4:
        n, pos = read_arg(pos)
        arr = []
        for _ in range(n):
            v, pos = _cbor_dec_at(buf, pos)
            arr.append(v)
        return arr, pos
    if maj == 5:
        n, pos = read_arg(pos)
        d = {}
        for _ in range(n):
            k, pos = _cbor_dec_at(buf, pos)
            v, pos = _cbor_dec_at(buf, pos)
            d[k] = v
        return d, pos
    if maj == 6:
        _, pos = read_arg(pos)
        return _cbor_dec_at(buf, pos)
    if maj == 7:
        if ai == 20:
            return False, pos
        if ai == 21:
            return True, pos
        if ai in (22, 23):
            return None, pos
        if ai == 25:
            if pos + 2 > len(buf):
                raise ValueError("truncated CBOR f16")
            return struct.unpack_from(">e", buf, pos)[0], pos + 2
        if ai == 26:
            if pos + 4 > len(buf):
                raise ValueError("truncated CBOR f32")
            return struct.unpack_from(">f", buf, pos)[0], pos + 4
        if ai == 27:
            if pos + 8 > len(buf):
                raise ValueError("truncated CBOR f64")
            return struct.unpack_from(">d", buf, pos)[0], pos + 8
        raise ValueError("unsupported CBOR simple %d" % ai)
    raise ValueError("invalid CBOR major %d" % maj)


def cbor_decode(data: bytes):
    val, pos = _cbor_dec_at(data, 0)
    if pos != len(data):
        raise ValueError("trailing CBOR bytes")
    return val


def encode_frame(chan: int, flags: int, seq: int, obj, leading_zero: bool = True) -> bytes:
    payload = obj if isinstance(obj, (bytes, bytearray)) else cbor_encode(obj)
    if len(payload) > MAX_PAYLOAD:
        raise ValueError("payload too large: %d" % len(payload))
    hdr = struct.pack("<BBH", chan & 0xFF, flags & 0xFF, seq & 0xFFFF)
    body = hdr + payload
    crc = crc16_ccitt(body)
    raw = body + struct.pack("<H", crc)
    enc = cobs_encode(raw)
    return (b"\x00" + enc + b"\x00") if leading_zero else (enc + b"\x00")


def decode_frame(cobs_bytes: bytes):
    raw = cobs_decode(cobs_bytes)
    if raw is None or len(raw) < 6:
        return None
    want_crc = struct.unpack_from("<H", raw, len(raw) - 2)[0]
    if crc16_ccitt(raw[:-2]) != want_crc:
        return None
    chan, flags, seq = struct.unpack_from("<BBH", raw, 0)
    payload = raw[4:-2]
    try:
        obj = cbor_decode(payload) if payload else None
    except Exception:
        return None
    return chan, flags, seq, obj


class AutoStreamSplitter:
    """Incremental USB stream parser: auto-detects ASCII text lines vs COBS binary frames."""
    _IDLE = 0
    _TEXT = 1
    _TEXT_DISCARD = 2
    _BIN = 3
    _BIN_DISCARD = 4

    def __init__(self, max_text=262144, max_bin=MAX_ENCODED):
        self.max_text = max_text
        self.max_bin = max_bin
        self.state = self._IDLE
        self.buf = bytearray()
        self.frames_ok = 0
        self.frame_errs = 0

    def feed(self, data: bytes):
        out = []
        for b in data:
            st = self.state
            if st == self._IDLE:
                if b == 0:
                    self.buf.clear()
                    self.state = self._BIN
                elif b not in (10, 13):
                    self.buf.clear()
                    self.buf.append(b)
                    self.state = self._TEXT
            elif st == self._TEXT:
                if b in (10, 13):
                    if self.buf:
                        line = bytes(self.buf).decode("utf-8", "replace").rstrip("\r")
                        if line:
                            out.append(("line", line))
                    self.buf.clear()
                    self.state = self._IDLE
                elif b == 0:
                    self.buf.clear()
                    self.state = self._BIN
                else:
                    if len(self.buf) < self.max_text:
                        self.buf.append(b)
                    else:
                        self.buf.clear()
                        self.state = self._TEXT_DISCARD
            elif st == self._TEXT_DISCARD:
                if b in (10, 13):
                    self.buf.clear()
                    self.state = self._IDLE
                elif b == 0:
                    self.buf.clear()
                    self.state = self._BIN
            elif st == self._BIN:
                if b == 0:
                    if self.buf:
                        res = decode_frame(bytes(self.buf))
                        self.buf.clear()
                        if res is not None:
                            self.frames_ok += 1
                            out.append(("frame", res))
                            self.state = self._IDLE
                        else:
                            self.frame_errs += 1
                else:
                    if len(self.buf) < self.max_bin:
                        self.buf.append(b)
                    else:
                        self.buf.clear()
                        self.frame_errs += 1
                        self.state = self._BIN_DISCARD
            elif st == self._BIN_DISCARD:
                if b == 0:
                    self.buf.clear()
                    self.state = self._BIN
        return out


class WsClient:
    """Minimal stdlib RFC 6455 binary WebSocket client."""
    _GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"

    def __init__(self):
        self.sock = None
        self._buf = bytearray()

    def connect(self, host: str, port: int = 80, path: str = "/ws", timeout: float = 5.0):
        s = socket.create_connection((host, port), timeout=timeout)
        s.settimeout(timeout)
        try:
            s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        except Exception:
            pass
        key = base64.b64encode(os.urandom(16)).decode("ascii")
        req = (
            "GET %s HTTP/1.1\r\n"
            "Host: %s:%d\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            "Sec-WebSocket-Key: %s\r\n"
            "Sec-WebSocket-Version: 13\r\n"
            "Origin: http://%s\r\n\r\n" % (path, host, port, key, host)
        )
        s.sendall(req.encode("ascii"))
        raw = bytearray()
        while b"\r\n\r\n" not in raw:
            chunk = s.recv(4096)
            if not chunk:
                s.close()
                raise ConnectionError("EOF during WS handshake")
            raw.extend(chunk)
            if len(raw) > 8192:
                s.close()
                raise ValueError("WS handshake header too large")
        head, rest = bytes(raw).split(b"\r\n\r\n", 1)
        lines = head.decode("latin1").split("\r\n")
        if " 101 " not in lines[0]:
            s.close()
            raise ConnectionError("WS upgrade rejected: %s" % lines[0])
        want_acc = base64.b64encode(hashlib.sha1((key + self._GUID).encode("ascii")).digest()).decode("ascii")
        hdrs = {}
        for ln in lines[1:]:
            if ":" in ln:
                k, v = ln.split(":", 1)
                hdrs[k.strip().lower()] = v.strip()
        if hdrs.get("sec-websocket-accept") != want_acc:
            s.close()
            raise ConnectionError("WS accept mismatch")
        self.sock = s
        self._buf = bytearray(rest)

    def _send_frame(self, opcode: int, payload: bytes):
        if self.sock is None:
            raise ConnectionError("WS closed")
        mask = os.urandom(4)
        n = len(payload)
        hdr = bytearray([0x80 | (opcode & 0x0F)])
        if n < 126:
            hdr.append(0x80 | n)
        elif n <= 65535:
            hdr.append(0x80 | 126)
            hdr.extend(struct.pack(">H", n))
        else:
            hdr.append(0x80 | 127)
            hdr.extend(struct.pack(">Q", n))
        hdr.extend(mask)
        masked = bytes(payload[i] ^ mask[i & 3] for i in range(n))
        self.sock.sendall(bytes(hdr) + masked)

    def send_binary(self, payload: bytes):
        self._send_frame(0x02, payload)

    def send_pong(self, payload: bytes = b""):
        self._send_frame(0x0A, payload)

    def send_close(self):
        try:
            self._send_frame(0x08, b"")
        except Exception:
            pass

    def _read_exact(self, n: int) -> bytes:
        while len(self._buf) < n:
            chunk = self.sock.recv(max(4096, n - len(self._buf)))
            if not chunk:
                raise EOFError("WS EOF")
            self._buf.extend(chunk)
        out = bytes(self._buf[:n])
        del self._buf[:n]
        return out

    def recv_frame(self, timeout: float = 5.0):
        if self.sock is None:
            return None
        self.sock.settimeout(timeout)
        frag_op = None
        frag_buf = bytearray()
        while True:
            b0, b1 = self._read_exact(2)
            fin = (b0 & 0x80) != 0
            op = b0 & 0x0F
            masked = (b1 & 0x80) != 0
            plen = b1 & 0x7F
            if plen == 126:
                plen = struct.unpack(">H", self._read_exact(2))[0]
            elif plen == 127:
                plen = struct.unpack(">Q", self._read_exact(8))[0]
            mask = self._read_exact(4) if masked else None
            data = self._read_exact(plen)
            if mask:
                data = bytes(data[i] ^ mask[i & 3] for i in range(plen))
            if op == 0x08:
                return None
            if op == 0x09:
                self.send_pong(data)
                continue
            if op == 0x0A:
                continue
            if op == 0x00:
                if frag_op is None:
                    continue
                frag_buf.extend(data)
                if fin:
                    return frag_op, bytes(frag_buf)
                continue
            if not fin:
                frag_op = op
                frag_buf = bytearray(data)
                continue
            return op, data

    def close(self):
        s = self.sock
        self.sock = None
        if s is not None:
            try:
                s.close()
            except Exception:
                pass
