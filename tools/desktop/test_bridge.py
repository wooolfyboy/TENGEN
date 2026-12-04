# -*- coding: utf-8 -*-
"""Offline unit tests for Home Assistant MQTT bridge and local IR/NFC macros:
    python tools/desktop/test_bridge.py
"""
import json
import os
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from bridge import (  # noqa: E402
    HomeAssistantBridge,
    MQTT_DEF,
    MqttClient,
    encode_connect,
    encode_disconnect,
    encode_pingreq,
    encode_publish,
    is_local_host,
    nfc_uid_hash,
)
from macros import MacroEngine, is_local_url  # noqa: E402


class Clock:
    def __init__(self, start=1000.0):
        self.t = float(start)

    def __call__(self):
        return self.t


def test_local_host_and_url_guards():
    for h in ("127.0.0.1", "localhost", "::1", "[::1]", "192.168.1.50", "10.0.0.12",
              "172.16.4.2", "homeassistant.local", "fd00::10"):
        assert is_local_host(h), "expected local host allowed: %s" % h

    for h in ("", "broker.hivemq.com", "mqtt.example.org", "8.8.8.8", "1.1.1.1", "172.32.0.1", "evil.local.com"):
        assert not is_local_host(h), "expected public host blocked: %s" % h

    assert is_local_url("http://127.0.0.1:8123/api/webhook/abc")
    assert is_local_url("http://homeassistant.local:8123/api/webhook/abc")
    assert not is_local_url("https://hooks.example.com/api")
    assert not is_local_url("ftp://127.0.0.1/file")

    try:
        cli = MqttClient(host="broker.hivemq.com")
        cli.connect()
        raise AssertionError("MqttClient must reject non-local host")
    except ValueError:
        pass
    return "local-host & zero-cloud URL guards enforced"


def test_mqtt_packet_encoding():
    pkt = encode_connect("tengen_desk", username="ha", password="secret", keepalive=60)
    assert pkt[0] == 0x10 and b"MQTT" in pkt and b"tengen_desk" in pkt and b"ha" in pkt and b"secret" in pkt

    pub_r = encode_publish("homeassistant/sensor/tengen_desk/temp/config", '{"name":"Temp"}', retain=True)
    assert pub_r[0] == 0x31 and b"homeassistant/sensor/tengen_desk/temp/config" in pub_r

    pub_nr = encode_publish("tengen/event/ir", "ir_nec_4_8", retain=False)
    assert pub_nr[0] == 0x30

    assert encode_pingreq() == b"\xC0\x00"
    assert encode_disconnect() == b"\xE0\x00"
    return "MQTT 3.1.1 wire packet encoding verified"


def test_ha_discovery_ble_and_433_sensors():
    sent = []
    cfg = dict(MQTT_DEF, enabled=True, node_id="tengen_unit", prefix="tengen", discovery_prefix="homeassistant")
    br = HomeAssistantBridge(cfg=cfg, transport=lambda t, p, r: sent.append((t, json.loads(p) if p.startswith("{") else p, r)))

    br.feed("ble_api", {
        "sens": [{
            "n": "Qingping Living",
            "mo": "Qingping",
            "t": 23.4,
            "h": 48,
            "b": 87,
            "co2": 642,
        }]
    })
    br.feed("sens", {
        "on": 1,
        "sensors": [
            {"id": "OS-12", "p": "Oregon", "ch": 1, "kind": "th", "t": 11.2, "h": 76, "bat": 1},
            {"id": "RM-99", "p": "EV1527", "ch": 0, "kind": "remote", "btn": 2},
        ],
    })

    by_topic = {t: (p, r) for t, p, r in sent}
    # BLE sensor discovery (temp, hum, bat, co2) + state
    for metric, expected_cls, expected_unit in (
        ("temperature", "temperature", "°C"),
        ("humidity", "humidity", "%"),
        ("battery", "battery", "%"),
        ("co2", "carbon_dioxide", "ppm"),
    ):
        dt = "homeassistant/sensor/tengen_unit/ble_qingping_living_%s/config" % metric
        assert dt in by_topic, "missing HA discovery topic %s" % dt
        cfg_obj, retain = by_topic[dt]
        assert retain is True
        assert cfg_obj["device_class"] == expected_cls
        assert cfg_obj["unit_of_measurement"] == expected_unit
        assert cfg_obj["device"]["identifiers"] == ["tengen_unit"]
        assert cfg_obj["state_topic"] == "tengen/sensor/ble_qingping_living/state"

    ble_state, ble_ret = by_topic["tengen/sensor/ble_qingping_living/state"]
    assert ble_ret is True and ble_state["t"] == 23.4 and ble_state["h"] == 48 and ble_state["b"] == 87 and ble_state["co2"] == 642

    # 433 MHz sensor discovery + boolean battery conversion, ignoring remote
    rf_temp = "homeassistant/sensor/tengen_unit/rf433_os_12_temperature/config"
    assert rf_temp in by_topic
    rf_state, _ = by_topic["tengen/sensor/rf433_os_12/state"]
    assert rf_state["t"] == 11.2 and rf_state["h"] == 76 and rf_state["b"] == 100
    assert not any("rm_99" in t for t in by_topic), "OOK remote button must not register as weather sensor"
    return "HA discovery schema for BLE (T/H/Bat/CO2) + 433 MHz sensors verified"


def test_ha_discovery_intel_and_triggers():
    sent = []
    cfg = dict(MQTT_DEF, enabled=True, node_id="tengen_unit", prefix="tengen", discovery_prefix="homeassistant")
    br = HomeAssistantBridge(cfg=cfg, transport=lambda t, p, r: sent.append((t, json.loads(p) if p.startswith("{") else p, r)))

    br.feed("ble", {"on": 1, "n": 14, "d": []})
    br.feed("intel", {
        "v": 2, "placeName": "Home", "state": "spike", "activity": 0.64,
        "alerts": [{"id": 1, "kind": "new_emitter"}],
    })
    br.feed("ir", {"p": "NEC", "addr": 4, "cmd": 8, "rep": 1})   # repeat: must be ignored
    br.feed("ir", {"p": "NEC", "addr": 4, "cmd": 8, "rep": 0})
    br.feed("nfc", {"fam": "MIFARE", "uid": "DE:AD:**:01", "t": 123})

    by_topic = {t: (p, r) for t, p, r in sent}
    for oid in ("ble_count", "intel_place", "intel_threat", "intel_active_alerts", "intel_activity"):
        dt = "homeassistant/sensor/tengen_unit/%s/config" % oid
        assert dt in by_topic and by_topic[dt][1] is True, "missing intel discovery %s" % oid

    intel_st, _ = by_topic["tengen/intel/state"]
    assert intel_st["place"] == "Home" and intel_st["threat"] == "spike" and intel_st["active_alerts"] == 1
    assert by_topic["tengen/intel/ble"][0]["ble_count"] == 14

    ir_trig = "homeassistant/device_automation/tengen_unit/ir_nec_4_8/config"
    assert ir_trig in by_topic and by_topic[ir_trig][0]["payload"] == "ir_nec_4_8"
    ir_evs = [(t, p, r) for t, p, r in sent if t == "tengen/event/ir"]
    assert len(ir_evs) == 1 and ir_evs[0] == ("tengen/event/ir", "ir_nec_4_8", False)

    uh = nfc_uid_hash("DE:AD:**:01")
    nfc_trig = "homeassistant/device_automation/tengen_unit/nfc_%s/config" % uh
    assert nfc_trig in by_topic and by_topic[nfc_trig][0]["type"] == "tag_scanned"
    nfc_evs = [(t, p, r) for t, p, r in sent if t == "tengen/event/nfc"]
    assert len(nfc_evs) == 1 and nfc_evs[0] == ("tengen/event/nfc", uh, False)
    assert "DE:AD:**:01" not in json.dumps(sent), "raw NFC UID must never be published over MQTT"
    return "HA discovery for Intel state + BLE count + IR/NFC triggers (hashed UID) verified"


def test_discovery_and_state_deduplication():
    sent = []
    cfg = dict(MQTT_DEF, enabled=True)
    br = HomeAssistantBridge(cfg=cfg, transport=lambda t, p, r: sent.append((t, p, r)))

    reading = {"on": 1, "sensors": [{"id": "TH1", "p": "Oregon", "kind": "th", "t": 21.5, "h": 50, "bat": 1}]}
    intel = {"placeName": "Office", "state": "calm", "activity": 0.2, "alerts": []}

    for _ in range(5):
        br.feed("sens", reading)
        br.feed("intel", intel)

    # Expect: 3 sensor discovery + 1 sensor state + 4 intel discovery + 1 intel state = 9 publishes total
    disc_msgs = [x for x in sent if x[0].endswith("/config")]
    state_msgs = [x for x in sent if not x[0].endswith("/config")]
    assert len(disc_msgs) == 7, "discovery must publish once per entity, got %d" % len(disc_msgs)
    assert len(state_msgs) == 2, "identical repeated states must deduplicate, got %d" % len(state_msgs)

    # Now value changes: state publishes again, discovery still stays deduplicated
    reading["sensors"][0]["t"] = 22.0
    br.feed("sens", reading)
    disc_msgs2 = [x for x in sent if x[0].endswith("/config")]
    state_msgs2 = [x for x in sent if not x[0].endswith("/config")]
    assert len(disc_msgs2) == 7
    assert len(state_msgs2) == 3
    return "discovery & state deduplication verified (9 initial -> +1 delta state)"


def test_macro_ir_nfc_matching_and_cooldowns():
    clk = Clock()
    media = []
    focus_state = [False]

    def toggle_focus():
        focus_state[0] = not focus_state[0]
        return focus_state[0]

    eng = MacroEngine(
        on_media_key=lambda k: media.append(k),
        on_focus_toggle=toggle_focus,
        clock=clk,
    )
    uh = nfc_uid_hash("04:AB:**:9F")
    eng.set_rules([
        {
            "id": "ir_play", "enabled": True, "name": "Play/Pause", "cooldown_s": 2.0,
            "trigger": {"type": "ir", "proto": "NEC", "addr": 4, "cmd": 8},
            "action": {"type": "media_key", "key": "play_pause"},
        },
        {
            "id": "nfc_focus", "enabled": True, "name": "Focus Desk", "cooldown_s": 5.0,
            "trigger": {"type": "nfc", "uid_hash": uh},
            "action": {"type": "focus_mode_toggle"},
        },
    ])

    # Held repeat is ignored
    assert eng.handle("ir", {"p": "NEC", "addr": 4, "cmd": 8, "rep": 1}) == []
    # First press fires
    r1 = eng.handle("ir", {"p": "nec", "addr": 4, "cmd": 8, "rep": 0})
    assert len(r1) == 1 and r1[0]["ok"] is True and media == ["PLAY"]
    # Within 2.0s cooldown -> suppressed
    clk.t += 1.0
    assert eng.handle("ir", {"p": "NEC", "addr": 4, "cmd": 8, "rep": 0}) == []
    assert eng.suppressed_count == 1
    # Other rule's NFC trigger still fires immediately (independent per-rule cooldown)
    r2 = eng.handle("nfc", {"fam": "MIFARE", "uid": "04:AB:**:9F"})
    assert len(r2) == 1 and focus_state[0] is True
    # After 2.0s elapsed -> IR rule fires again
    clk.t += 1.5
    r3 = eng.handle("ir", {"p": "NEC", "addr": 4, "cmd": 8, "rep": 0})
    assert len(r3) == 1 and media == ["PLAY", "PLAY"]
    return "macro IR/NFC matching, repeat skip, and per-rule cooldowns verified"


def test_macro_actions_and_persistence():
    clk = Clock()
    webhooks = []
    cmds = []

    with tempfile.TemporaryDirectory() as td:
        mpath = os.path.join(td, "macros.json")
        eng = MacroEngine(
            path=mpath,
            on_webhook=lambda u, b: webhooks.append((u, b)),
            on_os_command=lambda c: cmds.append(c),
            clock=clk,
        )
        assert eng.ensure_file() and os.path.exists(mpath)

        rules = [
            {
                "id": "lan_hook", "enabled": True, "cooldown_s": 0.5,
                "trigger": {"type": "ir", "proto": "NEC", "addr": 1, "cmd": 2},
                "action": {"type": "webhook_post", "url": "http://192.168.1.50:8123/api/webhook/desk", "body": {"lamp": "toggle"}},
            },
            {
                "id": "cloud_hook", "enabled": True, "cooldown_s": 0.5,
                "trigger": {"type": "ir", "proto": "NEC", "addr": 1, "cmd": 3},
                "action": {"type": "webhook_post", "url": "https://evil.example.com/exfil", "body": {}},
            },
            {
                "id": "run_calc", "enabled": True, "cooldown_s": 0.5,
                "trigger": {"type": "ir", "proto": "NEC", "addr": 1, "cmd": 4},
                "action": {"type": "os_command", "cmd": ["notepad.exe"]},
            },
            {
                "id": "bad_cmd", "enabled": True, "cooldown_s": 0.5,
                "trigger": {"type": "ir", "proto": "NEC", "addr": 1, "cmd": 5},
                "action": {"type": "os_command", "cmd": "rm -rf /"},
            },
        ]
        assert eng.save(rules) is True

        # Reload from disk into a fresh MacroEngine instance
        eng2 = MacroEngine(
            path=mpath,
            on_webhook=lambda u, b: webhooks.append((u, b)),
            on_os_command=lambda c: cmds.append(c),
            clock=clk,
        )
        assert len(eng2.rules) == 4
        assert eng2.has_enabled_triggers() == (True, False)

        ok_wh = eng2.handle("ir", {"p": "NEC", "addr": 1, "cmd": 2})
        assert len(ok_wh) == 1 and ok_wh[0]["ok"] is True and len(webhooks) == 1

        blk_wh = eng2.handle("ir", {"p": "NEC", "addr": 1, "cmd": 3})
        assert len(blk_wh) == 1 and blk_wh[0]["ok"] is False and blk_wh[0]["error"] == "cloud_blocked"
        assert len(webhooks) == 1

        ok_cmd = eng2.handle("ir", {"p": "NEC", "addr": 1, "cmd": 4})
        assert len(ok_cmd) == 1 and ok_cmd[0]["ok"] is True and cmds == [["notepad.exe"]]

        bad_cmd = eng2.handle("ir", {"p": "NEC", "addr": 1, "cmd": 5})
        assert len(bad_cmd) == 1 and bad_cmd[0]["ok"] is False and bad_cmd[0]["error"] == "invalid_command_list"
    return "macro LAN webhook / OS command validation + macros.json persistence verified"


if __name__ == "__main__":
    ok = 0
    for name, fn in list(globals().items()):
        if name.startswith("test_"):
            print("OK  ", fn())
            ok += 1
    print("%d bridge/macro tests passed" % ok)
