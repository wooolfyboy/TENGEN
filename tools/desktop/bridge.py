# -*- coding: utf-8 -*-
"""
Local Home Assistant MQTT Discovery bridge for TENGEN Desktop.

100% offline / LAN-first:
  - Zero external Python dependencies (minimal MQTT 3.1.1 over stdlib socket).
  - Enforces local/LAN broker hosts (localhost, RFC1918, ULA, link-local, *.local).
  - Publishes retained Home Assistant MQTT Discovery configs once (deduplicated) for:
      * BLE & 433 MHz weather/environment sensors (temperature, humidity, battery, CO2)
      * TENGEN Intelligence Engine state (place, threat/activity, ble_count, active_alerts)
      * IR remote buttons and hashed NFC tag taps (device_automation triggers)
"""
import hashlib
import ipaddress
import json
import queue
import re
import socket
import struct
import threading
import time

MQTT_DEF = {
    "enabled": False,
    "host": "127.0.0.1",
    "port": 1883,
    "user": "",
    "password": "",
    "prefix": "tengen",
    "discovery_prefix": "homeassistant",
    "node_id": "tengen_desk",
}

_LOCAL_NETS = (
    ipaddress.ip_network("127.0.0.0/8"),
    ipaddress.ip_network("10.0.0.0/8"),
    ipaddress.ip_network("172.16.0.0/12"),
    ipaddress.ip_network("192.168.0.0/16"),
    ipaddress.ip_network("169.254.0.0/16"),
    ipaddress.ip_network("::1/128"),
    ipaddress.ip_network("fc00::/7"),
    ipaddress.ip_network("fe80::/10"),
)


def is_local_host(host):
    """Allow only localhost, mDNS .local names, and LAN/loopback/link-local IPs."""
    if not isinstance(host, str):
        return False
    h = host.strip().lower()
    if h.startswith("[") and h.endswith("]"):
        h = h[1:-1]
    if "%" in h:
        h = h.split("%", 1)[0]
    if not h:
        return False
    if h == "localhost" or h.endswith(".localhost"):
        return True
    if h.endswith(".local") and len(h) > 6 and ".." not in h and "/" not in h and " " not in h:
        return True
    try:
        ip = ipaddress.ip_address(h)
    except ValueError:
        return False
    return any(ip in net for net in _LOCAL_NETS)


def nfc_uid_hash(uid):
    """Privacy-preserving deterministic 12-hex SHA-256 identifier for NFC UIDs."""
    if not isinstance(uid, str):
        return ""
    norm = re.sub(r"[^0-9A-Za-z*]", "", uid).upper()
    if not norm:
        return ""
    return hashlib.sha256(norm.encode("utf-8")).hexdigest()[:12]


def slugify(text, fallback="item"):
    """Normalize arbitrary device/sensor names into safe MQTT topic / HA ID slugs."""
    s = re.sub(r"[^a-z0-9]+", "_", str(text or "").lower()).strip("_")
    return s[:48] if s else fallback


# ============================================================
#  Minimal pure-Python MQTT 3.1.1 wire codec & TCP client
# ============================================================
def _mqtt_str(s):
    b = (s or "").encode("utf-8")
    if len(b) > 65535:
        raise ValueError("MQTT string too long")
    return struct.pack("!H", len(b)) + b


def _encode_rem_len(n):
    out = bytearray()
    while True:
        byte = n % 128
        n //= 128
        if n > 0:
            byte |= 0x80
        out.append(byte)
        if n == 0:
            break
    return bytes(out)


def encode_connect(client_id="tengen_desk", username="", password="", keepalive=60):
    flags = 0x02  # Clean Session
    payload = bytearray(_mqtt_str(client_id or "tengen_desk"))
    if username:
        flags |= 0x80
        payload.extend(_mqtt_str(username))
    if password:
        if not username:
            flags |= 0x80
            payload.extend(_mqtt_str(""))
        flags |= 0x40
        payload.extend(_mqtt_str(password))
    var_hdr = _mqtt_str("MQTT") + bytes((0x04, flags)) + struct.pack("!H", max(10, int(keepalive)))
    body = var_hdr + bytes(payload)
    return bytes((0x10,)) + _encode_rem_len(len(body)) + body


def encode_publish(topic, payload, retain=False):
    flags = 0x01 if retain else 0x00
    body_bytes = payload.encode("utf-8") if isinstance(payload, str) else bytes(payload)
    body = _mqtt_str(topic) + body_bytes
    return bytes((0x30 | flags,)) + _encode_rem_len(len(body)) + body


def encode_pingreq():
    return b"\xC0\x00"


def encode_disconnect():
    return b"\xE0\x00"


class MqttClient:
    """Zero-dependency QoS 0 MQTT 3.1.1 TCP client restricted to LAN/localhost."""

    def __init__(self, host="127.0.0.1", port=1883, user="", password="",
                 client_id="tengen_desk", keepalive=60, timeout=3.0, local_only=True):
        self.host = str(host or "").strip()
        self.port = int(port or 1883)
        self.user = str(user or "")
        self.password = str(password or "")
        self.client_id = str(client_id or "tengen_desk")
        self.keepalive = max(10, int(keepalive or 60))
        self.timeout = float(timeout)
        self.local_only = bool(local_only)
        self._sock = None
        self._lock = threading.Lock()

    @property
    def connected(self):
        return self._sock is not None

    def connect(self):
        if self.local_only and not is_local_host(self.host):
            raise ValueError("non-local MQTT host blocked: %r" % (self.host,))
        self.close()
        s = socket.create_connection((self.host, self.port), timeout=self.timeout)
        try:
            s.settimeout(self.timeout)
            s.sendall(encode_connect(self.client_id, self.user, self.password, self.keepalive))
            ack = self._read_exact(s, 4)
            if len(ack) != 4 or ack[0] != 0x20 or ack[1] != 0x02 or ack[3] != 0:
                code = ack[3] if len(ack) == 4 else -1
                raise ConnectionError("MQTT CONNACK rejected (rc=%d)" % code)
        except Exception:
            try:
                s.close()
            except Exception:
                pass
            raise
        self._sock = s

    @staticmethod
    def _read_exact(sock, n):
        buf = bytearray()
        while len(buf) < n:
            chunk = sock.recv(n - len(buf))
            if not chunk:
                break
            buf.extend(chunk)
        return bytes(buf)

    def publish(self, topic, payload, retain=False):
        pkt = encode_publish(topic, payload, retain=retain)
        with self._lock:
            if not self._sock:
                raise ConnectionError("MQTT not connected")
            try:
                self._sock.sendall(pkt)
            except Exception:
                self._drop_sock()
                raise

    def ping(self):
        pkt = encode_pingreq()
        with self._lock:
            if not self._sock:
                return False
            try:
                self._sock.sendall(pkt)
                return True
            except Exception:
                self._drop_sock()
                return False

    def _drop_sock(self):
        if self._sock:
            try:
                self._sock.close()
            except Exception:
                pass
            self._sock = None

    def close(self):
        with self._lock:
            if self._sock:
                try:
                    self._sock.sendall(encode_disconnect())
                except Exception:
                    pass
                self._drop_sock()


# ============================================================
#  Home Assistant MQTT Discovery & State Bridge
# ============================================================
_SENSOR_SPECS = {
    "temperature": ("temperature", "°C", "Temperature", "t"),
    "humidity": ("humidity", "%", "Humidity", "h"),
    "battery": ("battery", "%", "Battery", "b"),
    "co2": ("carbon_dioxide", "ppm", "CO2", "co2"),
    "pressure": ("atmospheric_pressure", "hPa", "Pressure", "p"),
}


class HomeAssistantBridge:
    """Translates TENGEN Desktop stick events into Home Assistant MQTT messages."""

    def __init__(self, cfg=None, transport=None, log_fn=None, clock=time.monotonic):
        self._cfg = dict(MQTT_DEF)
        if isinstance(cfg, dict):
            self._cfg.update({k: cfg[k] for k in MQTT_DEF if k in cfg})
        self._transport = transport
        self._log = log_fn or (lambda *a: None)
        self._clock = clock
        self._lock = threading.Lock()
        self._disc_sent = set()
        self._last_state = {}
        self._state_cache = {}  # topic -> merged field dict
        self._published = 0
        self._last_error = ""
        self._connected = False
        self._client = None
        self._q = queue.Queue(maxsize=256)
        self._stop = threading.Event()
        self._thread = None

    @property
    def enabled(self):
        return bool(self._cfg.get("enabled"))

    @property
    def config(self):
        return dict(self._cfg)

    def configure(self, cfg):
        was_running = self._thread is not None and self._thread.is_alive()
        merged = dict(MQTT_DEF)
        if isinstance(cfg, dict):
            for k in MQTT_DEF:
                if k in cfg:
                    merged[k] = cfg[k]
        merged["enabled"] = bool(merged["enabled"])
        try:
            merged["port"] = max(1, min(65535, int(merged["port"] or 1883)))
        except Exception:
            merged["port"] = 1883
        merged["prefix"] = str(merged["prefix"] or "tengen").strip("/") or "tengen"
        merged["discovery_prefix"] = str(merged["discovery_prefix"] or "homeassistant").strip("/") or "homeassistant"
        merged["node_id"] = slugify(merged["node_id"], "tengen_desk")
        if merged["enabled"] and not is_local_host(merged["host"]):
            self._last_error = "non-local host blocked"
            raise ValueError("non-local MQTT host blocked: %r" % (merged["host"],))
        self.stop()
        with self._lock:
            self._cfg = merged
            self._disc_sent.clear()
            self._last_state.clear()
            self._state_cache.clear()
            self._last_error = ""
        if self._cfg["enabled"] and (was_running or self._transport is None):
            self.start()

    def start(self):
        if not self._cfg.get("enabled"):
            return
        if self._transport is not None:
            self._connected = True
            return
        if not is_local_host(self._cfg.get("host", "")):
            self._last_error = "non-local host blocked"
            self._log("MQTT blocked non-local host:", self._cfg.get("host"))
            return
        if self._thread and self._thread.is_alive():
            return
        self._stop.clear()
        self._thread = threading.Thread(target=self._worker, daemon=True)
        self._thread.start()

    def stop(self):
        self._stop.set()
        if self._thread and self._thread.is_alive():
            self._thread.join(timeout=1.5)
        self._thread = None
        if self._client:
            self._client.close()
            self._client = None
        self._connected = False
        while not self._q.empty():
            try:
                self._q.get_nowait()
            except Exception:
                break

    def reset_discovery(self):
        with self._lock:
            self._disc_sent.clear()
            self._last_state.clear()

    def status(self):
        return {
            "enabled": bool(self._cfg.get("enabled")),
            "connected": bool(self._connected),
            "host": self._cfg.get("host", "127.0.0.1"),
            "port": int(self._cfg.get("port", 1883)),
            "user": self._cfg.get("user", ""),
            "prefix": self._cfg.get("prefix", "tengen"),
            "discovery_prefix": self._cfg.get("discovery_prefix", "homeassistant"),
            "node_id": self._cfg.get("node_id", "tengen_desk"),
            "published": self._published,
            "discovered": len(self._disc_sent),
            "last_error": self._last_error,
        }

    # ---------- internal publish path ----------
    def _emit(self, topic, payload, retain=False):
        if not isinstance(payload, str):
            payload = json.dumps(payload, ensure_ascii=False, separators=(",", ":"))
        if self._transport is not None:
            self._transport(topic, payload, bool(retain))
            self._published += 1
            return
        if not self._cfg.get("enabled"):
            return
        try:
            self._q.put_nowait((topic, payload, bool(retain)))
        except queue.Full:
            try:
                self._q.get_nowait()
                self._q.put_nowait((topic, payload, bool(retain)))
            except Exception:
                pass

    def _emit_discovery(self, component, object_id, payload):
        dp = self._cfg["discovery_prefix"]
        nid = self._cfg["node_id"]
        topic = "%s/%s/%s/%s/config" % (dp, component, nid, object_id)
        with self._lock:
            if topic in self._disc_sent:
                return
            self._disc_sent.add(topic)
        self._emit(topic, payload, retain=True)

    def _emit_state(self, state_topic, state_obj):
        encoded = json.dumps(state_obj, ensure_ascii=False, separators=(",", ":"), sort_keys=True)
        with self._lock:
            if self._last_state.get(state_topic) == encoded:
                return
            self._last_state[state_topic] = encoded
        self._emit(state_topic, encoded, retain=True)

    def _device_info(self):
        nid = self._cfg["node_id"]
        return {
            "identifiers": [nid],
            "name": "TENGEN Desktop",
            "manufacturer": "TENGEN",
            "model": "T-Embed CC1101",
        }

    def _publish_sensor_metrics(self, slug, label, state_topic, metrics):
        if not metrics:
            return
        nid = self._cfg["node_id"]
        dev = self._device_info()
        for metric_name, val in metrics.items():
            if val is None or metric_name not in _SENSOR_SPECS:
                continue
            dcls, unit, mlabel, field_key = _SENSOR_SPECS[metric_name]
            obj_id = "%s_%s" % (slug, metric_name)
            cfg = {
                "name": "%s %s" % (label, mlabel),
                "unique_id": "%s_%s" % (nid, obj_id),
                "state_topic": state_topic,
                "value_template": "{{ value_json.%s }}" % field_key,
                "device_class": dcls,
                "unit_of_measurement": unit,
                "state_class": "measurement",
                "device": dev,
            }
            self._emit_discovery("sensor", obj_id, cfg)
        payload = {}
        for metric_name, val in metrics.items():
            if val is not None and metric_name in _SENSOR_SPECS:
                payload[_SENSOR_SPECS[metric_name][3]] = val
        if payload:
            with self._lock:
                merged = dict(self._state_cache.get(state_topic) or {})
                merged.update(payload)
                self._state_cache[state_topic] = merged
            self._emit_state(state_topic, merged)

    # ---------- stick event handlers ----------
    def feed(self, ev, data):
        """Translate one stick JSON event dict into HA Discovery + state MQTT messages."""
        if not self._cfg.get("enabled") or not isinstance(data, dict):
            return
        pref = self._cfg["prefix"]
        nid = self._cfg["node_id"]
        dev = self._device_info()

        # 1. BLE weather sensors (from /api/ble poll or enriched ble payload)
        if ev in ("ble_api", "ble") and isinstance(data.get("sens"), list):
            for s in data["sens"]:
                if not isinstance(s, dict):
                    continue
                label = str(s.get("n") or s.get("mo") or "BLE Sensor").strip()
                slug = "ble_%s" % slugify(label, "sensor")
                metrics = {}
                if s.get("t") is not None:
                    metrics["temperature"] = round(float(s["t"]), 1)
                if s.get("h") is not None:
                    metrics["humidity"] = int(round(float(s["h"])))
                if s.get("b") is not None:
                    metrics["battery"] = int(s["b"])
                if s.get("co2") is not None:
                    metrics["co2"] = int(s["co2"])
                if s.get("p") is not None:
                    metrics["pressure"] = round(float(s["p"]), 1)
                self._publish_sensor_metrics(slug, label, "%s/sensor/%s/state" % (pref, slug), metrics)

        # 2. BLE device count from live `ble` stream
        if ev == "ble" and data.get("n") is not None:
            st_topic = "%s/intel/ble" % pref
            self._emit_discovery("sensor", "ble_count", {
                "name": "TENGEN BLE Devices",
                "unique_id": "%s_ble_count" % nid,
                "state_topic": st_topic,
                "value_template": "{{ value_json.ble_count }}",
                "unit_of_measurement": "devices",
                "state_class": "measurement",
                "icon": "mdi:bluetooth",
                "device": dev,
            })
            self._emit_state(st_topic, {"ble_count": int(data["n"])})

        # 3. 433 MHz decoded OOK weather sensors
        elif ev == "sens" and isinstance(data.get("sensors"), list):
            for s in data["sensors"]:
                if not isinstance(s, dict) or s.get("kind") == "remote":
                    continue
                sid = str(s.get("id") or s.get("p") or "rf433").strip()
                label = "%s %s" % (s.get("p") or "433", sid)
                slug = "rf433_%s" % slugify(sid, "sensor")
                metrics = {}
                if s.get("t") is not None:
                    metrics["temperature"] = round(float(s["t"]), 1)
                if s.get("h") is not None:
                    metrics["humidity"] = int(round(float(s["h"])))
                bat = s.get("bat")
                if bat is not None:
                    # OOK weather sensors often report 1/0 boolean battery-ok flags
                    metrics["battery"] = 100 if bat == 1 else (5 if bat == 0 else int(bat))
                self._publish_sensor_metrics(slug, label.strip(), "%s/sensor/%s/state" % (pref, slug), metrics)

        # 4. Outdoor weather summary fallback
        elif ev == "wx" and data.get("temp") is not None:
            metrics = {"temperature": round(float(data["temp"]), 1)}
            if data.get("hum") is not None:
                metrics["humidity"] = int(round(float(data["hum"])))
            src = str(data.get("tsrc") or "Outdoor")
            self._publish_sensor_metrics("wx_outdoor", "Outdoor (%s)" % src,
                                         "%s/sensor/wx_outdoor/state" % pref, metrics)

        # 5. TENGEN Intelligence Engine state
        elif ev == "intel":
            st_topic = "%s/intel/state" % pref
            place = str(data.get("placeName") or "Unknown")
            threat = str(data.get("state") or "calm")
            alerts = data.get("alerts") if isinstance(data.get("alerts"), list) else []
            activity = round(float(data.get("activity") or 0.0) * 100.0, 1)
            intel_entities = [
                ("intel_place", "TENGEN Place", "place", "mdi:map-marker-radius", None, None),
                ("intel_threat", "TENGEN Threat State", "threat", "mdi:shield-alert-outline", None, None),
                ("intel_active_alerts", "TENGEN Active Alerts", "active_alerts", "mdi:alert-octagon-outline",
                 "alerts", "measurement"),
                ("intel_activity", "TENGEN RF Activity", "activity", "mdi:radar", "%", "measurement"),
            ]
            for obj_id, name, field, icon, unit, scls in intel_entities:
                cfg = {
                    "name": name,
                    "unique_id": "%s_%s" % (nid, obj_id),
                    "state_topic": st_topic,
                    "value_template": "{{ value_json.%s }}" % field,
                    "icon": icon,
                    "device": dev,
                }
                if unit:
                    cfg["unit_of_measurement"] = unit
                if scls:
                    cfg["state_class"] = scls
                self._emit_discovery("sensor", obj_id, cfg)
            self._emit_state(st_topic, {
                "place": place,
                "threat": threat,
                "active_alerts": len(alerts),
                "activity": activity,
            })

        # 6. IR button event -> Home Assistant device trigger
        elif ev == "ir":
            proto = str(data.get("p") or "").strip()
            if not proto or data.get("rep"):
                return
            addr = int(data.get("addr") or 0)
            cmd = int(data.get("cmd") or 0)
            trig = "ir_%s_%d_%d" % (slugify(proto, "ir"), addr, cmd)
            ev_topic = "%s/event/ir" % pref
            self._emit_discovery("device_automation", trig, {
                "automation_type": "trigger",
                "type": "button_short_press",
                "subtype": trig,
                "topic": ev_topic,
                "payload": trig,
                "device": dev,
            })
            self._emit(ev_topic, trig, retain=False)

        # 7. NFC card tap -> Home Assistant device trigger (privacy-hashed UID)
        elif ev == "nfc":
            if data.get("err") or not data.get("uid"):
                return
            uid_h = nfc_uid_hash(str(data.get("uid")))
            if not uid_h:
                return
            trig = "nfc_%s" % uid_h
            ev_topic = "%s/event/nfc" % pref
            self._emit_discovery("device_automation", trig, {
                "automation_type": "trigger",
                "type": "tag_scanned",
                "subtype": trig,
                "topic": ev_topic,
                "payload": uid_h,
                "device": dev,
            })
            self._emit(ev_topic, uid_h, retain=False)

    # ---------- background socket worker ----------
    def _worker(self):
        backoff = 2.0
        last_ping = 0.0
        while not self._stop.is_set():
            if not self._client or not self._client.connected:
                if not is_local_host(self._cfg.get("host", "")):
                    self._last_error = "non-local host blocked"
                    self._connected = False
                    self._stop.wait(5.0)
                    continue
                cli = MqttClient(
                    host=self._cfg["host"],
                    port=self._cfg["port"],
                    user=self._cfg.get("user", ""),
                    password=self._cfg.get("password", ""),
                    client_id=self._cfg.get("node_id", "tengen_desk"),
                )
                try:
                    cli.connect()
                    self._client = cli
                    self._connected = True
                    self._last_error = ""
                    backoff = 2.0
                    last_ping = self._clock()
                    self.reset_discovery()
                    self._log("MQTT connected:", "%s:%s" % (self._cfg["host"], self._cfg["port"]))
                except Exception as e:
                    self._client = None
                    self._connected = False
                    self._last_error = str(e)
                    self._stop.wait(backoff)
                    backoff = min(30.0, backoff * 1.5)
                    continue

            try:
                topic, payload, retain = self._q.get(timeout=0.5)
                self._client.publish(topic, payload, retain=retain)
                last_ping = self._clock()
            except queue.Empty:
                now = self._clock()
                if now - last_ping >= 30.0:
                    if not self._client.ping():
                        self._connected = False
                        self._last_error = "ping failed"
                    last_ping = now
            except Exception as e:
                self._connected = False
                self._last_error = str(e)
                if self._client:
                    self._client.close()
                    self._client = None
