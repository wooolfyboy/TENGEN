#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Offline unit & integration tests for COBS+CBOR binary framing, bulk asset
transfer reliability (100 consecutive pulls with simulated 64B USB drops),
bandwidth reduction, legacy ASCII fallback, and RFC 6455 WebSocket client.
"""
import base64
import gzip
import hashlib
import json
import os
import queue
import re
import socket
import struct
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
if HERE not in sys.path:
    sys.path.insert(0, HERE)

import proto  # noqa: E402
import transport  # noqa: E402
import overlay  # noqa: E402


def _load_real_tablet_gz():
    dist_gz = os.path.join(ROOT, "tools", "webapp", "dist_fs", "tablet.html.gz")
    manifest_p = os.path.join(ROOT, "tools", "webapp", "dist_fs", "manifest.json")
    if os.path.exists(dist_gz) and os.path.exists(manifest_p):
        with open(dist_gz, "rb") as fh:
            raw = fh.read()
        with open(manifest_p, "r", encoding="utf-8") as fh:
            sha = json.load(fh).get("tabletSha", "")
        return raw, sha
    # Standalone Python-only fallback (~260 KB gzipped HTML) when dist_fs/ is not built yet
    sample = ("<!doctype html><html><body>" + ("TENGEN-TEST-BLOCK-" * 20000) + "</body></html>").encode("utf-8")
    raw = gzip.compress(sample, compresslevel=6, mtime=0)
    sha = hashlib.sha256(sample).hexdigest()
    return raw, sha


class FakeSerialPort:
    """In-memory bidirectional byte pipe mimicking PySerial for Link tests."""
    def __init__(self, on_tx):
        self.on_tx = on_tx
        self.rx_q = queue.Queue()
        self.rx_buf = bytearray()
        self.timeout = 0.2
        self.closed = False

    @property
    def in_waiting(self):
        return len(self.rx_buf)

    def push_rx(self, data: bytes):
        self.rx_q.put(data)

    def read(self, n=1):
        if self.closed:
            raise OSError("closed")
        while not self.rx_buf:
            try:
                chunk = self.rx_q.get(timeout=self.timeout)
                self.rx_buf.extend(chunk)
            except queue.Empty:
                return b""
        take = min(len(self.rx_buf), max(1, n))
        out = bytes(self.rx_buf[:take])
        del self.rx_buf[:take]
        return out

    def write(self, data: bytes):
        if self.closed:
            raise OSError("closed")
        self.on_tx(data)
        return len(data)

    def close(self):
        self.closed = True


def test_proto_primitives():
    assert proto.crc16_ccitt(b"123456789") == 0x29B1
    assert proto.crc16_ccitt(b"123456788") != 0x29B1

    for src in (
        b"",
        b"\x00",
        b"\x00\x00\x00",
        bytes((i % 250) + 1 for i in range(254)),
        bytes((i % 250) + 1 for i in range(255)),
        bytes(0 if i % 13 == 0 else ((i * 29) & 0xFF) | 1 for i in range(600)),
    ):
        enc = proto.cobs_encode(src)
        assert b"\x00" not in enc
        assert proto.cobs_decode(enc) == src
    assert proto.cobs_decode(b"\x03\x11\x00\x01") is None

    sample = [1, -42, True, False, None, 3.5, b"\x00\xff", "привет", {"k": [10, 20]}]
    dec = proto.cbor_decode(proto.cbor_encode(sample))
    assert dec == sample

    # Mixed ASCII + binary + corrupted 64B drop resync
    sp = proto.AutoStreamSplitter()
    f1 = proto.encode_frame(proto.CH_CTRL, 0, 1, [proto.CTRL_HELLO, 2, 7])
    f2 = proto.encode_frame(proto.CH_CTRL, 0, 2, [proto.CTRL_PONG, 99])
    stream = b"@W want=ble\n" + f1 + b"PC cpu=10.0\r\n" + f1[:8] + f2
    items = []
    for off in range(0, len(stream), 9):
        items.extend(sp.feed(stream[off:off + 9]))
    lines = [v for k, v in items if k == "line"]
    frames = [v for k, v in items if k == "frame"]
    assert lines == ["@W want=ble", "PC cpu=10.0"]
    assert len(frames) == 2 and frames[0][2] == 1 and frames[1][2] == 2
    print("OK   proto CRC16, COBS, CBOR & AutoStreamSplitter mixed/drop resync")


def test_bandwidth_reduction():
    leg_snd = (
        '@E snd {"en":1,"ok":1,"lv":-38.2,"pk":-31.0,"hz":1187,"e":0.45,'
        '"b":"' + "a5" * 32 + '","w":"' + "7f" * 64 + '"}\n'
    ).encode()
    bin_snd = proto.encode_frame(
        proto.CH_TELEMETRY, proto.FF_DROPPABLE | proto.FF_BINARY, 1,
        [proto.TEL_SND, 3, -382, -310, 1187, 45, b"\xa5" * 32, b"\x7f" * 64],
    )
    leg_sub = ("@E sub " + json.dumps({
        "ok": True, "mode": 0, "band": 1, "lo": 433.05, "hi": 434.79, "mon": 433.92,
        "cur": [-90 + (i % 20) for i in range(64)],
        "peak": [-80 + (i % 20) for i in range(64)],
    }, separators=(",", ":")) + "\n").encode()
    bin_sub = proto.encode_frame(
        proto.CH_TELEMETRY, proto.FF_DROPPABLE | proto.FF_BINARY, 2,
        [proto.TEL_SUB_SPEC, True, 0, 1, 43305, 43479, 43392,
         bytes((-90 + (i % 20)) & 0xFF for i in range(64)),
         bytes((-80 + (i % 20)) & 0xFF for i in range(64))],
    )
    leg_pa = ("PA -382 1187 %s %s %s 1\n" % ("a5" * 32, "7f" * 64, "10" * 128)).encode()
    bin_pa = proto.encode_frame(
        proto.CH_HOST_MON, proto.FF_DROPPABLE, 3,
        [proto.HM_AUDIO, -382, 1187, True, b"\xa5" * 224],
    )
    leg_total = 30 * len(leg_snd) + 7 * len(leg_sub) + 30 * len(leg_pa)
    bin_total = 30 * len(bin_snd) + 7 * len(bin_sub) + 30 * len(bin_pa)
    save_pct = 100.0 * (1.0 - bin_total / leg_total)
    assert save_pct >= 45.0, "expected >=45%% reduction, got %.1f%%" % save_pct
    print("OK   bandwidth reduction over USB-CDC: %.1f%% (>=45%%)" % save_pct)


def test_100_bulk_pulls_and_binary_link():
    gz_bytes, sha = _load_real_tablet_gz()
    want_html = gzip.decompress(gz_bytes).decode("utf-8")
    assert hashlib.sha256(want_html.encode("utf-8")).hexdigest()[:len(sha)] == sha

    tx_splitter = proto.AutoStreamSplitter()
    port_holder = {}
    state = {"seq": 0, "tid": -1, "off": 0, "ack": 0, "pull": 0, "drop_done": set()}
    lock = threading.Lock()
    received_lines = []
    events_seen = []

    def send_stick(chan, flags, obj, corrupt_drop=False):
        with lock:
            state["seq"] = (state["seq"] + 1) & 0xFFFF
            seq = state["seq"]
        wire = proto.encode_frame(chan, flags, seq, obj, leading_zero=True)
        p = port_holder["p"]
        if corrupt_drop and len(wire) > 120:
            # Drop 64 bytes mid-frame to simulate USB-CDC packet drop!
            p.push_rx(wire[:40])
            p.push_rx(wire[104:])
        else:
            p.push_rx(wire)

    def pump_bulk():
        tid = state["tid"]
        while tid >= 0 and state["off"] < len(gz_bytes) and state["off"] < state["ack"] + 8192:
            off = state["off"]
            chunk = gz_bytes[off:off + 1024]
            state["off"] += len(chunk)
            # Inject 2 dropped 64B packets per pull at deterministic offsets
            drop_key = (tid, off)
            should_drop = (off in (4096, 65536)) and drop_key not in state["drop_done"]
            if should_drop:
                state["drop_done"].add(drop_key)
            send_stick(proto.CH_BULK_ASSET, proto.FF_IS_RESP,
                       [proto.BULK_DATA, tid, off, chunk], corrupt_drop=should_drop)
        if tid >= 0 and state["off"] >= len(gz_bytes):
            send_stick(proto.CH_BULK_ASSET, proto.FF_IS_RESP,
                       [proto.BULK_END, tid, len(gz_bytes)])

    def on_host_tx(data: bytes):
        for kind, val in tx_splitter.feed(data):
            if kind != "frame":
                continue
            chan, _flags, _seq, obj = val
            if chan == proto.CH_CTRL and obj[0] == proto.CTRL_HELLO:
                send_stick(proto.CH_CTRL, proto.FF_IS_RESP, [proto.CTRL_HELLO, proto.PROTO_VER, 0x07])
            elif chan == proto.CH_CTRL and obj[0] == proto.CTRL_WANT:
                send_stick(proto.CH_TELEMETRY, 0, [proto.TEL_JSON, "st", '{"lang":"en","bat":88}'])
                send_stick(proto.CH_TELEMETRY, proto.FF_DROPPABLE | proto.FF_BINARY,
                           [proto.TEL_SND, 3, -382, -310, 1187, 45, b"\x11" * 32, b"\x22" * 64])
                send_stick(proto.CH_TELEMETRY, proto.FF_DROPPABLE | proto.FF_BINARY,
                           [proto.TEL_SUB_SPEC, True, 0, 1, 43305, 43479, 43392,
                            bytes(256 - 90 for _ in range(96)), bytes(256 - 80 for _ in range(96))])
                send_stick(proto.CH_HOST_MON, proto.FF_IS_RESP, [proto.HM_KEY, "PLAY"])
                send_stick(proto.CH_HOST_MON, proto.FF_IS_RESP, [proto.HM_AUD, True])
            elif chan == proto.CH_RPC:
                rid, path = obj[0], obj[1]
                send_stick(proto.CH_RPC, proto.FF_IS_RESP, [rid, 200, json.dumps({"ok": True, "path": path})])
            elif chan == proto.CH_BULK_ASSET:
                bk, tid = obj[0], obj[1]
                if bk == proto.BULK_REQ:
                    state["tid"] = tid
                    state["off"] = 0
                    state["ack"] = 0
                    send_stick(proto.CH_BULK_ASSET, proto.FF_IS_RESP,
                               [proto.BULK_META, tid, len(gz_bytes), 1024, sha])
                    pump_bulk()
                elif bk == proto.BULK_ACK:
                    if tid == state["tid"]:
                        state["ack"] = max(state["ack"], int(obj[2]))
                        if state["ack"] >= len(gz_bytes):
                            state["tid"] = -1
                        else:
                            pump_bulk()
                elif bk == proto.BULK_NACK:
                    if tid == state["tid"]:
                        state["off"] = int(obj[2])
                        pump_bulk()

    port = FakeSerialPort(on_host_tx)
    port_holder["p"] = port
    opened = [False]

    def find_port():
        return None if opened[0] else "FAKE_BIN"

    def open_port(_name):
        opened[0] = True
        return port

    link = transport.Link(find_port=find_port, open_port=open_port, log_fn=lambda *a: None)
    link.on_line = lambda ln: received_lines.append(ln)
    link.on_event = lambda ev, js: events_seen.append((ev, js))

    try:
        t0 = time.time()
        while not link.bin_mode and time.time() - t0 < 3.0:
            time.sleep(0.02)
        assert link.bin_mode, "binary handshake failed"

        link.want("want=ble,snd,sub")
        t0 = time.time()
        while len(events_seen) < 3 and time.time() - t0 < 3.0:
            time.sleep(0.02)
        evs = {ev: json.loads(js) for ev, js in events_seen}
        assert evs["st"]["bat"] == 88
        assert evs["snd"]["hz"] == 1187 and len(evs["snd"]["b"]) == 64
        assert evs["sub"]["ok"] is True and len(evs["sub"]["cur"]) == 96
        assert "KEY PLAY" in received_lines and "AUD ON" in received_lines

        rpc_resp = json.loads(link.api("/api/info"))
        assert rpc_resp["ok"] is True and rpc_resp["path"] == "/api/info"

        for i in range(100):
            got_html = link.get_page(timeout=10, tries=1)
            assert got_html == want_html, "mismatch on pull %d" % i
        print("OK   binary Link handshake, telemetry, RPC, HostMon & 100 consecutive tablet_page.h pulls (0 corruptions)")
    finally:
        link.stop = True
        port.close()


def test_legacy_text_fallback():
    """Verify Link falls back cleanly when connected to legacy v2.1 ASCII-only firmware."""
    port_holder = {}
    buf = bytearray()

    def on_host_tx(data: bytes):
        # Ignore binary CTRL_HELLO (starts with 0x00), answer legacy @W / @Q lines
        buf.extend(data)
        while b"\n" in buf:
            idx = buf.index(10)
            raw = bytes(buf[:idx])
            del buf[:idx + 1]
            # Strip any leading 0x00 binary frames before @
            if b"@" in raw:
                line = raw[raw.index(ord("@")):].decode("utf-8", "replace").strip()
            else:
                continue
            p = port_holder["p"]
            if line.startswith("@W "):
                p.push_rx(b'@E st {"lang":"ru","bat":77}\n')
            elif line.startswith("@Q "):
                rid, _, path = line[3:].partition(" ")
                p.push_rx(("@R %s %s\n" % (rid, json.dumps({"legacy": True, "path": path}))).encode())

    port = FakeSerialPort(on_host_tx)
    port_holder["p"] = port
    opened = [False]
    link = transport.Link(
        find_port=lambda: None if opened[0] else "FAKE_LEG",
        open_port=lambda _n: (opened.__setitem__(0, True) or port),
        log_fn=lambda *a: None,
    )
    events = []
    link.on_event = lambda ev, js: events.append((ev, js))
    try:
        link.want("want=ble")
        t0 = time.time()
        while not events and time.time() - t0 < 3.0:
            time.sleep(0.02)
        assert not link.bin_mode
        assert events[0][0] == "st" and json.loads(events[0][1])["bat"] == 77
        r = json.loads(link.api("/api/ble"))
        assert r["legacy"] is True and r["path"] == "/api/ble"
        print("OK   legacy v2.1 ASCII fallback verified")
    finally:
        link.stop = True
        port.close()


def test_websocket_client_and_ssefeed():
    """Verify RFC 6455 WsClient + SseFeed binary CBOR telemetry over /ws."""
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.bind(("127.0.0.1", 0))
    srv.listen(1)
    port = srv.getsockname()[1]

    def server_fn():
        conn, _ = srv.accept()
        req = b""
        while b"\r\n\r\n" not in req:
            req += conn.recv(1024)
        key = ""
        for ln in req.decode("latin1").split("\r\n"):
            if ln.lower().startswith("sec-websocket-key:"):
                key = ln.split(":", 1)[1].strip()
        acc = base64.b64encode(hashlib.sha1((key + proto.WsClient._GUID).encode("ascii")).digest()).decode("ascii")
        conn.sendall((
            "HTTP/1.1 101 Switching Protocols\r\n"
            "Upgrade: websocket\r\nConnection: Upgrade\r\n"
            "Sec-WebSocket-Accept: %s\r\n\r\n" % acc
        ).encode("ascii"))

        def ws_send(op, payload: bytes):
            n = len(payload)
            hdr = bytes([0x80 | op]) + (bytes([n]) if n < 126 else struct.pack(">BH", 126, n))
            conn.sendall(hdr + payload)

        # Ping first (WsClient must auto-pong transparently)
        ws_send(0x09, b"hi")
        pong_hdr = b""
        while len(pong_hdr) < 8:
            c = conn.recv(8 - len(pong_hdr))
            if not c:
                break
            pong_hdr += c
        assert len(pong_hdr) == 8 and (pong_hdr[0] & 0x0F) == 0x0A
        mk = pong_hdr[2:6]
        assert bytes(pong_hdr[6 + i] ^ mk[i & 3] for i in range(2)) == b"hi"

        # Telemetry frame [CH_TELEMETRY, 0, seq_lo, seq_hi, cbor...]
        cbor = proto.cbor_encode([proto.TEL_JSON, "wx", '{"temp":21.5,"hum":48}'])
        ws_send(0x02, struct.pack("<BBH", proto.CH_TELEMETRY, 0, 1) + cbor)
        cbor2 = proto.cbor_encode([proto.TEL_SND, 3, -350, -300, 440, 25, b"\x55" * 32, b"\x01" * 64])
        ws_send(0x02, struct.pack("<BBH", proto.CH_TELEMETRY, proto.FF_DROPPABLE | proto.FF_BINARY, 2) + cbor2)
        ws_send(0x08, b"")
        try:
            conn.shutdown(socket.SHUT_WR)
            while conn.recv(64):
                pass
        except Exception:
            pass
        conn.close()
        srv.close()

    threading.Thread(target=server_fn, daemon=True).start()

    got = []
    links = []
    feed = overlay.SseFeed(lambda ev, js: got.append((ev, json.loads(js))), lambda up: links.append(up), host="127.0.0.1")
    # Point _run_ws to our ephemeral server port by temporarily monkeypatching WsClient.connect port
    orig_connect = proto.WsClient.connect

    def patched_connect(self, host, _port=80, path="/ws", timeout=5.0):
        return orig_connect(self, host, port, path, timeout)

    proto.WsClient.connect = patched_connect
    try:
        feed.run_flag = True
        ok = feed._run_ws()
        assert ok is True
        assert any(links)
        assert len(got) == 2
        assert got[0][0] == "wx" and got[0][1]["temp"] == 21.5
        assert got[1][0] == "snd" and got[1][1]["hz"] == 440
        print("OK   RFC 6455 WebSocket client & SseFeed binary CBOR decoding verified")
    finally:
        proto.WsClient.connect = orig_connect
        feed.stop()


if __name__ == "__main__":
    test_proto_primitives()
    test_bandwidth_reduction()
    test_100_bulk_pulls_and_binary_link()
    test_legacy_text_fallback()
    test_websocket_client_and_ssefeed()
    print("5 desktop transport tests passed")
