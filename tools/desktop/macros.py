# -*- coding: utf-8 -*-
"""
Local IR / NFC Macro Engine for TENGEN Desktop.

Reads user rules from %APPDATA%/TENGEN/macros.json (or platform config dir) and
maps IR remote buttons or NFC card UID-hashes to local-only actions:
  - media_key         (PLAY, NEXT, PREV, VOLUP, VOLDN, MUTE)
  - focus_mode_toggle (toggles Desktop focus / quiet-popup state)
  - webhook_post      (HTTP/HTTPS POST strictly restricted to localhost / LAN)
  - os_command        (safe argv list executed via subprocess.Popen, shell=False)

No cloud hosts are ever contacted; IR held repeats (rep=1) and rapid bursts
within each rule's cooldown_s are suppressed automatically.
"""
import json
import os
import subprocess
import time
import urllib.parse
import urllib.request

from bridge import is_local_host, nfc_uid_hash

DEFAULT_MACROS_DOC = {"version": 1, "rules": []}

MEDIA_KEYS = {
    "play": "PLAY",
    "play_pause": "PLAY",
    "pause": "PLAY",
    "next": "NEXT",
    "next_track": "NEXT",
    "prev": "PREV",
    "previous": "PREV",
    "prev_track": "PREV",
    "vol_up": "VOLUP",
    "volup": "VOLUP",
    "volume_up": "VOLUP",
    "vol_down": "VOLDN",
    "voldn": "VOLDN",
    "volume_down": "VOLDN",
    "mute": "MUTE",
    "volume_mute": "MUTE",
}


def is_local_url(url):
    """Allow HTTP/HTTPS URLs pointing strictly to localhost, *.local, or LAN IPs."""
    if not isinstance(url, str):
        return False
    try:
        u = urllib.parse.urlparse(url.strip())
    except Exception:
        return False
    if u.scheme not in ("http", "https"):
        return False
    return is_local_host(u.hostname or "")


class MacroEngine:
    """Matches local IR / NFC events against rules with per-rule cooldowns."""

    def __init__(self, path=None, on_media_key=None, on_focus_toggle=None,
                 on_webhook=None, on_os_command=None, clock=time.monotonic, log_fn=None):
        self.path = path
        self.rules = []
        self.on_media_key = on_media_key
        self.on_focus_toggle = on_focus_toggle
        self.on_webhook = on_webhook
        self.on_os_command = on_os_command
        self._clock = clock
        self._log = log_fn or (lambda *a: None)
        self._last_fire = {}
        self.suppressed_count = 0
        self.executed_count = 0
        self.last_ir = None
        self.last_nfc = None
        self.last_error = ""
        if self.path:
            self.load()

    def ensure_file(self):
        if not self.path:
            return False
        if os.path.exists(self.path):
            return True
        return self.save([])

    def load(self):
        if not self.path or not os.path.exists(self.path):
            self.rules = []
            return self.rules
        try:
            with open(self.path, encoding="utf-8") as f:
                doc = json.load(f)
            raw = doc.get("rules", []) if isinstance(doc, dict) else (doc if isinstance(doc, list) else [])
            self.rules = [r for r in raw if isinstance(r, dict)]
            self.last_error = ""
        except Exception as e:
            self.rules = []
            self.last_error = str(e)
            self._log("macros load failed:", e)
        return self.rules

    def save(self, rules=None):
        if rules is not None:
            self.rules = [r for r in rules if isinstance(r, dict)]
        if not self.path:
            return False
        try:
            parent = os.path.dirname(self.path)
            if parent:
                os.makedirs(parent, exist_ok=True)
            with open(self.path, "w", encoding="utf-8") as f:
                json.dump({"version": 1, "rules": self.rules}, f, ensure_ascii=False, indent=2)
            self.last_error = ""
            return True
        except Exception as e:
            self.last_error = str(e)
            self._log("macros save failed:", e)
            return False

    def set_rules(self, rules):
        self.rules = [r for r in (rules or []) if isinstance(r, dict)]

    def has_enabled_triggers(self):
        need_ir = False
        need_nfc = False
        for r in self.rules:
            if not r.get("enabled", True):
                continue
            ttype = str((r.get("trigger") or {}).get("type") or "").lower()
            if ttype == "ir":
                need_ir = True
            elif ttype == "nfc":
                need_nfc = True
        return need_ir, need_nfc

    def _rule_key(self, idx, rule):
        rid = str(rule.get("id") or "").strip()
        return rid if rid else "rule_%d" % idx

    def _matches_ir(self, trig, data):
        if str(trig.get("type") or "").lower() != "ir":
            return False
        tp = str(trig.get("proto") or "").strip().lower()
        dp = str(data.get("p") or "").strip().lower()
        if not dp or (tp and tp != dp):
            return False
        try:
            if "addr" in trig and trig["addr"] is not None and int(trig["addr"]) != int(data.get("addr", -1)):
                return False
            if "cmd" in trig and trig["cmd"] is not None and int(trig["cmd"]) != int(data.get("cmd", -1)):
                return False
        except Exception:
            return False
        return True

    def _matches_nfc(self, trig, uid_hash):
        if str(trig.get("type") or "").lower() != "nfc" or not uid_hash:
            return False
        th = str(trig.get("uid_hash") or "").strip().lower()
        if not th and trig.get("uid"):
            th = nfc_uid_hash(str(trig.get("uid")))
        return bool(th) and th == uid_hash

    def handle(self, ev, data):
        """Evaluate incoming `ir` or `nfc` event against enabled rules with cooldowns."""
        if not isinstance(data, dict):
            return []
        uid_hash = ""
        if ev == "ir":
            proto = str(data.get("p") or "").strip()
            if not proto or data.get("rep"):
                return []
            self.last_ir = {
                "proto": proto,
                "addr": int(data.get("addr") or 0),
                "cmd": int(data.get("cmd") or 0),
                "brand": str(data.get("brand") or ""),
            }
        elif ev == "nfc":
            if data.get("err") or not data.get("uid"):
                return []
            uid_hash = nfc_uid_hash(str(data.get("uid")))
            if not uid_hash:
                return []
            self.last_nfc = {
                "uid_hash": uid_hash,
                "fam": str(data.get("fam") or ""),
                "hint": str(data.get("hint") or ""),
            }
        else:
            return []

        now = self._clock()
        results = []
        for idx, rule in enumerate(list(self.rules)):
            if not rule.get("enabled", True):
                continue
            trig = rule.get("trigger") or {}
            if ev == "ir" and not self._matches_ir(trig, data):
                continue
            if ev == "nfc" and not self._matches_nfc(trig, uid_hash):
                continue

            rkey = self._rule_key(idx, rule)
            try:
                cd = max(0.0, float(rule.get("cooldown_s", 2.0)))
            except Exception:
                cd = 2.0
            last = self._last_fire.get(rkey)
            if last is not None and (now - last) < cd:
                self.suppressed_count += 1
                continue

            res = self._dispatch_action(rule.get("action") or {}, ev, data)
            self._last_fire[rkey] = now
            if res.get("ok"):
                self.executed_count += 1
            results.append({
                "rule_id": rkey,
                "name": str(rule.get("name") or rkey),
                "action_type": res.get("action_type", ""),
                "ok": bool(res.get("ok")),
                "error": res.get("error", ""),
                "detail": res.get("detail", ""),
            })
        return results

    def _dispatch_action(self, action, ev, data):
        atype = str(action.get("type") or "").strip().lower()
        try:
            if atype == "media_key":
                raw_key = str(action.get("key") or "").strip().lower()
                vk = MEDIA_KEYS.get(raw_key)
                if not vk:
                    return {"action_type": atype, "ok": False, "error": "unknown_media_key", "detail": raw_key}
                if self.on_media_key:
                    self.on_media_key(vk)
                return {"action_type": atype, "ok": True, "error": "", "detail": vk}

            if atype == "focus_mode_toggle":
                detail = "toggled"
                if self.on_focus_toggle:
                    state = self.on_focus_toggle()
                    if isinstance(state, bool):
                        detail = "on" if state else "off"
                return {"action_type": atype, "ok": True, "error": "", "detail": detail}

            if atype == "webhook_post":
                url = str(action.get("url") or "").strip()
                if not is_local_url(url):
                    return {"action_type": atype, "ok": False, "error": "cloud_blocked", "detail": url}
                body = action.get("body")
                if body is None:
                    body = {"source": "tengen_desktop", "event": ev}
                if self.on_webhook:
                    self.on_webhook(url, body)
                else:
                    raw = json.dumps(body, ensure_ascii=False).encode("utf-8")
                    req = urllib.request.Request(url, data=raw, method="POST",
                                                 headers={"Content-Type": "application/json"})
                    with urllib.request.urlopen(req, timeout=3.0) as resp:
                        resp.read(256)
                return {"action_type": atype, "ok": True, "error": "", "detail": url}

            if atype == "os_command":
                cmd = action.get("cmd")
                if not isinstance(cmd, list) or not cmd or not all(isinstance(x, str) and x for x in cmd):
                    return {"action_type": atype, "ok": False, "error": "invalid_command_list", "detail": ""}
                if self.on_os_command:
                    self.on_os_command(list(cmd))
                else:
                    subprocess.Popen(list(cmd), shell=False)
                return {"action_type": atype, "ok": True, "error": "", "detail": cmd[0]}

            return {"action_type": atype, "ok": False, "error": "unknown_action", "detail": atype}
        except Exception as e:
            return {"action_type": atype, "ok": False, "error": str(e), "detail": ""}

    def summary(self):
        return {
            "path": self.path or "",
            "count": len(self.rules),
            "enabled_count": sum(1 for r in self.rules if r.get("enabled", True)),
            "executed": self.executed_count,
            "suppressed": self.suppressed_count,
            "last_ir": self.last_ir,
            "last_nfc": self.last_nfc,
            "last_error": self.last_error,
        }
