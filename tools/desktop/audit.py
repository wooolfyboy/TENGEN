# -*- coding: utf-8 -*-
"""
Offline RF Site Survey & Audit Report Generator for TENGEN Desktop.

Pure Python stdlib module:
  - Normalizes `tengen-audit-v1` JSON and raw Black Box Watch exports
  - Computes Wi-Fi channel interference, BLE/tracker inventory, Sub-GHz floor/bursts,
    Intel anomalies, and RF Hygiene Score (0..100, grade A..F)
  - Renders self-contained offline HTML5/print-PDF reports in DENKO or KURENAI theme (EN/RU)
  - Optionally converts HTML -> PDF offline via locally installed Chrome/Edge/Chromium

CLI:
  python tools/desktop/audit.py input.json -o report.html [--pdf report.pdf] [--theme denko|kurenai] [--lang en|ru]
"""
import argparse
import datetime
import html
import json
import os
import re
import shutil
import subprocess
import sys

AUDIT_SCHEMA = "tengen-audit-v1"
BAND_LABELS = ("315 MHz", "433.92 MHz", "868 MHz", "915 MHz")
BAND_FREQ_MHZ = (315.0, 433.92, 868.35, 915.0)
MAX_REPORT_BYTES = 8 * 1024 * 1024

BB_KIND_NAMES = {
    1: "cotravel_tracker",
    4: "proximity_alert",
    5: "subghz_burst",
    6: "ir_probe",
    7: "nfc_probe",
    8: "peak_activity",
    11: "intel_alert",
}

TX = {
    "en": {
        "rx_attest": "PASSIVE RX-ONLY · ZERO RF TX · 100% OFFLINE",
        "mode_walk": "Walkthrough Survey",
        "mode_watch": "Overnight Watch",
        "mode_bb": "Black Box Watch Archive",
        "meta_mode": "Survey Mode",
        "meta_window": "Window",
        "meta_place": "Place / Zones",
        "meta_device": "Device / Firmware",
        "notes": "Notes",
        "best_ch": "BEST CH",
        "open": "OPEN",
        "trk": "Trackers",
        "bursts": "Bursts",
        "sensors": "Sensors",
        "anomalies": "Anomalies",
        "peak_threat": "Peak threat",
        "sec_findings": "Key Findings & Recommendations",
        "sec_zones": "Walkthrough Zone Checkpoints",
        "sec_wifi": "Wi-Fi Channel Interference & Inventory",
        "sec_ble": "BLE Inventory & Tracker Assessment",
        "sec_sub": "Sub-GHz Spectrum, Timeline & 433 MHz Sensors",
        "sec_intel": "Intelligence Anomalies & Event Log",
        "wifi_map": "Wi-Fi 2.4 GHz Channel Interference Map",
        "timeline": "RF Activity & Threat Timeline",
        "no_timeline": "Insufficient timeline samples",
        "ble_types": "BLE Device Categories",
        "no_wifi": "No Wi-Fi APs recorded in this session.",
        "no_ble": "No BLE devices recorded.",
        "no_anomalies": "No intelligence anomalies recorded.",
        "print_pdf": "Print / Save PDF",
        "generated": "Generated",
        "sev_high": "HIGH",
        "sev_med": "MEDIUM",
        "sev_info": "INFO",
        "col_time": "Time",
        "col_zone": "Zone",
        "col_name": "Device",
        "col_type": "Type",
        "col_vendor": "Vendor",
        "col_dist": "Min Dist",
        "col_flags": "Flags",
        "col_detail": "Detail",
        "threat": "THREAT",
        "tracker": "TRACKER",
        "separated": "SEPARATED",
        "saved": "SAVED",
        "f_intel_t": "{n} high-severity intelligence anomalies detected",
        "f_sep_trk_t": "{n} separated BLE tracker(s) detected",
        "f_trk_t": "{n} BLE tracker tag(s) observed",
        "f_open_wifi_t": "{n} unencrypted (open) Wi-Fi AP(s) in survey area",
        "f_weak_wifi_t": "{n} legacy/weak Wi-Fi AP(s) (WEP/WPA)",
        "f_wifi_cong_t": "Severe 2.4 GHz congestion — recommend channel {ch}",
        "f_wifi_cong_d": "Peak interference score {sc}; channel {ch} has lowest overlap.",
        "f_wifi_best_t": "Optimal 2.4 GHz channel: {ch}",
        "f_wifi_best_d": "Channel {ch} exhibits lowest neighbor interference across surveyed APs.",
        "f_sub_elev_t": "Elevated Sub-GHz noise floor or burst rate",
        "f_sub_elev_d": "Avg floor {fl} dBm, {b} bursts.",
        "f_clean_t": "Clean passive RF environment",
        "f_clean_d": "No separated trackers, open APs, or high-severity RF anomalies observed.",
    },
    "ru": {
        "rx_attest": "ПАССИВНЫЙ ПРИЁМ (RX-ONLY) · 0 ПЕРЕДАЧ · 100% ОФФЛАЙН",
        "mode_walk": "Обход помещений",
        "mode_watch": "Ночной дозор",
        "mode_bb": "Архив Чёрного ящика",
        "meta_mode": "Режим обхода",
        "meta_window": "Интервал",
        "meta_place": "Место / зоны",
        "meta_device": "Устройство / прошивка",
        "notes": "Заметки",
        "best_ch": "ЛУЧШ. КАН",
        "open": "ОТКР.",
        "trk": "Трекеры",
        "bursts": "Всплески",
        "sensors": "Датчики",
        "anomalies": "Аномалии",
        "peak_threat": "Пик угрозы",
        "sec_findings": "Ключевые выводы и рекомендации",
        "sec_zones": "Контрольные точки обхода",
        "sec_wifi": "Интерференция каналов и сети Wi-Fi",
        "sec_ble": "Устройства BLE и оценка трекеров",
        "sec_sub": "Спектр Sub-GHz, хронология и датчики 433 МГц",
        "sec_intel": "Интеллектуальные аномалии и журнал",
        "wifi_map": "Карта интерференции каналов Wi-Fi 2.4 ГГц",
        "timeline": "Хронология активности эфира и угроз",
        "no_timeline": "Недостаточно точек хронологии",
        "ble_types": "Категории устройств BLE",
        "no_wifi": "Точки доступа Wi-Fi в этой сессии не зафиксированы.",
        "no_ble": "Устройства BLE не зафиксированы.",
        "no_anomalies": "Аномалии не зафиксированы.",
        "print_pdf": "Печать / PDF",
        "generated": "Сформировано",
        "sev_high": "ВЫСОК.",
        "sev_med": "СРЕДН.",
        "sev_info": "ИНФО",
        "col_time": "Время",
        "col_zone": "Зона",
        "col_name": "Устройство",
        "col_type": "Тип",
        "col_vendor": "Вендор",
        "col_dist": "Мин. дист.",
        "col_flags": "Флаги",
        "col_detail": "Детали",
        "threat": "УГРОЗА",
        "tracker": "ТРЕКЕР",
        "separated": "ОТОРВАН",
        "saved": "СВОЙ",
        "f_intel_t": "Обнаружено критических аномалий: {n}",
        "f_sep_trk_t": "Обнаружены оторванные BLE-трекеры: {n}",
        "f_trk_t": "Зафиксированы BLE-трекеры: {n}",
        "f_open_wifi_t": "Обнаружены открытые (без шифрования) сети Wi-Fi: {n}",
        "f_weak_wifi_t": "Обнаружены сети со слабым шифрованием (WEP/WPA): {n}",
        "f_wifi_cong_t": "Сильная загруженность 2.4 ГГц — рекомендуется канал {ch}",
        "f_wifi_cong_d": "Пиковый индекс помех {sc}; канал {ch} имеет минимальное перекрытие.",
        "f_wifi_best_t": "Оптимальный канал Wi-Fi 2.4 ГГц: {ch}",
        "f_wifi_best_d": "Канал {ch} имеет минимальные помехи от соседних сетей.",
        "f_sub_elev_t": "Повышенный шумовой порог или всплески Sub-GHz",
        "f_sub_elev_d": "Средний фон {fl} дБм, всплесков: {b}.",
        "f_clean_t": "Чистый пассивный радиоэфир",
        "f_clean_d": "Оторванных трекеров, открытых сетей Wi-Fi и критических аномалий не выявлено.",
    },
}


def esc(v):
    return html.escape("" if v is None else str(v), quote=True)


def _num(v, d=0.0):
    try:
        n = float(v)
        return n if n == n else d
    except Exception:
        return d


def _opt_num(v):
    if v is None or v == "":
        return None
    try:
        n = float(v)
        return n if n == n else None
    except Exception:
        return None


def _fmt_dur(ms):
    sec = max(0, int(round((ms or 0) / 1000.0)))
    h = sec // 3600
    m = (sec % 3600) // 60
    s = sec % 60
    if h > 0:
        return f"{h}h {m:02d}m {s:02d}s"
    return f"{m}m {s:02d}s"


def _fmt_dt(ms, lang="en"):
    if not ms:
        return "—"
    dt = datetime.datetime.fromtimestamp(ms / 1000.0)
    if lang == "ru":
        return dt.strftime("%d.%m.%Y %H:%M:%S")
    return dt.strftime("%Y-%m-%d %H:%M:%S")


def _fmt_time(ms):
    if not ms:
        return "--:--:--"
    return datetime.datetime.fromtimestamp(ms / 1000.0).strftime("%H:%M:%S")


def from_blackbox(bb_data, title=None, notes=None):
    raw_frames = bb_data.get("frames") or bb_data.get("f") or []
    raw_events = bb_data.get("events") or bb_data.get("e") or []
    info = bb_data.get("info") or {}
    day = str(bb_data.get("day") or "")

    frames = []
    for f in raw_frames:
        if isinstance(f, (list, tuple)) and len(f) >= 13:
            frames.append({
                "ts": int(_num(f[0])), "flags": int(_num(f[1])), "threat": int(_num(f[2])),
                "ble": int(_num(f[3])), "trk": int(_num(f[4])), "known": int(_num(f[5])),
                "peak": int(_num(f[6])), "wifi": int(_num(f[7])), "pps": int(_num(f[8])),
                "sub": int(_num(f[9])), "floor": int(_num(f[10])), "aud": int(_num(f[11])),
                "bat": int(_num(f[12])),
            })
        elif isinstance(f, dict):
            frames.append({
                "ts": int(_num(f.get("ts"))), "flags": int(_num(f.get("flags"))), "threat": int(_num(f.get("threat"))),
                "ble": int(_num(f.get("ble"))), "trk": int(_num(f.get("trk"))), "known": int(_num(f.get("known"))),
                "peak": int(_num(f.get("peak"))), "wifi": int(_num(f.get("wifi"))), "pps": int(_num(f.get("pps"))),
                "sub": int(_num(f.get("sub"))), "floor": int(_num(f.get("floor"))), "aud": int(_num(f.get("aud"))),
                "bat": int(_num(f.get("bat", -1))),
            })

    now_ms = int(datetime.datetime.now().timestamp() * 1000)
    if frames:
        t0 = frames[0]["ts"] * 1000 if (frames[0]["flags"] & 1) else max(0, now_ms - len(frames) * 10000)
        t1 = frames[-1]["ts"] * 1000 if (frames[-1]["flags"] & 1) else now_ms
    else:
        t0 = now_ms
        t1 = now_ms

    day_str = f"{day[:4]}-{day[4:6]}-{day[6:8]}" if len(day) == 8 else ""
    sess_title = title or bb_data.get("title") or (f"Overnight Watch Audit · {day_str}" if day_str else "Black Box Watch Audit")
    sess_notes = notes if notes is not None else (bb_data.get("notes") or f"Imported from TENGEN Black Box ({info.get('backend', 'LittleFS')}, {len(frames)} frames, {len(raw_events)} events).")

    timeline = []
    floor_vals = []
    burst_count = 0
    peak_threat = 0
    for f in frames:
        ts_ms = f["ts"] * 1000 if (f["flags"] & 1) else t0 + f["ts"] * 1000
        fl = f["floor"] if f["floor"] > -125 else None
        if fl is not None:
            floor_vals.append(fl)
        burst_count += max(0, f["sub"])
        peak_threat = max(peak_threat, f["threat"])
        timeline.append({
            "ts": ts_ms, "ble": f["ble"], "trk": f["trk"], "wifi": f["wifi"],
            "subFloor": fl, "subBursts": f["sub"],
            "audioDb": f["aud"] if f["aud"] > -99 else None,
            "threat": f["threat"], "zone": "Watch Station",
        })

    anomalies = []
    bb_events = []
    for i, ev in enumerate(raw_events):
        if not isinstance(ev, dict):
            continue
        ts_raw = int(_num(ev.get("t")))
        flags = int(_num(ev.get("f")))
        ts_ms = ts_raw * 1000 if (flags & 1) else t0 + ts_raw * 1000
        k = int(_num(ev.get("k")))
        s = int(_num(ev.get("s")))
        kind = BB_KIND_NAMES.get(k, "bb_event")
        detail = str(ev.get("l") or "")
        bb_events.append({
            "id": i + 1, "ts": ts_ms, "kindCode": k, "kind": kind,
            "sev": s, "detail": detail, "rssi": _opt_num(ev.get("r")), "zone": "Watch Station",
        })
        if s >= 2 or k in (1, 8, 11):
            anomalies.append({
                "id": 1000 + i, "ts": ts_ms, "kind": kind, "sev": 2 if s >= 2 else 1,
                "detail": detail, "place": "", "zone": "Watch Station",
            })

    zones = []
    if frames:
        zones.append({
            "idx": 1, "ts": t0, "name": "Watch Station", "note": "Black Box Archive",
            "place": "", "wifiCount": max(f["wifi"] for f in frames),
            "bleCount": max(f["ble"] for f in frames), "trackers": max(f["trk"] for f in frames),
            "subFloor": floor_vals[0] if floor_vals else None,
            "audioDb": frames[0]["aud"] if frames[0]["aud"] > -99 else None,
        })

    return {
        "schema": AUDIT_SCHEMA,
        "id": "AUD-BB-" + (day or "WATCH"),
        "title": sess_title,
        "mode": "blackbox",
        "notes": sess_notes,
        "bandIdx": 1,
        "status": "done",
        "startedAt": t0,
        "endedAt": max(t0, t1),
        "pausedMs": 0,
        "currentZone": "Watch Station",
        "zones": zones,
        "wifi": {},
        "ble": {},
        "sub": {
            "bandIdx": 1,
            "freqMhz": 433.92,
            "samples": len(floor_vals),
            "floorSum": sum(floor_vals),
            "floorMin": min(floor_vals) if floor_vals else None,
            "floorMax": max(floor_vals) if floor_vals else None,
            "peakRssi": max((f["peak"] for f in frames), default=None),
            "burstCount": burst_count,
            "bursts": [],
        },
        "sensors": {},
        "audio": {"samples": 0, "sumDb": 0, "minDb": None, "maxDb": None},
        "intel": {
            "places": [], "currentPlace": "",
            "peakActivity": round(peak_threat / 100.0, 3),
            "peakZ": {"ble": 0, "subFloor": 0, "subBursts": 0, "audio": 0},
            "anomalies": anomalies,
        },
        "bbEvents": bb_events,
        "timeline": timeline,
        "device": {"name": "TENGEN", "ver": "", "batStart": frames[0]["bat"] if frames else None, "batEnd": frames[-1]["bat"] if frames else None},
    }


def normalize_session(raw):
    if not isinstance(raw, dict):
        raise ValueError("Audit input must be a JSON object")
    if raw.get("schema") == AUDIT_SCHEMA:
        s = dict(raw)
        s.setdefault("id", "AUD-LOCAL")
        s.setdefault("title", "RF Site Survey")
        s.setdefault("mode", "walkthrough")
        s.setdefault("notes", "")
        s.setdefault("bandIdx", 1)
        s.setdefault("zones", [])
        s.setdefault("wifi", {})
        s.setdefault("ble", {})
        s.setdefault("sub", {"bandIdx": 1, "freqMhz": 433.92, "samples": 0, "floorSum": 0, "burstCount": 0, "bursts": []})
        s.setdefault("sensors", {})
        s.setdefault("audio", {"samples": 0, "sumDb": 0})
        s.setdefault("intel", {"places": [], "currentPlace": "", "peakActivity": 0, "anomalies": []})
        s.setdefault("timeline", [])
        s.setdefault("device", {"name": "TENGEN", "ver": ""})
        return s
    if "frames" in raw or "f" in raw:
        return from_blackbox(raw)
    raise ValueError("Unsupported audit JSON schema")


def analyze_audit(session):
    s = session or {}
    wifi_list = []
    for ap in (s.get("wifi") or {}).values():
        if not isinstance(ap, dict):
            continue
        samples = max(1, int(_num(ap.get("samples"), 1)))
        rmax = _num(ap.get("rssiMax"), _num(ap.get("r"), -100))
        rsum = _num(ap.get("rssiSum"), rmax * samples)
        row = dict(ap)
        row["ch"] = int(_num(ap.get("ch"), 0))
        row["bw"] = int(_num(ap.get("bw"), 20))
        row["rssiMax"] = rmax
        row["rssiAvg"] = round(rsum / samples, 1)
        enc = str(ap.get("enc") or "unknown")
        row["enc"] = enc
        row["open"] = bool(ap.get("open")) or enc.lower() in ("open", "none")
        row["weak"] = bool(ap.get("weak")) or (not row["open"] and enc.lower() in ("wep", "wpa", "wpa1"))
        wifi_list.append(row)
    wifi_list.sort(key=lambda a: a["rssiMax"], reverse=True)

    channels = []
    scores24 = {}
    for ch in range(1, 14):
        sc = 0.0
        direct = 0
        overlap = 0
        max_r = -110.0
        for ap in wifi_list:
            ach = ap["ch"]
            if ach < 1 or ach > 13:
                continue
            dist = abs(ach - ch)
            if dist == 0:
                direct += 1
            if dist < 5:
                overlap += 1
                sc += (5 - dist) * max(0.0, ap["rssiMax"] + 100.0)
                if dist == 0:
                    max_r = max(max_r, ap["rssiMax"])
        isc = int(round(sc))
        grade = "clear" if isc < 120 else "moderate" if isc < 320 else "congested" if isc < 600 else "severe"
        channels.append({"ch": ch, "directAps": direct, "overlapAps": overlap, "maxRssi": None if max_r <= -105 else max_r, "score": isc, "grade": grade})
        scores24[ch] = isc

    best_ch = 1
    for c in (1, 6, 11):
        if scores24.get(c, 99999) < scores24.get(best_ch, 99999):
            best_ch = c
    max_ch_score = max((c["score"] for c in channels), default=0)
    open_aps = [a for a in wifi_list if a["open"]]
    weak_aps = [a for a in wifi_list if a["weak"]]

    ble_list = []
    for d in (s.get("ble") or {}).values():
        if not isinstance(d, dict):
            continue
        row = dict(d)
        row["rssiMax"] = _num(d.get("rssiMax"), -95)
        row["minDistM"] = _num(d.get("minDistM"), 10.0)
        row["tracker"] = bool(d.get("tracker")) or d.get("type") == "tracker"
        row["separated"] = bool(d.get("separated"))
        row["saved"] = bool(d.get("saved")) or bool(d.get("label"))
        ble_list.append(row)
    ble_list.sort(key=lambda d: (1 if d["tracker"] else 0, d["rssiMax"]), reverse=True)

    trackers = [d for d in ble_list if d["tracker"]]
    sep_trackers = [d for d in trackers if d["separated"]]
    by_type_map = {}
    for d in ble_list:
        t = str(d.get("type") or "unknown")
        by_type_map[t] = by_type_map.get(t, 0) + 1
    by_type = [{"type": k, "count": v} for k, v in sorted(by_type_map.items(), key=lambda kv: kv[1], reverse=True)]

    sb = s.get("sub") or {}
    sb_samples = int(_num(sb.get("samples"), 0))
    avg_floor = round(_num(sb.get("floorSum")) / sb_samples, 1) if sb_samples > 0 else None
    burst_count = int(_num(sb.get("burstCount"), 0))
    elevated_floor = avg_floor is not None and avg_floor > -85.0
    sensors = sorted((s.get("sensors") or {}).values(), key=lambda x: _num(x.get("packets")), reverse=True)

    intel = s.get("intel") or {}
    anomalies = sorted(intel.get("anomalies") or [], key=lambda a: (_num(a.get("sev")), _num(a.get("ts"))), reverse=True)
    high_anom = [a for a in anomalies if _num(a.get("sev")) >= 2]
    timeline = s.get("timeline") or []
    peak_threat = max([int(_num(p.get("threat"))) for p in timeline] + [int(round(_num(intel.get("peakActivity")) * 100))])

    score = 100
    findings = []
    if high_anom:
        score -= min(45, len(high_anom) * 20)
        findings.append({"sev": "high", "code": "intel_high_anomalies", "count": len(high_anom),
                         "detail": "; ".join(f"{a.get('kind', '')}" + (f" ({a.get('detail')})" if a.get("detail") else "") for a in high_anom[:3])})
    if sep_trackers:
        score -= 15
        findings.append({"sev": "high", "code": "ble_separated_trackers", "count": len(sep_trackers),
                         "detail": ", ".join(f"{t.get('label') or t.get('name') or t.get('id')} {int(t['rssiMax'])} dBm" for t in sep_trackers[:3])})
    elif trackers:
        score -= 6
        findings.append({"sev": "med", "code": "ble_trackers_present", "count": len(trackers),
                         "detail": ", ".join(f"{t.get('label') or t.get('name') or t.get('id')} ({t['minDistM']} m)" for t in trackers[:4])})
    if open_aps:
        score -= 12
        findings.append({"sev": "high", "code": "wifi_open_aps", "count": len(open_aps),
                         "detail": ", ".join(a.get("ssid") or "<hidden>" for a in open_aps[:4])})
    if weak_aps:
        score -= 8
        findings.append({"sev": "med", "code": "wifi_weak_aps", "count": len(weak_aps),
                         "detail": ", ".join(f"{a.get('ssid') or '<hidden>'} [{a.get('enc')}]" for a in weak_aps[:4])})
    if max_ch_score >= 600:
        score -= 10
        findings.append({"sev": "med", "code": "wifi_severe_congestion", "bestCh": best_ch, "maxScore": max_ch_score})
    elif wifi_list:
        if max_ch_score >= 320:
            score -= 4
        findings.append({"sev": "info", "code": "wifi_best_channel", "bestCh": best_ch, "maxScore": max_ch_score})
    if elevated_floor or burst_count >= 20:
        score -= 8
        findings.append({"sev": "med", "code": "subghz_elevated", "avgFloor": avg_floor, "burstCount": burst_count})
    if not any(f["sev"] in ("high", "med") for f in findings):
        findings.append({"sev": "info", "code": "rf_clean"})

    score = max(0, min(100, int(round(score))))
    grade = "A" if score >= 90 else "B" if score >= 75 else "C" if score >= 60 else "D" if score >= 40 else "F"
    started = _num(s.get("startedAt"), 0)
    ended = _num(s.get("endedAt"), started)
    dur_ms = max(0, (ended - started) - _num(s.get("pausedMs"), 0)) if started else 0
    bidx = int(_num(sb.get("bandIdx"), s.get("bandIdx", 1)))
    band_lbl = BAND_LABELS[bidx] if 0 <= bidx < len(BAND_LABELS) else "433.92 MHz"

    return {
        "score": score, "grade": grade, "durationMs": dur_ms,
        "wifi": {"total": len(wifi_list), "openCount": len(open_aps), "weakCount": len(weak_aps), "bestCh": best_ch, "maxChannelScore": max_ch_score, "channels": channels, "list": wifi_list},
        "ble": {"total": len(ble_list), "trackerCount": len(trackers), "separatedCount": len(sep_trackers), "byType": by_type, "list": ble_list},
        "sub": {"bandLabel": band_lbl, "freqMhz": _num(sb.get("freqMhz"), 433.92), "avgFloor": avg_floor, "burstCount": burst_count, "bursts": sb.get("bursts") or [], "sensorCount": len(sensors), "sensors": sensors},
        "intel": {"places": intel.get("places") or [], "currentPlace": intel.get("currentPlace") or "", "peakThreat": peak_threat, "anomalyCount": len(anomalies), "anomalies": anomalies},
        "findings": findings,
    }


def _tokens(theme):
    if theme == "kurenai":
        return {"bg": "#ffffff", "card": "#f7f7f7", "ink": "#0b0b0b", "mut": "#525252", "line": "#171717", "acc": "#d91e28", "warn": "#b81d24", "ok": "#161616", "bad": "#d91e28"}
    return {"bg": "#ffffff", "card": "#f4f8fb", "ink": "#0f1923", "mut": "#4a6070", "line": "#c9d9e3", "acc": "#0b7285", "warn": "#d96b00", "ok": "#1f7a3e", "bad": "#c92a2a"}


def _seal_svg(theme):
    fill = "#d91e28" if theme == "kurenai" else "#0b7285"
    return (
        f'<svg viewBox="0 0 40 68" width="32" height="54" role="img" aria-label="TENGEN Seal">'
        f'<title>TENGEN 天眼</title>'
        f'<polygon points="0,0 34,0 40,6 40,68 6,68 0,62" fill="{fill}"/>'
        f'<polygon points="3,3 33,3 37,7 37,65 7,65 3,61" fill="none" stroke="#ffffff" stroke-width="1.4"/>'
        f'<text x="20" y="25" text-anchor="middle" fill="#ffffff" font-family="sans-serif" font-size="18" font-weight="700">天</text>'
        f'<text x="20" y="53" text-anchor="middle" fill="#ffffff" font-family="sans-serif" font-size="18" font-weight="700">眼</text>'
        f'</svg>'
    )


def _wifi_svg(analysis, P, t):
    chs = analysis["wifi"]["channels"]
    best_ch = analysis["wifi"]["bestCh"]
    max_sc = max([150] + [c["score"] for c in chs])
    W, H, padL, padR, padT, padB = 720, 200, 42, 16, 28, 34
    cw, ch_h = W - padL - padR, H - padT - padB
    slot_w = cw / 13.0
    parts = [
        f'<svg viewBox="0 0 {W} {H}" class="au-svg" role="img" aria-label="{esc(t["wifi_map"])}">',
        f'<title>{esc(t["wifi_map"])}</title>',
        f'<rect x="0" y="0" width="{W}" height="{H}" fill="{P["card"]}" stroke="{P["line"]}" stroke-width="1"/>',
    ]
    for i in range(4):
        y = padT + (ch_h * i) / 3.0
        val = round(max_sc * (1.0 - i / 3.0))
        parts.append(f'<line x1="{padL}" y1="{y:.1f}" x2="{W - padR}" y2="{y:.1f}" stroke="{P["line"]}" stroke-dasharray="3 3" stroke-width="0.8"/>')
        parts.append(f'<text x="{padL - 6}" y="{y + 3:.1f}" text-anchor="end" fill="{P["mut"]}" font-family="monospace" font-size="10">{val}</text>')
    for row in chs:
        idx = row["ch"] - 1
        bx = padL + idx * slot_w + slot_w * 0.16
        bw = slot_w * 0.68
        frac = min(1.0, row["score"] / float(max_sc))
        bh = max(4.0 if row["score"] > 0 else 1.0, frac * ch_h)
        by = padT + ch_h - bh
        is_best = row["ch"] == best_ch
        is_main = row["ch"] in (1, 6, 11)
        fill = P["bad"] if row["grade"] == "severe" else P["warn"] if row["grade"] == "congested" else P["ok"] if is_best else P["acc"]
        if is_best:
            parts.append(f'<rect x="{padL + idx * slot_w + 2:.1f}" y="{padT - 4}" width="{slot_w - 4:.1f}" height="{ch_h + 8}" fill="none" stroke="{P["ok"]}" stroke-width="1.5" stroke-dasharray="3 2"/>')
        parts.append(f'<rect x="{bx:.1f}" y="{by:.1f}" width="{bw:.1f}" height="{bh:.1f}" fill="{fill}" opacity="{"0.88" if row["score"] > 0 else "0.25"}"/>')
        if row["directAps"] > 0:
            parts.append(f'<text x="{bx + bw / 2:.1f}" y="{by - 4:.1f}" text-anchor="middle" fill="{P["ink"]}" font-family="monospace" font-size="10" font-weight="700">{row["directAps"]} AP</text>')
        parts.append(f'<text x="{bx + bw / 2:.1f}" y="{H - 14}" text-anchor="middle" fill="{P["ink"] if is_main else P["mut"]}" font-family="monospace" font-size="11" font-weight="{"700" if is_main else "400"}">{row["ch"]}</text>')
    parts.append(f'<text x="{padL}" y="17" fill="{P["ink"]}" font-family="sans-serif" font-size="11" font-weight="700">{esc(t["wifi_map"])}</text>')
    parts.append(f'<text x="{W - padR}" y="17" text-anchor="end" fill="{P["ok"]}" font-family="monospace" font-size="11" font-weight="700">★ {esc(t["best_ch"])}: {best_ch}</text>')
    parts.append("</svg>")
    return "".join(parts)


def _timeline_svg(session, P, t):
    pts = session.get("timeline") or []
    W, H, padL, padR, padT, padB = 720, 200, 42, 16, 28, 30
    cw, ch_h = W - padL - padR, H - padT - padB
    parts = [
        f'<svg viewBox="0 0 {W} {H}" class="au-svg" role="img" aria-label="{esc(t["timeline"])}">',
        f'<title>{esc(t["timeline"])}</title>',
        f'<rect x="0" y="0" width="{W}" height="{H}" fill="{P["card"]}" stroke="{P["line"]}" stroke-width="1"/>',
        f'<text x="{padL}" y="17" fill="{P["ink"]}" font-family="sans-serif" font-size="11" font-weight="700">{esc(t["timeline"])}</text>',
    ]
    if len(pts) < 2:
        parts.append(f'<text x="{W / 2}" y="{H / 2 + 4}" text-anchor="middle" fill="{P["mut"]}" font-family="monospace" font-size="12">{esc(t["no_timeline"])}</text></svg>')
        return "".join(parts)
    for i in range(5):
        y = padT + (ch_h * i) / 4.0
        parts.append(f'<line x1="{padL}" y1="{y:.1f}" x2="{W - padR}" y2="{y:.1f}" stroke="{P["line"]}" stroke-width="0.7"/>')
        parts.append(f'<text x="{padL - 6}" y="{y + 3:.1f}" text-anchor="end" fill="{P["mut"]}" font-family="monospace" font-size="10">{100 - i * 25}%</text>')
    max_ble = max([10] + [int(_num(p.get("ble"))) for p in pts])
    max_wifi = max([10] + [int(_num(p.get("wifi"))) for p in pts])
    n = len(pts)
    x_at = lambda i: padL + (i * cw) / float(n - 1)
    th_pts = [f"{x_at(i):.1f},{padT + ch_h - min(100.0, max(0.0, _num(p.get('threat')))) / 100.0 * ch_h:.1f}" for i, p in enumerate(pts)]
    parts.append(f'<path d="M{x_at(0):.1f},{padT + ch_h:.1f} L{" L".join(th_pts)} L{x_at(n - 1):.1f},{padT + ch_h:.1f} Z" fill="{P["warn"]}" opacity="0.18"/>')
    parts.append(f'<polyline fill="none" stroke="{P["warn"]}" stroke-width="2" points="{" ".join(th_pts)}"/>')
    ble_pts = [f"{x_at(i):.1f},{padT + ch_h - min(1.0, _num(p.get('ble')) / float(max_ble)) * ch_h * 0.9:.1f}" for i, p in enumerate(pts)]
    parts.append(f'<polyline fill="none" stroke="{P["acc"]}" stroke-width="1.5" points="{" ".join(ble_pts)}"/>')
    wf_pts = [f"{x_at(i):.1f},{padT + ch_h - min(1.0, _num(p.get('wifi')) / float(max_wifi)) * ch_h * 0.85:.1f}" for i, p in enumerate(pts)]
    parts.append(f'<polyline fill="none" stroke="{P["ok"]}" stroke-width="1.3" stroke-dasharray="4 3" points="{" ".join(wf_pts)}"/>')
    for k in range(5):
        idx = int((k * (n - 1)) / 4)
        x = padL + (k * cw) / 4.0
        parts.append(f'<text x="{x:.1f}" y="{H - 9}" text-anchor="middle" fill="{P["mut"]}" font-family="monospace" font-size="10">{esc(_fmt_time(pts[idx].get("ts")))}</text>')
    parts.append(f'<text x="{W - padR}" y="17" text-anchor="end" font-family="monospace" font-size="10"><tspan fill="{P["warn"]}">■ {esc(t["threat"])}</tspan>  <tspan fill="{P["acc"]}">■ BLE</tspan>  <tspan fill="{P["ok"]}">■ WI-FI</tspan></text></svg>')
    return "".join(parts)


def _ble_svg(analysis, P, t):
    by_type = analysis["ble"]["byType"]
    total = sum(r["count"] for r in by_type)
    W, H = 720, 64
    cols = (P["acc"], P["warn"], P["ok"], P["bad"], P["mut"], "#7c5cff", "#00a896")
    parts = [
        f'<svg viewBox="0 0 {W} {H}" class="au-svg" role="img" aria-label="{esc(t["ble_types"])}">',
        f'<title>{esc(t["ble_types"])}</title>',
        f'<rect x="0" y="0" width="{W}" height="{H}" fill="{P["card"]}" stroke="{P["line"]}" stroke-width="1"/>',
    ]
    if not total:
        parts.append(f'<text x="{W / 2}" y="36" text-anchor="middle" fill="{P["mut"]}" font-family="monospace" font-size="11">{esc(t["no_ble"])}</text></svg>')
        return "".join(parts)
    x = 12.0
    bw = W - 24.0
    for i, item in enumerate(by_type):
        seg_w = max(4.0, (item["count"] / float(total)) * bw)
        col = P["bad"] if item["type"] == "tracker" else cols[i % len(cols)]
        parts.append(f'<rect x="{x:.1f}" y="12" width="{seg_w:.1f}" height="18" fill="{col}"/>')
        x += seg_w
    lx = 12
    for i, item in enumerate(by_type[:7]):
        col = P["bad"] if item["type"] == "tracker" else cols[i % len(cols)]
        lbl = f"{item['type']} ({item['count']})"
        parts.append(f'<rect x="{lx}" y="40" width="9" height="9" fill="{col}"/>')
        parts.append(f'<text x="{lx + 13}" y="48" fill="{P["ink"]}" font-family="monospace" font-size="10">{esc(lbl)}</text>')
        lx += max(76, int(len(lbl) * 6.8) + 22)
    parts.append("</svg>")
    return "".join(parts)


def _finding_text(f, t):
    c = f.get("code")
    if c == "intel_high_anomalies":
        return t["f_intel_t"].format(n=f["count"]), f.get("detail", "")
    if c == "ble_separated_trackers":
        return t["f_sep_trk_t"].format(n=f["count"]), f.get("detail", "")
    if c == "ble_trackers_present":
        return t["f_trk_t"].format(n=f["count"]), f.get("detail", "")
    if c == "wifi_open_aps":
        return t["f_open_wifi_t"].format(n=f["count"]), f.get("detail", "")
    if c == "wifi_weak_aps":
        return t["f_weak_wifi_t"].format(n=f["count"]), f.get("detail", "")
    if c == "wifi_severe_congestion":
        return t["f_wifi_cong_t"].format(ch=f["bestCh"]), t["f_wifi_cong_d"].format(sc=f["maxScore"], ch=f["bestCh"])
    if c == "wifi_best_channel":
        return t["f_wifi_best_t"].format(ch=f["bestCh"]), t["f_wifi_best_d"].format(ch=f["bestCh"])
    if c == "subghz_elevated":
        fl = f["avgFloor"] if f.get("avgFloor") is not None else "—"
        return t["f_sub_elev_t"], t["f_sub_elev_d"].format(fl=fl, b=f["burstCount"])
    return t["f_clean_t"], t["f_clean_d"]


def render_html_report(raw_session, theme="denko", lang="en"):
    session = normalize_session(raw_session)
    theme = "kurenai" if theme == "kurenai" else "denko"
    lang = "ru" if lang == "ru" else "en"
    t = TX[lang]
    P = _tokens(theme)
    A = analyze_audit(session)

    mode_lbl = t["mode_bb"] if session.get("mode") == "blackbox" else t["mode_watch"] if session.get("mode") == "watch" else t["mode_walk"]
    places = ", ".join(A["intel"]["places"]) if A["intel"]["places"] else (A["intel"]["currentPlace"] or "—")
    gen_str = _fmt_dt(int(datetime.datetime.now().timestamp() * 1000), lang)

    findings_html = []
    for f in A["findings"]:
        title_txt, desc_txt = _finding_text(f, t)
        sev = f["sev"]
        col = P["bad"] if sev == "high" else P["warn"] if sev == "med" else P["ok"]
        sev_lbl = t["sev_high"] if sev == "high" else t["sev_med"] if sev == "med" else t["sev_info"]
        desc_el = f'<div class="f-desc">{esc(desc_txt)}</div>' if desc_txt else ""
        findings_html.append(f'<li class="finding"><span class="sev" style="border-color:{col};color:{col}">{esc(sev_lbl)}</span><div><strong>{esc(title_txt)}</strong>{desc_el}</div></li>')

    zones = session.get("zones") or []
    zones_html = ""
    if zones:
        z_rows = "".join(
            f'<tr><td>{z.get("idx", i + 1)}</td><td>{esc(_fmt_time(z.get("ts")))}</td><th>{esc(z.get("name", ""))}</th>'
            f'<td>{int(_num(z.get("wifiCount")))}</td><td>{int(_num(z.get("bleCount")))}</td><td>{int(_num(z.get("trackers")))}</td>'
            f'<td>{z.get("subFloor") if z.get("subFloor") is not None else "—"}</td><td>{esc(z.get("note") or z.get("place") or "")}</td></tr>'
            for i, z in enumerate(zones)
        )
        zones_html = (
            f'<section><h2>{esc(t["sec_zones"])}</h2>'
            f'<div tabindex="0" role="region" aria-label="{esc(t["sec_zones"])}" class="tbl-wrap">'
            f'<table><thead><tr><th>#</th><th>{esc(t["col_time"])}</th><th>{esc(t["col_zone"])}</th><th>Wi-Fi</th><th>BLE</th><th>{esc(t["trk"])}</th><th>433 dBm</th><th>{esc(t["notes"])}</th></tr></thead>'
            f'<tbody>{z_rows}</tbody></table></div></section>'
        )

    def _wifi_sec(ap):
        if ap["open"]:
            return f'<span class="tag bad">{esc(t["open"])}</span>'
        if ap["weak"]:
            return f'<span class="tag warn">{esc(ap["enc"])}</span>'
        return esc(ap["enc"])

    def _ble_flags(d):
        tags = []
        if d["tracker"]:
            tags.append(f'<span class="tag bad">{esc(t["tracker"])}</span>')
        if d["separated"]:
            tags.append(f'<span class="tag bad">{esc(t["separated"])}</span>')
        if d["saved"]:
            tags.append(f'<span class="tag ok">{esc(t["saved"])}</span>')
        return " ".join(tags) or "—"

    wifi_rows = "".join(
        f'<tr><th>{esc(ap.get("ssid") or "<hidden>")}</th><td class="mono">{esc(ap.get("bssid", ""))}</td>'
        f'<td>{ap["ch"]}</td><td>{ap["bw"]} MHz</td><td>{_wifi_sec(ap)}</td>'
        f'<td>{int(ap["rssiMax"])} / {ap["rssiAvg"]} dBm</td><td>{esc(", ".join(ap.get("zones") or []))}</td></tr>'
        for ap in A["wifi"]["list"][:120]
    )

    ble_rows = "".join(
        f'<tr><th>{esc(d.get("label") or d.get("name") or d.get("type") or "device")}</th>'
        f'<td>{esc(d.get("type", ""))}</td><td>{esc(d.get("vendor") or "—")}</td>'
        f'<td>{int(d["rssiMax"])} dBm</td><td>~{d["minDistM"]} m</td><td>{_ble_flags(d)}</td>'
        f'<td>{esc(", ".join(d.get("zones") or []))}</td></tr>'
        for d in A["ble"]["list"][:140]
    )

    anom_rows = "".join(
        f'<tr><td>{esc(_fmt_time(a.get("ts")))}</td><td><span class="tag {"bad" if _num(a.get("sev")) >= 2 else "warn"}">SEV {int(_num(a.get("sev")))}</span></td>'
        f'<th>{esc(a.get("kind", ""))}</th><td>{esc(a.get("detail") or "—")}</td><td>{esc(a.get("zone") or a.get("place") or "")}</td></tr>'
        for a in A["intel"]["anomalies"][:80]
    )

    dev = session.get("device") or {}
    notes_html = f'<div class="notes-box"><strong>{esc(t["notes"])}:</strong> {esc(session.get("notes"))}</div>' if session.get("notes") else ""

    return f"""<!DOCTYPE html>
<html lang="{lang}">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>{esc(session.get("title", "TENGEN RF Audit"))} — TENGEN RF Audit</title>
<style>
  @page {{ size: A4; margin: 12mm; }}
  * {{ box-sizing: border-box; }}
  html, body {{
    margin: 0; padding: 0; background: {P["bg"]}; color: {P["ink"]};
    font: 12.5px/1.45 -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, Arial, sans-serif;
    print-color-adjust: exact; -webkit-print-color-adjust: exact;
  }}
  .mono {{ font-family: ui-monospace, "Cascadia Mono", "Consolas", monospace; }}
  .no-print {{
    position: sticky; top: 0; z-index: 10;
    display: flex; justify-content: space-between; align-items: center; gap: 12px;
    padding: 10px 18px; background: {P["ink"]}; color: {P["bg"]}; border-bottom: 3px solid {P["acc"]};
  }}
  .no-print button {{ background: {P["acc"]}; color: #fff; border: 0; padding: 8px 16px; font: 700 13px/1 sans-serif; letter-spacing: .06em; cursor: pointer; text-transform: uppercase; }}
  .page {{ max-width: 960px; margin: 0 auto; padding: 20px 22px 32px; }}
  header.rpt-hdr {{ display: grid; grid-template-columns: auto 1fr auto; gap: 16px; align-items: center; padding-bottom: 14px; border-bottom: 3px solid {"#0b0b0b" if theme == "kurenai" else P["acc"]}; margin-bottom: 16px; }}
  .hdr-title h1 {{ margin: 0 0 4px; font-size: 22px; line-height: 1.15; text-transform: uppercase; }}
  .rx-pill {{ display: inline-block; padding: 2px 8px; font-size: 10px; font-weight: 700; letter-spacing: .08em; border: 1.5px solid {P["acc"]}; color: {P["acc"]}; text-transform: uppercase; }}
  .grade-box {{ text-align: center; padding: 8px 14px; border: 2px solid {P["ink"]}; background: {P["card"]}; min-width: 92px; }}
  .grade-box .g {{ font-size: 30px; font-weight: 800; line-height: 1; color: {P["ok"] if A["score"] >= 75 else P["warn"] if A["score"] >= 60 else P["bad"]}; }}
  .grade-box .s {{ font-size: 11px; color: {P["mut"]}; margin-top: 2px; }}
  .meta-grid,.kpi-grid {{ display: grid; grid-template-columns: repeat(auto-fit, minmax(160px, 1fr)); gap: 8px; margin-bottom: 14px; }}
  .meta-item,.kpi {{ background: {P["card"]}; border: 1px solid {P["line"]}; padding: 7px 10px; }}
  .kpi {{ border-top: 3px solid {P["acc"]}; }}
  .meta-item span,.kpi span {{ display: block; font-size: 10px; text-transform: uppercase; letter-spacing: .07em; color: {P["mut"]}; }}
  .kpi b {{ font-size: 20px; display: block; margin: 2px 0; }}
  .kpi small {{ font-size: 11px; color: {P["mut"]}; }}
  section {{ margin-bottom: 18px; break-inside: avoid-page; }}
  h2 {{ margin: 0 0 8px; padding: 5px 10px; font-size: 13.5px; letter-spacing: .07em; text-transform: uppercase; background: {"#0b0b0b" if theme == "kurenai" else P["card"]}; color: {"#ffffff" if theme == "kurenai" else P["acc"]}; border-left: 4px solid {P["acc"]}; }}
  .findings {{ list-style: none; margin: 0; padding: 0; display: flex; flex-direction: column; gap: 6px; }}
  .finding {{ display: flex; align-items: flex-start; gap: 10px; padding: 8px 10px; background: {P["card"]}; border: 1px solid {P["line"]}; }}
  .finding .sev {{ flex: none; padding: 2px 6px; font-size: 10px; font-weight: 700; border: 1.5px solid; }}
  .f-desc {{ font-size: 11.5px; color: {P["mut"]}; margin-top: 2px; }}
  .au-svg {{ width: 100%; height: auto; display: block; margin: 8px 0 10px; }}
  .tbl-wrap {{ overflow-x: auto; border: 1px solid {P["line"]}; }}
  table {{ width: 100%; border-collapse: collapse; font-size: 11.5px; }}
  th, td {{ text-align: left; padding: 5px 8px; border-bottom: 1px solid {P["line"]}; vertical-align: top; }}
  thead th {{ background: {P["card"]}; font-size: 10.5px; text-transform: uppercase; color: {P["mut"]}; }}
  .tag {{ display: inline-block; padding: 1px 5px; font-size: 10px; font-weight: 700; border: 1px solid; }}
  .tag.bad {{ color: {P["bad"]}; border-color: {P["bad"]}; }}
  .tag.warn {{ color: {P["warn"]}; border-color: {P["warn"]}; }}
  .tag.ok {{ color: {P["ok"]}; border-color: {P["ok"]}; }}
  .notes-box {{ padding: 8px 10px; background: {P["card"]}; border-left: 3px solid {P["line"]}; margin-bottom: 14px; font-size: 12px; }}
  footer.rpt-ftr {{ margin-top: 20px; padding-top: 10px; border-top: 1px solid {P["line"]}; display: flex; flex-wrap: wrap; justify-content: space-between; gap: 8px; font-size: 10.5px; color: {P["mut"]}; }}
  @media print {{ .no-print {{ display: none !important; }} .page {{ max-width: none; padding: 0; }} .tbl-wrap {{ overflow: visible; }} }}
</style>
</head>
<body>
<div class="no-print">
  <span class="mono">TENGEN 天眼 · {esc(session.get("id", ""))} · {esc(theme.upper())}</span>
  <button type="button" onclick="window.print()">{esc(t["print_pdf"])}</button>
</div>
<div class="page">
  <header class="rpt-hdr">
    <div>{_seal_svg(theme)}</div>
    <div class="hdr-title"><h1>{esc(session.get("title", "RF Site Survey"))}</h1><span class="rx-pill">{esc(t["rx_attest"])}</span></div>
    <div class="grade-box"><div class="g">{esc(A["grade"])}</div><div class="s">{A["score"]} / 100</div></div>
  </header>
  <div class="meta-grid">
    <div class="meta-item"><span>{esc(t["meta_mode"])}</span><strong>{esc(mode_lbl)}</strong></div>
    <div class="meta-item"><span>{esc(t["meta_window"])}</span><strong>{esc(_fmt_dt(session.get("startedAt"), lang))} ({esc(_fmt_dur(A["durationMs"]))})</strong></div>
    <div class="meta-item"><span>{esc(t["meta_place"])}</span><strong>{esc(places)} ({len(zones)})</strong></div>
    <div class="meta-item"><span>{esc(t["meta_device"])}</span><strong>{esc(dev.get("name", "TENGEN"))} {esc(dev.get("ver", ""))}</strong></div>
  </div>
  {notes_html}
  <div class="kpi-grid">
    <div class="kpi"><span>Wi-Fi AP</span><b>{A["wifi"]["total"]}</b><small>{esc(t["best_ch"])}: {A["wifi"]["bestCh"]} · {esc(t["open"])}: {A["wifi"]["openCount"]}</small></div>
    <div class="kpi"><span>BLE</span><b>{A["ble"]["total"]}</b><small>{esc(t["trk"])}: {A["ble"]["trackerCount"]} ({A["ble"]["separatedCount"]} sep)</small></div>
    <div class="kpi"><span>{esc(A["sub"]["bandLabel"])}</span><b>{f'{A["sub"]["avgFloor"]} dBm' if A["sub"]["avgFloor"] is not None else "—"}</b><small>{esc(t["bursts"])}: {A["sub"]["burstCount"]} · {esc(t["sensors"])}: {A["sub"]["sensorCount"]}</small></div>
    <div class="kpi"><span>{esc(t["anomalies"])}</span><b>{A["intel"]["anomalyCount"]}</b><small>{esc(t["peak_threat"])}: {A["intel"]["peakThreat"]}%</small></div>
  </div>
  <section><h2>{esc(t["sec_findings"])}</h2><ul class="findings">{"".join(findings_html)}</ul></section>
  {zones_html}
  <section><h2>{esc(t["sec_wifi"])}</h2>{_wifi_svg(A, P, t)}{f'<div tabindex="0" role="region" aria-label="Wi-Fi" class="tbl-wrap"><table><thead><tr><th>SSID</th><th>BSSID</th><th>CH</th><th>BW</th><th>SEC</th><th>RSSI</th><th>{esc(t["col_zone"])}</th></tr></thead><tbody>{wifi_rows}</tbody></table></div>' if wifi_rows else f'<p>{esc(t["no_wifi"])}</p>'}</section>
  <section><h2>{esc(t["sec_ble"])}</h2>{_ble_svg(A, P, t)}{f'<div tabindex="0" role="region" aria-label="BLE" class="tbl-wrap"><table><thead><tr><th>{esc(t["col_name"])}</th><th>{esc(t["col_type"])}</th><th>{esc(t["col_vendor"])}</th><th>RSSI</th><th>{esc(t["col_dist"])}</th><th>{esc(t["col_flags"])}</th><th>{esc(t["col_zone"])}</th></tr></thead><tbody>{ble_rows}</tbody></table></div>' if ble_rows else f'<p>{esc(t["no_ble"])}</p>'}</section>
  <section><h2>{esc(t["sec_sub"])}</h2>{_timeline_svg(session, P, t)}</section>
  <section><h2>{esc(t["sec_intel"])}</h2>{f'<div tabindex="0" role="region" aria-label="Anomalies" class="tbl-wrap"><table><thead><tr><th>{esc(t["col_time"])}</th><th>SEV</th><th>{esc(t["col_type"])}</th><th>{esc(t["col_detail"])}</th><th>{esc(t["col_zone"])}</th></tr></thead><tbody>{anom_rows}</tbody></table></div>' if anom_rows else f'<p>{esc(t["no_anomalies"])}</p>'}</section>
  <footer class="rpt-ftr"><span>TENGEN 天眼 · {esc(session.get("id", ""))}</span><span>{esc(t["generated"])}: {esc(gen_str)}</span><span>{esc(t["rx_attest"])}</span></footer>
</div>
</body>
</html>"""


def sanitize_filename(name, default_ext=".html"):
    if not isinstance(name, str) or not name.strip():
        raise ValueError("Empty filename")
    if "\x00" in name or "/" in name or "\\" in name or ".." in name:
        raise ValueError("Path traversal rejected")
    base = os.path.basename(name.strip())
    stem, ext = os.path.splitext(base)
    stem = re.sub(r"[^A-Za-z0-9._-]+", "_", stem).strip("._")
    if not stem:
        raise ValueError("Invalid filename")
    ext_low = ext.lower()
    if ext_low not in (".html", ".json"):
        ext_low = default_ext
    return stem + ext_low


def save_report(audits_dir, filename, content, default_ext=".html"):
    if not isinstance(content, str):
        raise ValueError("Report content must be string")
    if len(content.encode("utf-8")) > MAX_REPORT_BYTES:
        raise ValueError("Report exceeds 8 MB cap")
    clean = sanitize_filename(filename, default_ext=default_ext)
    os.makedirs(audits_dir, exist_ok=True)
    root_abs = os.path.abspath(audits_dir)
    target = os.path.abspath(os.path.join(root_abs, clean))
    if not target.startswith(root_abs + os.sep) and target != root_abs:
        raise ValueError("Resolved path escapes audits directory")
    with open(target, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(content)
    return target


def _find_browser():
    for cand in ("chrome", "google-chrome", "chromium", "chromium-browser", "msedge"):
        p = shutil.which(cand)
        if p:
            return p
    if os.name == "nt":
        for p in (
            r"C:\Program Files\Google\Chrome\Application\chrome.exe",
            r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe",
        ):
            if os.path.isfile(p):
                return p
    return None


def export_pdf_headless(html_path, pdf_path):
    browser = _find_browser()
    if not browser:
        return False, "no_browser"
    abs_html = os.path.abspath(html_path)
    abs_pdf = os.path.abspath(pdf_path)
    os.makedirs(os.path.dirname(abs_pdf), exist_ok=True)
    uri = "file:///" + abs_html.replace("\\", "/").lstrip("/")
    cmd = [browser, "--headless", "--disable-gpu", "--no-sandbox", f"--print-to-pdf={abs_pdf}", uri]
    res = subprocess.run(cmd, capture_output=True, text=True, timeout=30)
    if res.returncode != 0 or not os.path.isfile(abs_pdf):
        return False, res.stderr.strip() or "print_failed"
    return True, abs_pdf


def main(argv=None):
    ap = argparse.ArgumentParser(description="Generate offline TENGEN RF Audit HTML/PDF report")
    ap.add_argument("input", help="Input tengen-audit-v1 or Black Box JSON file")
    ap.add_argument("-o", "--output", help="Output HTML file path")
    ap.add_argument("--pdf", help="Optional output PDF path (uses local headless browser)")
    ap.add_argument("--theme", default="denko", choices=("denko", "kurenai"))
    ap.add_argument("--lang", default="en", choices=("en", "ru"))
    args = ap.parse_args(argv)

    with open(args.input, encoding="utf-8") as fh:
        raw = json.load(fh)
    session = normalize_session(raw)
    report = render_html_report(session, theme=args.theme, lang=args.lang)

    out_html = args.output or (os.path.splitext(args.input)[0] + f"_{args.theme}_{args.lang}.html")
    with open(out_html, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(report)
    print(f"HTML report written: {out_html}")

    if args.pdf:
        ok, info = export_pdf_headless(out_html, args.pdf)
        if not ok:
            sys.stderr.write(f"PDF export unavailable ({info}); HTML report is ready.\n")
            return 2
        print(f"PDF report written: {info}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
