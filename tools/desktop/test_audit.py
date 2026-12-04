# -*- coding: utf-8 -*-
"""Offline unit tests for Desktop RF Site Survey & Audit Report Generator:
    python tools/desktop/test_audit.py
"""
import json
import os
import re
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import audit  # noqa: E402


def assert_no_external_urls(html_text):
    assert not re.search(r'\b(?:src|href)\s*=\s*["\']https?://', html_text, re.I), "external src/href URL found"
    assert not re.search(r'url\(\s*["\']?https?://', html_text, re.I), "external css url() found"


def test_session_analysis_and_reports():
    session = {
        "schema": audit.AUDIT_SCHEMA,
        "id": "AUD-TEST1",
        "title": "Lab Survey <script>alert(1)</script>",
        "mode": "walkthrough",
        "notes": 'Floor 2 "><img src=x onerror=alert(1)>',
        "startedAt": 1700000000000,
        "endedAt": 1700000900000,
        "zones": [
            {"idx": 1, "ts": 1700000000000, "name": "Entrance", "wifiCount": 2, "bleCount": 1, "trackers": 1, "subFloor": -82, "note": "Door"},
        ],
        "wifi": {
            "AA:BB:CC:00:00:01": {"bssid": "AA:BB:CC:00:00:01", "ssid": "OpenHotspot <script>", "ch": 6, "bw": 20, "enc": "open", "rssiMax": -45, "rssiSum": -45, "samples": 1, "zones": ["Entrance"]},
            "AA:BB:CC:00:00:02": {"bssid": "AA:BB:CC:00:00:02", "ssid": "Office-1", "ch": 1, "bw": 20, "enc": "WPA2", "rssiMax": -62, "rssiSum": -62, "samples": 1, "zones": ["Entrance"]},
        },
        "ble": {
            "trk-1": {"id": "trk-1", "name": "Unknown Tag", "type": "tracker", "vendor": "Apple", "rssiMax": -50, "minDistM": 0.4, "tracker": True, "separated": True, "zones": ["Entrance"]},
        },
        "sub": {"bandIdx": 1, "freqMhz": 433.92, "samples": 2, "floorSum": -164, "burstCount": 4, "bursts": []},
        "sensors": {},
        "intel": {"places": ["Office"], "currentPlace": "Office", "peakActivity": 0.72, "anomalies": [{"id": 1, "ts": 1700000300000, "kind": "subghz_jamming", "sev": 2, "detail": "Burst spike", "zone": "Entrance"}]},
        "timeline": [
            {"ts": 1700000000000, "ble": 1, "wifi": 2, "threat": 20},
            {"ts": 1700000300000, "ble": 2, "wifi": 2, "threat": 78},
        ],
    }

    an = audit.analyze_audit(session)
    assert an["wifi"]["bestCh"] == 11, f"expected best channel 11, got {an['wifi']['bestCh']}"
    assert an["wifi"]["openCount"] == 1
    assert an["ble"]["separatedCount"] == 1
    assert an["score"] < 65

    for theme in ("denko", "kurenai"):
        for lang in ("en", "ru"):
            html_doc = audit.render_html_report(session, theme=theme, lang=lang)
            assert html_doc.startswith("<!DOCTYPE html>")
            assert f'<html lang="{lang}">' in html_doc
            assert "@media print" in html_doc
            assert "<svg" in html_doc
            assert_no_external_urls(html_doc)
            assert "<script>alert(" not in html_doc
            assert "<img src=x onerror=" not in html_doc
            assert "&lt;script&gt;alert(" in html_doc


def test_blackbox_import_and_safe_save():
    bb = audit.from_blackbox({
        "day": "20261204",
        "info": {"backend": "SD"},
        "frames": [
            [1700000000, 1, 12, 4, 0, 1, -60, 3, 10, 0, -96, -54, 90],
            [1700000100, 1, 65, 5, 1, 1, -55, 4, 20, 2, -80, -48, 88],
        ],
        "events": [{"t": 1700000100, "f": 1, "k": 11, "s": 2, "l": "Anomaly", "r": -55}],
    })
    assert bb["mode"] == "blackbox"
    assert bb["sub"]["burstCount"] == 2
    assert len(bb["intel"]["anomalies"]) == 1

    for bad in ("../evil.html", "..\\evil.html", "sub/file.html", "", "\x00bad.html"):
        try:
            audit.sanitize_filename(bad)
            raise AssertionError(f"Expected ValueError for {bad!r}")
        except ValueError:
            pass

    with tempfile.TemporaryDirectory() as tmp:
        html_doc = audit.render_html_report(bb, theme="denko", lang="en")
        saved = audit.save_report(tmp, "watch_2026.html", html_doc, default_ext=".html")
        assert os.path.isfile(saved)
        assert os.path.dirname(saved) == os.path.abspath(tmp)
        with open(saved, encoding="utf-8") as fh:
            assert "2026-12-04" in fh.read()

        # Also test CLI entrypoint
        in_json = os.path.join(tmp, "in.json")
        out_html = os.path.join(tmp, "cli_out.html")
        with open(in_json, "w", encoding="utf-8") as fh:
            json.dump(bb, fh)
        rc = audit.main([in_json, "-o", out_html, "--theme", "kurenai", "--lang", "ru"])
        assert rc == 0
        assert os.path.isfile(out_html)


if __name__ == "__main__":
    test_session_analysis_and_reports()
    test_blackbox_import_and_safe_save()
    print("test_audit.py OK")
