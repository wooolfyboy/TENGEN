# -*- coding: utf-8 -*-
"""USB serial link and PC monitor background worker for TENGEN Desktop."""
import base64
import gzip
import hashlib
import importlib.util
import json
import os
import struct
import sys
import threading
import time
import zlib
from collections import deque

_HERE = os.path.dirname(os.path.abspath(__file__))
if _HERE not in sys.path:
    sys.path.insert(0, _HERE)
import proto  # noqa: E402

_PC_MON = os.path.join(_HERE, "..", "pc_monitor")
if _PC_MON not in sys.path:
    sys.path.insert(0, _PC_MON)

if importlib.util.find_spec("psutil") and importlib.util.find_spec("serial"):
    import pc_monitor as pm  # noqa: E402
else:
    class _FallbackPm:
        _write_lock = threading.Lock()

        @staticmethod
        def send(port, data):
            with _FallbackPm._write_lock:
                port.write(data)

        @staticmethod
        def find_port():
            return None

        @staticmethod
        def open_port(_dev):
            raise RuntimeError("pyserial not installed")

    pm = _FallbackPm


def _default_log(*a):
    print(time.strftime("%H:%M:%S"), *a, flush=True)


class Msg(RuntimeError):
    """Error carrying a TX key (text is looked up in the window language)."""
    def __init__(self, key, **kw):
        super().__init__(key)
        self.key, self.kw = key, kw


# ============================================================
#  USB link to the stick: one port for everything.
#  Supports binary COBS+CBOR framing (v2.2+) with automatic fallback
#  to legacy "@..." / "PC ..." ASCII lines on older firmware.
# ============================================================
class Link:
    def __init__(self, find_port=None, open_port=None, log_fn=None):
        self.find_port = find_port or pm.find_port
        self.open_port = open_port or pm.open_port
        self.log = log_fn or _default_log
        self.port = None
        self.port_name = ""
        self.perm_err = ""
        self.lock = threading.Lock()
        self.cv = threading.Condition()
        self.events = deque(maxlen=3000)
        self.want_q = ""
        self.want_t = 0.0
        self.req_id = 0
        self.pending = {}
        self.pages = {}
        self.on_line = None            # PC monitor: lines without "@" (KEY / AUD)
        self.on_event = None           # alert engine: every stick event (ev, json)
        self.extra = ""                # extra subscriptions for alerts/widget (even if HQ is on another tab)
        self.page_q = ""               # the page's own subscription
        self.on_port = None            # PC monitor: port opened / lost
        self.dev_lang = None           # TENGEN firmware language (from the st event)
        self.bin_mode = False
        self.hello_ev = threading.Event()
        self._tx_seq = 0
        self.splitter = proto.AutoStreamSplitter()
        self.stop = False
        threading.Thread(target=self._keeper, daemon=True).start()

    # --- port ---
    def connected(self):
        return self.port is not None

    def _keeper(self):
        while not self.stop:
            if self.port is None:
                name = self.find_port()
                if name:
                    try:
                        p = self.open_port(name)
                        p.timeout = 0.2
                        self.bin_mode = False
                        self.hello_ev.clear()
                        self.splitter = proto.AutoStreamSplitter()
                        self.port, self.port_name = p, name
                        self.perm_err = ""
                        self.log("USB: TENGEN на", name)
                        threading.Thread(target=self._reader, args=(p,), daemon=True).start()
                        if self.on_port:
                            self.on_port(p)
                        # Probe v2.2 binary framing; fallback to legacy @W if unanswered
                        self.send_frame(proto.CH_CTRL, proto.FF_ACK_REQ,
                                        [proto.CTRL_HELLO, proto.PROTO_VER, 0x07], port=p)
                        self.hello_ev.wait(0.35)
                        if self.want_q:
                            self._send_want(self.want_q)
                        if self.on_event:
                            self.on_event("_link", "true")
                    except Exception as e:
                        self.log("USB: не открылся", name, e)
                        # Linux: port exists but no permission (dialout group): show a hint on the start screen
                        self.perm_err = name if (isinstance(e, PermissionError) or getattr(e, "errno", None) == 13
                                                 or "permission" in str(e).lower()) else ""
                        time.sleep(2)
                        continue
                else:
                    time.sleep(1)
                    continue
            # "I am here" every 2 s: the stick keeps the subscription while it hears the app
            if self.want_q and time.time() - self.want_t > 2:
                self._send_want(self.want_q)
            time.sleep(0.25)

    def _lost(self, p):
        if self.port is p:
            self.log("USB: связь пропала")
            self.port = None
            self.bin_mode = False
            try:
                p.close()
            except Exception:
                pass
            if self.on_port:
                self.on_port(None)
            self._push("_x", '"nostick"')
            if self.on_event:
                self.on_event("_link", "false")

    def send_frame(self, chan, flags, obj, port=None):
        p = port if port is not None else self.port
        if p is None:
            return False
        with self.lock:
            self._tx_seq = (self._tx_seq + 1) & 0xFFFF
            seq = self._tx_seq
        wire = proto.encode_frame(chan, flags, seq, obj, leading_zero=True)
        try:
            pm.send(p, wire)
            if chan == proto.CH_CTRL and isinstance(obj, (list, tuple)) and obj and obj[0] == proto.CTRL_WANT:
                self.want_t = time.time()
            return True
        except Exception:
            self._lost(p)
            return False

    def send_line(self, s):
        p = self.port
        if p is None:
            return False
        try:
            pm.send(p, (s + "\n").encode("utf-8"))
            if s.startswith("@W"):
                self.want_t = time.time()
            return True
        except Exception:
            self._lost(p)
            return False

    def _send_want(self, q):
        if self.bin_mode:
            return self.send_frame(proto.CH_CTRL, proto.FF_NONE, [proto.CTRL_WANT, q])
        return self.send_line("@W " + q)

    def _reader(self, p):
        while self.port is p and not self.stop:
            try:
                chunk = p.read(p.in_waiting or 1)
            except Exception:
                self._lost(p)
                return
            if not chunk:
                continue
            for kind, val in self.splitter.feed(chunk):
                try:
                    if kind == "frame":
                        self.handle_frame(*val)
                    else:
                        self.handle(val)
                except Exception as e:
                    self.log("пакет не разобран:", e)

    # --- incoming binary frames ---
    def handle_frame(self, chan, flags, seq, obj):
        self.bin_mode = True
        if chan == proto.CH_TELEMETRY and isinstance(obj, list) and obj:
            tk = obj[0]
            if tk == proto.TEL_JSON and len(obj) >= 3:
                ev, js = str(obj[1]), str(obj[2])
                if ev == "st" and '"lang"' in js:
                    try:
                        self.dev_lang = json.loads(js).get("lang") or self.dev_lang
                    except Exception:
                        pass
                self._push(ev, js)
            elif tk == proto.TEL_SND and len(obj) >= 8:
                f, lv10, pk10, hz, e100, b_raw, w_raw = obj[1:8]
                d = {
                    "en": f & 1,
                    "ok": (f >> 1) & 1,
                    "lv": round(lv10 / 10.0, 1),
                    "pk": round(pk10 / 10.0, 1),
                    "hz": hz,
                    "e": round(e100 / 100.0, 2),
                    "b": bytes(b_raw).hex(),
                    "w": bytes(w_raw).hex(),
                }
                self._push("snd", json.dumps(d, separators=(",", ":")))
            elif tk == proto.TEL_SUB_SPEC and len(obj) >= 9:
                ok, mode, band, lo100, hi100, mon100, cur_raw, peak_raw = obj[1:9]
                cb = bytes(cur_raw)
                pb = bytes(peak_raw)
                d = {
                    "ok": bool(ok),
                    "mode": mode,
                    "band": band,
                    "lo": round(lo100 / 100.0, 2),
                    "hi": round(hi100 / 100.0, 2),
                    "mon": round(mon100 / 100.0, 2),
                    "cur": list(struct.unpack("%db" % len(cb), cb)) if cb else [],
                    "peak": list(struct.unpack("%db" % len(pb), pb)) if pb else [],
                }
                self._push("sub", json.dumps(d, separators=(",", ":")))
        elif chan == proto.CH_RPC and isinstance(obj, list) and len(obj) >= 3:
            rid = str(obj[0])
            with self.lock:
                w = self.pending.get(rid)
            if w:
                w[1] = str(obj[2])
                w[0].set()
        elif chan == proto.CH_BULK_ASSET and isinstance(obj, list) and len(obj) >= 2:
            self._bulk_part(obj)
        elif chan == proto.CH_HOST_MON and isinstance(obj, list) and len(obj) >= 2:
            hk = obj[0]
            if hk == proto.HM_KEY and self.on_line:
                self.on_line("KEY " + str(obj[1]))
            elif hk == proto.HM_AUD and self.on_line:
                self.on_line("AUD ON" if obj[1] else "AUD OFF")
        elif chan == proto.CH_CTRL and isinstance(obj, list) and obj:
            ck = obj[0]
            if ck == proto.CTRL_HELLO:
                self.bin_mode = True
                self.hello_ev.set()
            elif ck == proto.CTRL_HINT and len(obj) >= 2:
                self._push("_x", json.dumps(str(obj[1]).strip()))

    # --- incoming legacy ASCII lines ---
    def handle(self, line):
        if line.startswith("@E "):
            ev, _, js = line[3:].partition(" ")
            if ev == "st" and '"lang"' in js:
                try:
                    self.dev_lang = json.loads(js).get("lang") or self.dev_lang
                except Exception:
                    pass
            self._push(ev, js)
        elif line.startswith("@R "):
            rid, _, js = line[3:].partition(" ")
            with self.lock:
                w = self.pending.get(rid)
            if w:
                w[1] = js
                w[0].set()
        elif line.startswith("@g "):
            self._page_part(line[3:])
        elif line.startswith("@X "):
            self._push("_x", json.dumps(line[3:].strip()))
        elif self.on_line:
            self.on_line(line)

    def _push(self, ev, js):
        if self.on_event and ev[0] != "_":
            try:
                self.on_event(ev, js)
            except Exception as e:
                self.log("оповещения:", e)
        with self.cv:
            if ev == "snd" and len(self.events) > 200:   # page is behind: stale sound is useless
                return
            self.events.append((ev, js))
            self.cv.notify_all()

    # --- for the page ---
    def want(self, q):
        self.page_q = q
        self._rewant()

    def set_extra(self, parts):
        if parts != self.extra:
            self.extra = parts
            self._rewant()

    def _rewant(self):
        """Subscription = what HQ watches + what alerts need (ble, ir, nfc, sens, wx)."""
        q = self.page_q                                  # form "want=ble,wifi&sm=0&sb=1" (same as WS/SSE)
        if self.extra:
            head, sep, tail = q.partition("&")
            if head.startswith("want="):
                head = head[5:]
            have = [x for x in head.split(",") if x]
            for x in self.extra.split(","):
                if x and x not in have:
                    have.append(x)
            q = "want=" + ",".join(have) + (sep + tail if sep else "")
        if q == self.want_q:
            return
        self.want_q = q
        if q:
            self._send_want(q)

    def poll(self, wait=0.25):
        with self.cv:
            if not self.events:
                self.cv.wait(wait)
            items = list(self.events)
            self.events.clear()
        out = []
        for ev, js in items:
            try:
                json.loads(js)
                out.append("[%s,%s]" % (json.dumps(ev), js))
            except Exception:
                pass
        return "[" + ",".join(out) + "]"

    def api(self, path, timeout=3.0):
        w = [threading.Event(), None]
        with self.lock:
            self.req_id += 1
            rid_i = self.req_id
            rid = str(rid_i)
            self.pending[rid] = w
        try:
            if self.bin_mode:
                ok = self.send_frame(proto.CH_RPC, proto.FF_ACK_REQ, [rid_i, path])
            else:
                ok = self.send_line("@Q %s %s" % (rid, path))
            if not ok:
                return '{"ok":false,"err":"no device on USB"}'
            if not w[0].wait(timeout):
                return '{"ok":false,"err":"timeout"}'
            return w[1]
        finally:
            with self.lock:
                self.pending.pop(rid, None)

    # --- page from the stick (binary windowed bulk + legacy @g fallback) ---
    def _bulk_part(self, obj):
        kind = obj[0]
        pid = str(obj[1])
        with self.lock:
            pg = self.pages.get(pid)
        if pg is None:
            return
        pg["last_rx"] = time.time()
        if kind == proto.BULK_META and len(obj) >= 5:
            pg["size"] = int(obj[2])
            pg["sha"] = str(obj[4] or "")
        elif kind == proto.BULK_DATA and len(obj) >= 4:
            off = int(obj[2])
            data = bytes(obj[3])
            old = pg["chunks"].get(off)
            pg["chunks"][off] = data
            pg["got"] += len(data) - (len(old) if old is not None else 0)
            while pg["acked"] in pg["chunks"]:
                c_len = len(pg["chunks"][pg["acked"]])
                if c_len <= 0:
                    break
                pg["acked"] += c_len
            if off > pg["acked"] and pg["acked"] not in pg["nack_sent"]:
                pg["nack_sent"].add(pg["acked"])
                self.send_frame(proto.CH_BULK_ASSET, proto.FF_NONE, [proto.BULK_NACK, int(pid), pg["acked"]])
            elif pg["acked"] - pg["last_ack"] >= 2048 or (pg["size"] and pg["acked"] >= pg["size"]):
                pg["last_ack"] = pg["acked"]
                self.send_frame(proto.CH_BULK_ASSET, proto.FF_NONE, [proto.BULK_ACK, int(pid), pg["acked"]])
            if pg["size"] and pg["acked"] >= pg["size"]:
                pg["done"].set()
        elif kind == proto.BULK_END:
            while pg["acked"] in pg["chunks"]:
                c_len = len(pg["chunks"][pg["acked"]])
                if c_len <= 0:
                    break
                pg["acked"] += c_len
            if pg["size"] and pg["acked"] < pg["size"]:
                self.send_frame(proto.CH_BULK_ASSET, proto.FF_NONE, [proto.BULK_NACK, int(pid), pg["acked"]])
            else:
                self.send_frame(proto.CH_BULK_ASSET, proto.FF_NONE, [proto.BULK_ACK, int(pid), pg["acked"]])
                pg["done"].set()

    def _page_part(self, rest):
        parts = rest.split(" ")
        if len(parts) < 2:
            return
        pid = parts[0]
        with self.lock:
            pg = self.pages.get(pid)
        if pg is None:
            return
        if parts[1] == "begin":
            pg["size"] = int(parts[2])
            pg["sha"] = parts[3] if len(parts) > 3 else ""
        elif parts[1] == "end":
            pg["done"].set()
        elif len(parts) >= 3:
            idx = int(parts[1])
            data = base64.b64decode(parts[2])
            old = pg["chunks"].get(idx)
            pg["chunks"][idx] = data
            pg["got"] += len(data) - (len(old) if old is not None else 0)

    def get_page(self, timeout=60, progress=None, tries=3):
        """Fetch the page; retries on legacy partial/corrupt transfers or validates binary pull."""
        for n in range(1, tries + 1):
            try:
                return self._get_page_once(timeout, progress)
            except Msg as e:
                if e.key != "partial" or n == tries:
                    raise
                self.log("страница: пришла не целиком (%s из %s) — прошу ещё раз (%d)" % (e.kw.get("a"), e.kw.get("b"), n + 1))
            except (OSError, EOFError, zlib.error) as e:      # bad gzip (BadGzipFile is an OSError)
                if n == tries:
                    raise Msg("partial", a="?", b="?")
                self.log("страница: не распаковалась (%s) — прошу ещё раз (%d)" % (e, n + 1))

    def _get_page_once(self, timeout, progress):
        pg = {
            "chunks": {}, "size": 0, "got": 0, "sha": "",
            "acked": 0, "last_ack": 0, "nack_sent": set(),
            "last_rx": time.time(), "done": threading.Event(),
        }
        with self.lock:
            self.req_id += 1
            pid_i = self.req_id
            pid = str(pid_i)
            self.pages[pid] = pg
        use_bin = self.bin_mode
        try:
            ok = (self.send_frame(proto.CH_BULK_ASSET, proto.FF_ACK_REQ, [proto.BULK_REQ, pid_i, "tablet"])
                  if use_bin else self.send_line("@G " + pid))
            if not ok:
                raise Msg("not_on_usb")
            t0 = time.time()
            last_nack = 0.0
            while not pg["done"].wait(0.15):
                if progress and pg["size"]:
                    progress(pg["got"], pg["size"])
                now = time.time()
                if not pg["size"] and now - t0 > 6:
                    raise Msg("no_answer")
                if use_bin and pg["size"] and pg["acked"] < pg["size"]:
                    if now - pg["last_rx"] > 0.35 and now - last_nack > 0.35:
                        last_nack = now
                        self.send_frame(proto.CH_BULK_ASSET, proto.FF_NONE, [proto.BULK_NACK, pid_i, pg["acked"]])
                if now - t0 > timeout:
                    raise Msg("no_send")
            data = b"".join(pg["chunks"][k] for k in sorted(pg["chunks"]))
            if pg["size"] and len(data) != pg["size"]:
                raise Msg("partial", a=len(data), b=pg["size"])
            html = gzip.decompress(data).decode("utf-8")
            if pg["sha"] and hashlib.sha256(html.encode("utf-8")).hexdigest()[:len(pg["sha"])] != pg["sha"]:
                self.log("страница: контрольная сумма не совпала (", pg["sha"], ") — показываю как есть")
            return html
        finally:
            with self.lock:
                self.pages.pop(pid, None)


# ============================================================
#  PC monitor: same as tools/pc_monitor, but on the shared port
# ============================================================
def _pack_pc_line(line: str):
    kv = {}
    for tok in line.strip().split(" ")[1:]:
        if "=" in tok:
            k, v = tok.split("=", 1)
            kv[k] = v
    cores = bytes(min(100, max(0, int(x))) for x in kv.get("c", "").split(",") if x)
    return [
        proto.HM_PC,
        int(round(float(kv.get("cpu", 0)) * 10)),
        int(round(float(kv.get("freq", 0)) * 100)),
        cores,
        int(round(float(kv.get("ram", 0)) * 10)),
        int(round(float(kv.get("ramu", 0)) * 10)),
        int(round(float(kv.get("ramt", 0)) * 10)),
        int(round(float(kv.get("dsk", 0)))),
        int(round(float(kv.get("dr", 0)) * 10)),
        int(round(float(kv.get("dw", 0)) * 10)),
        max(0, int(round(float(kv.get("nd", 0))))),
        max(0, int(round(float(kv.get("nu", 0))))),
        max(0, int(kv.get("up", 0))),
        int(kv.get("bat", -1)),
        int(kv.get("plug", 0)) > 0,
        kv.get("top", "-"),
        kv.get("host", "-"),
        max(0, int(kv.get("ts", 0))),
        int(kv.get("tz", 0)),
    ]


def _pack_media_line(line: str):
    s = line.rstrip("\r\n")
    parts = s.split("\t")
    if len(parts) < 6:
        return [proto.HM_MEDIA, False, False, -1, -1, "", "", ""]
    return [
        proto.HM_MEDIA,
        True,
        int(parts[1]) != 0,
        int(parts[2]),
        int(parts[3]),
        parts[4],
        parts[5],
        parts[6] if len(parts) > 6 else "",
    ]


class Monitor:
    def __init__(self, link, log_fn=None):
        self.link = link
        self.log = log_fn or _default_log
        self.col = pm.Collector()
        self.media = pm.NowPlaying()
        self.tap = pm.AudioTap()
        self.tap.on_audio = self._on_audio
        self.orbits = pm.Orbits()
        self.wake = threading.Event()
        link.on_line = self.on_line
        link.on_port = self.on_port
        threading.Thread(target=self.run, daemon=True).start()

    def on_port(self, p):
        self.tap.port = p

    def _on_audio(self, lv10, hz, stereo, packed):
        port = self.link.port
        if port is None:
            return
        if self.link.bin_mode:
            self.link.send_frame(proto.CH_HOST_MON, proto.FF_DROPPABLE,
                                 [proto.HM_AUDIO, lv10, hz, bool(stereo), packed], port=port)
        else:
            line = "PA %d %d %s %s %s %d\n" % (
                lv10, hz, packed[:32].hex(), packed[32:96].hex(), packed[96:224].hex(), 1 if stereo else 0
            )
            try:
                pm.send(port, line.encode())
            except Exception:
                pass

    def on_line(self, line):
        if line == "AUD ON":
            self.tap.request()
        elif line == "AUD OFF":
            self.tap.stop()
        elif line.startswith("KEY "):
            pm.press(line[4:].strip())
            self.wake.set()

    def _send_vol(self, port, v):
        if self.link.bin_mode:
            self.link.send_frame(proto.CH_HOST_MON, proto.FF_NONE,
                                 [proto.HM_VOL, v[0], bool(v[1])], port=port)
        else:
            pm.send(port, ("PV vol=%d mute=%d\n" % (v[0], 1 if v[1] else 0)).encode())

    def run(self):
        last_tle = 0.0
        next_t = time.monotonic()
        while True:
            port = self.link.port
            if port is not None:
                try:
                    if self.wake.is_set():
                        self.wake.clear()
                        time.sleep(0.05)
                        v = pm.read_volume()
                        if v:
                            self._send_vol(port, v)
                        self.wake.wait(max(0.0, next_t - time.monotonic()))
                        continue
                    line, _cpu, _ram = self.col.line()
                    if self.link.bin_mode:
                        self.link.send_frame(proto.CH_HOST_MON, proto.FF_NONE, _pack_pc_line(line), port=port)
                    else:
                        pm.send(port, line.encode("ascii", "replace"))
                    v = pm.read_volume()
                    if v:
                        self._send_vol(port, v)
                    if self.media.line:
                        if self.link.bin_mode:
                            self.link.send_frame(proto.CH_HOST_MON, proto.FF_NONE,
                                                 _pack_media_line(self.media.line), port=port)
                        else:
                            pm.send(port, self.media.line.encode("utf-8"))
                    if self.col.city:
                        if self.link.bin_mode:
                            self.link.send_frame(proto.CH_HOST_MON, proto.FF_NONE,
                                                 [proto.HM_CITY, self.col.city.rstrip("\r\n")], port=port)
                        else:
                            pm.send(port, self.col.city.encode("ascii", "replace"))
                    if self.orbits.lines and time.time() - last_tle > 60:
                        last_tle = time.time()
                        for l in self.orbits.lines:
                            if self.link.bin_mode:
                                self.link.send_frame(proto.CH_HOST_MON, proto.FF_NONE,
                                                     [proto.HM_TLE, l.rstrip("\r\n")], port=port)
                            else:
                                pm.send(port, l.encode("ascii", "ignore"))
                except Exception as e:
                    self.log("монитор: ошибка записи", e)
                    self.link._lost(port)
            next_t += 1.0
            wait = next_t - time.monotonic()
            if wait < 0:
                next_t = time.monotonic()
                wait = 0
            self.wake.wait(wait)
