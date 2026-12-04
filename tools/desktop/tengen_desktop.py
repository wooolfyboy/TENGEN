# -*- coding: utf-8 -*-
"""
TENGEN desktop app (Windows, macOS, Linux).

One window with the stick's HQ page (same FULL page as on the tablet) plus the PC monitor
(tools/pc_monitor), in one program over one USB cable.

Link modes (chosen at start, last one remembered):
  USB   - everything over the cable: the stick sends the page and data as "@..." lines
          (protocol: src/web/web.cpp). The PC keeps its internet.
  Wi-Fi - like a tablet: PC joins the stick's AP, window opens http://192.168.4.1/full.
          If the cable is also plugged in, the PC monitor sends load and music over it.
  Auto  - USB if the stick is on the cable, else Wi-Fi.

Keys: F11 fullscreen, F2 mode picker, F3 widget (see docs/tech/en/05-applications.md, section 3.4).
Tray icon, event popups and the always-on-top widget: decisions in events.py, windows in overlay.py.
"""
import base64
import gzip
import zlib
import hashlib
import http.server
import json
import re
import os
import secrets
import socketserver
import sys
import threading
import time
import urllib.parse
import urllib.request
from collections import deque

APP_NAME = "TENGEN Desktop"
PORT = 47321                       # fixed page address so per-origin tablet settings (tabs) persist
STICK_URL = "http://192.168.4.1/full"

# ---------- log location (a windowed app has no stdout) ----------
if os.name == "nt":                                   # Windows: %APPDATA%\TENGEN
    APPDIR = os.path.join(os.environ.get("APPDATA") or os.path.expanduser("~"), "TENGEN")
elif sys.platform == "darwin":                        # macOS: ~/Library/Application Support/TENGEN
    APPDIR = os.path.join(os.path.expanduser("~"), "Library", "Application Support", "TENGEN")
else:                                                 # Linux: ~/.config/TENGEN
    APPDIR = os.path.join(os.environ.get("XDG_CONFIG_HOME") or os.path.join(os.path.expanduser("~"), ".config"), "TENGEN")

# Migration from the pre-rename name (TENGAN -> TENGEN): old settings folder is moved to the new one
# if the new one does not exist yet. Never raises; messages go to the log once it is open.
_MIGRATE_MSGS = []


def _migrate_appdir():
    old = os.path.join(os.path.dirname(APPDIR), "TENGAN")
    try:
        if os.path.isdir(old) and not os.path.exists(APPDIR) and os.path.normcase(old) != os.path.normcase(APPDIR):
            try:
                os.rename(old, APPDIR)
                _MIGRATE_MSGS.append("settings folder moved: %s -> %s" % (old, APPDIR))
            except Exception:
                import shutil
                shutil.copytree(old, APPDIR)
                _MIGRATE_MSGS.append("settings folder copied: %s -> %s" % (old, APPDIR))
    except Exception as e:
        _MIGRATE_MSGS.append("settings migration failed: %r" % (e,))


_migrate_appdir()
os.makedirs(APPDIR, exist_ok=True)
if sys.platform.startswith("linux"):
    os.environ.setdefault("PYWEBVIEW_GUI", "qt")        # Qt WebEngine window (packs reliably with PyInstaller)

if getattr(sys, "frozen", False) or sys.stdout is None:
    _log = open(os.path.join(APPDIR, "desktop.log"), "a", encoding="utf-8", buffering=1)
    sys.stdout = _log
    sys.stderr = _log

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "pc_monitor"))
import pc_monitor as pm            # noqa: E402  (load, music, sound, media keys, stick discovery)
sys.path.insert(0, HERE)
from events import Engine, cfg_from_settings, KINDS   # noqa: E402  (alert engine, no windows)
from bridge import HomeAssistantBridge, MQTT_DEF     # noqa: E402  (local MQTT / HA Discovery bridge)
from macros import MacroEngine                       # noqa: E402  (local IR / NFC macros)
from i18n_desktop import TX, PP_TX                   # noqa: E402
from transport import Msg, Link, Monitor             # noqa: E402
import audit as audit_mod                            # noqa: E402


def log(*a):
    print(time.strftime("%H:%M:%S"), *a, flush=True)


# alert titles (events.py writes English): Russian translations for the Russian window
NOTE_RU = {"TRACKER NEARBY": "ТРЕКЕР РЯДОМ", "NEW DEVICE NEARBY": "НОВОЕ УСТРОЙСТВО РЯДОМ", "REMOTE": "ПУЛЬТ", "CARD": "КАРТА",
           "433 REMOTE / BELL": "ПУЛЬТ / ЗВОНОК 433", "NEW 433 SENSOR": "НОВЫЙ ДАТЧИК 433", "OUTSIDE": "ЗА ОКНОМ",
           "TENGEN BATTERY LOW": "TENGEN: БАТАРЕЯ РАЗРЯЖЕНА", "LINK LOST": "СВЯЗЬ С TENGEN ПРОПАЛА", "LINK RESTORED": "СВЯЗЬ С TENGEN ВЕРНУЛАСЬ",
           "SUB-GHZ JAMMING": "ГЛУШЕНИЕ 433 МГЦ", "WI-FI EVIL TWIN": "ДВОЙНИК WI-FI", "NEW ROOM EMITTER": "НОВЫЙ ПЕРЕДАТЧИК В КОМНАТЕ",
           "CO-TRAVEL TRACKER": "ТРЕКЕР СЛЕДОВАНИЯ", "UNUSUAL ACTIVITY": "АНОМАЛИЯ В ЭФИРЕ", "INTEL ALERT": "УМНАЯ ТРЕВОГА",
           "FOCUS MODE ON": "ФОКУС · ТИХИЙ РЕЖИМ ВКЛ", "FOCUS MODE OFF": "ФОКУС · ТИХИЙ РЕЖИМ ВЫКЛ",
           "MACRO EXECUTED": "МАКРОС ВЫПОЛНЕН", "MACRO BLOCKED": "МАКРОС ЗАБЛОКИРОВАН",
           "TEST · NEW DEVICE NEARBY": "ПРОВЕРКА · НОВОЕ УСТРОЙСТВО РЯДОМ"}


def note_title(title, lang):
    if lang != "ru" or not title:
        return title
    if title in NOTE_RU:
        return NOTE_RU[title]
    m = re.match(r"^(\d+) NEW DEVICES$", title)
    return "НОВЫХ УСТРОЙСТВ: %s" % m.group(1) if m else title


def os_lang():
    """OS UI language: Russian -> ru, anything else -> en."""
    if os.name == "nt":
        try:
            import ctypes
            return "ru" if (ctypes.windll.kernel32.GetUserDefaultUILanguage() & 0x3FF) == 0x19 else "en"
        except Exception:
            pass
    if sys.platform == "darwin":                      # apps launched from Finder have no LANG
        out = pm.run_cmd(["defaults", "read", "-g", "AppleLanguages"]) or ""
        first = re.findall(r"[A-Za-z]{2}", out)
        if first:
            return "ru" if first[0].lower() == "ru" else "en"
    import locale
    loc = (locale.getlocale()[0] or os.environ.get("LANG") or "").lower()
    return "ru" if loc.startswith("ru") else "en"


# ---------- app settings ----------
CFG_PATH = os.path.join(APPDIR, "desktop.json")


def cfg_load():
    try:
        with open(CFG_PATH, encoding="utf-8") as f:
            return json.load(f)
    except Exception:
        return {}


AUTOSTART_NAME = "TENGEN Desktop"
OLD_AUTOSTART_NAME = "TENGAN Desktop"      # pre-rename entry names, removed by autostart_migrate()


def autostart_cmd():
    """Command to launch the app at login (with --tray). AppImage: the image path itself
    (sys.executable inside the mounted image is temporary)."""
    if getattr(sys, "frozen", False):
        return [os.environ.get("APPIMAGE") or sys.executable, "--tray"]
    return [sys.executable, os.path.abspath(__file__), "--tray"]


def _autostart_file():
    if sys.platform == "darwin":
        return os.path.expanduser("~/Library/LaunchAgents/app.tengen.desktop.plist")
    return os.path.join(os.environ.get("XDG_CONFIG_HOME") or os.path.expanduser("~/.config"), "autostart", "tengen-desktop.desktop")


def _old_autostart_file():
    if sys.platform == "darwin":
        return os.path.expanduser("~/Library/LaunchAgents/app.tengan.desktop.plist")
    return os.path.join(os.environ.get("XDG_CONFIG_HOME") or os.path.expanduser("~/.config"), "autostart", "tengan-desktop.desktop")


def autostart_migrate():
    """If the old (TENGAN) autostart entry exists: remove it and create the new one. Never raises."""
    try:
        had = False
        if os.name == "nt":
            import winreg
            try:
                with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Microsoft\Windows\CurrentVersion\Run", 0,
                                    winreg.KEY_SET_VALUE | winreg.KEY_QUERY_VALUE) as k:
                    winreg.QueryValueEx(k, OLD_AUTOSTART_NAME)
                    had = True
                    winreg.DeleteValue(k, OLD_AUTOSTART_NAME)
            except FileNotFoundError:
                pass
        else:
            f = _old_autostart_file()
            if os.path.exists(f):
                had = True
                os.remove(f)
        if had:
            ok = autostart_set(True)
            log("автозапуск: старая запись TENGAN удалена, новая TENGEN %s" % ("создана" if ok else "НЕ создана"))
    except Exception as e:
        log("автозапуск (миграция):", e)


def autostart_get():
    try:
        if os.name == "nt":
            import winreg
            with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Microsoft\Windows\CurrentVersion\Run") as k:
                winreg.QueryValueEx(k, AUTOSTART_NAME)
            return True
        return os.path.exists(_autostart_file())
    except Exception:
        return False


def autostart_set(on):
    """Start with the OS: Windows HKCU\\...\\Run, macOS LaunchAgent, Linux ~/.config/autostart."""
    cmd = autostart_cmd()
    try:
        if os.name == "nt":
            import subprocess as sp
            import winreg
            with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Microsoft\Windows\CurrentVersion\Run", 0, winreg.KEY_SET_VALUE) as k:
                if on:
                    winreg.SetValueEx(k, AUTOSTART_NAME, 0, winreg.REG_SZ, sp.list2cmdline(cmd))
                else:
                    try:
                        winreg.DeleteValue(k, AUTOSTART_NAME)
                    except FileNotFoundError:
                        pass
        else:
            f = _autostart_file()
            if not on:
                if os.path.exists(f):
                    os.remove(f)
            else:
                os.makedirs(os.path.dirname(f), exist_ok=True)
                if sys.platform == "darwin":
                    args = "".join("<string>%s</string>" % a.replace("&", "&amp;").replace("<", "&lt;") for a in cmd)
                    body = ('<?xml version="1.0" encoding="UTF-8"?>\n<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" '
                            '"http://www.apple.com/DTDs/PropertyList-1.0.dtd">\n<plist version="1.0"><dict>'
                            '<key>Label</key><string>app.tengen.desktop</string>'
                            '<key>ProgramArguments</key><array>%s</array><key>RunAtLoad</key><true/></dict></plist>\n' % args)
                else:
                    q = " ".join('"%s"' % a.replace('"', '\\"') if " " in a else a for a in cmd)
                    body = ("[Desktop Entry]\nType=Application\nName=TENGEN Desktop\nExec=%s\n"
                            "X-GNOME-Autostart-enabled=true\nTerminal=false\n" % q)
                with open(f, "w", encoding="utf-8") as fh:
                    fh.write(body)
        return True
    except Exception as e:
        log("автозапуск:", e)
        return False


def zoom_js(z):
    """Window UI scale (CSS zoom of the whole page: start screen and stick page)."""
    try:
        z = min(1.5, max(0.8, float(z)))
    except Exception:
        z = 1.0
    return "document.documentElement.style.zoom=%s;window.dispatchEvent(new Event('resize'));" % ("''" if z == 1 else "'%g'" % z)


def cfg_save(c):
    try:
        with open(CFG_PATH, "w", encoding="utf-8") as f:
            json.dump(c, f)
    except Exception:
        pass


# ============================================================
#  Window pages: mode picker and HQ (local server on 127.0.0.1)
# ============================================================
BRIDGE = """<script>
window.TENGEN_DESKTOP={mode:'usb'};
(function(){var f=window.fetch.bind(window),H={'X-Tengen-Token':'%TOKEN%'};
var t=function(u){return f(u,{cache:'no-store',headers:H}).then(function(r){return r.text()})};
window.TengenUSB={want:function(q){return t('/__link/want?q='+encodeURIComponent(q))},
 api:function(p){return t('/__link/api?p='+encodeURIComponent(p))},
 poll:function(){return t('/__link/poll')}};})();
</script>"""

# F11 / F2 go through the pywebview bridge (present on every window page, including the stick page over Wi-Fi)
KEYS = """(function(){if(window.__tgKeys)return;window.__tgKeys=1;
function api(){return window.pywebview&&window.pywebview.api}
// кнопка виджета: язычок у правого края окна (F3 — то же самое)
var b=document.createElement('div');b.id='__tgw';b.title='%WT%';b.textContent='\u25F0';
b.style.cssText='position:fixed;right:0;top:50%;transform:translateY(-50%);z-index:2147483647;width:22px;height:46px;'+
 'display:flex;align-items:center;justify-content:center;font:14px/1 sans-serif;cursor:pointer;user-select:none;'+
 'background:rgba(0,0,0,.6);color:#bbb;border:1px solid rgba(255,255,255,.3);border-right:0;border-radius:6px 0 0 6px;opacity:.45;transition:opacity .15s';
function paint(on){b.style.color=on?'#fff':'#bbb';b.style.borderColor=on?'rgba(255,255,255,.85)':'rgba(255,255,255,.3)'}
b.onmouseenter=function(){b.style.opacity=1};b.onmouseleave=function(){b.style.opacity=.45};
function tog(){var a=api();if(a&&a.widget_toggle)a.widget_toggle().then(paint)}
b.onclick=tog;
function add(){if(document.body&&!document.getElementById('__tgw'))document.body.appendChild(b);var a=api();if(a&&a.widget_state)a.widget_state().then(paint)}
if(document.body)add();else document.addEventListener('DOMContentLoaded',add);
window.addEventListener('pywebviewready',add);
document.addEventListener('keydown',function(e){var a=api();if(!a)return;
 if(e.key==='F11'){e.preventDefault();a.fullscreen();}
 if(e.key==='F2'){e.preventDefault();a.home();}
 if(e.key==='F3'){e.preventDefault();tog();}
});})();"""


class JsApi:
    """What a window page can ask of the app (pywebview js_api)."""
    def __init__(self, app):
        self._app = app

    def fullscreen(self):
        if self._app.window:
            self._app.window.toggle_fullscreen()
            self._app.win_fs = not getattr(self._app, "win_fs", False)   # in fullscreen the window position is not remembered

    def home(self):
        self._app.launcher()

    def widget_toggle(self):
        """Button / F3 in the window: show or hide the widget. Returns the new state."""
        on = not bool(self._app.engine.prefs.get("widget"))
        self._app.set_pref("widget", on)
        return on

    def widget_state(self):
        return bool(self._app.engine.prefs.get("widget"))

    def save_audit_report(self, filename, content, kind="html"):
        """Save an offline HTML or JSON RF audit report into APPDIR/audits."""
        if kind not in ("html", "json"):
            return {"ok": False, "err": "bad_kind"}
        try:
            ext = ".json" if kind == "json" else ".html"
            path = audit_mod.save_report(os.path.join(APPDIR, "audits"), filename, content, default_ext=ext)
            return {"ok": True, "path": path}
        except Exception as e:
            return {"ok": False, "err": str(e)}


LAUNCHER = """<!doctype html><html lang="%LANG%"><head><meta charset="utf-8"><title>TENGEN Desktop</title>
<style>
:root{--bg:#000;--acc:#fff;--hot:#fff;--dim:#8a8a8a;--line:#2e2e2e}  /* строгий чёрно-белый старт: тема TENGEN ещё не известна */
html,body{margin:0;height:100%;background:var(--bg);color:var(--hot);font:16px/1.4 'JetBrains Mono','Cascadia Mono',Consolas,monospace}
.w{height:100%;display:flex;flex-direction:column;align-items:center;justify-content:center;gap:28px}
h1{margin:0;font-family:'Exo 2','Segoe UI',sans-serif;font-weight:600;letter-spacing:.3em;font-size:40px}h1 b{color:var(--acc)}
.sub{color:var(--dim);letter-spacing:.15em;text-transform:uppercase;font-size:13px}
.row{display:flex;gap:16px}
button{background:#0a0a0a;color:var(--hot);border:1px solid var(--line);padding:22px 30px;min-width:190px;
 font:600 18px 'Exo 2','Segoe UI',sans-serif;letter-spacing:.12em;cursor:pointer;text-align:left}
button small{display:block;font-weight:400;font-size:12px;color:var(--dim);letter-spacing:.05em;margin-top:6px}
button:hover,button.on{border-color:var(--acc);box-shadow:0 0 18px rgba(255,255,255,.18)}
#st{min-height:22px;color:var(--acc);letter-spacing:.08em}
.bar{width:420px;height:3px;background:var(--line)}.bar i{display:block;height:100%;width:0;background:var(--acc)}
.hint{color:var(--dim);font-size:12px}
#pb2{background:none;border:1px solid var(--line);color:var(--dim);padding:8px 16px;min-width:0;font-size:13px;letter-spacing:.1em}
#pb2:hover{color:var(--hot)}
#pp{position:fixed;inset:0;background:#000;display:none;overflow:auto}
#pp.on{display:block}
#pp .in{max-width:760px;margin:40px auto;padding:0 20px}
#pp h2{font-weight:600;letter-spacing:.2em;font-size:22px;margin:0 0 6px}#pp h2 b{color:var(--acc)}
#pp h3{color:var(--acc);font-size:13px;letter-spacing:.2em;margin:22px 0 6px;text-transform:uppercase}
.it{display:flex;align-items:center;justify-content:space-between;gap:16px;padding:9px 0;border-bottom:1px solid var(--line)}
.it span small{display:block;color:var(--dim);font-size:12px}
.it select,.it input[type=number],.it input[type=text],.it input[type=password]{background:#111;color:var(--hot);border:1px solid var(--line);padding:6px 8px;font:14px 'Segoe UI'}
.it input[type=number]{width:80px}
.it input[type=text],.it input[type=password]{width:200px}
.it .btn{min-width:0;padding:6px 12px;font-size:12px;letter-spacing:.08em}
.it .meta{color:var(--dim);font-size:12px;max-width:340px;text-align:right;word-break:break-all}
.pp-err{color:#ff5252;font-size:12px;margin-top:8px;min-height:16px}
.tg{width:54px;height:26px;border:1px solid var(--line);background:#111;position:relative;cursor:pointer;min-width:0;padding:0}
.tg:after{content:'';position:absolute;top:3px;left:3px;width:18px;height:18px;background:var(--dim);transition:.15s}
.tg.on{border-color:var(--acc)}.tg.on:after{left:31px;background:var(--acc)}
.ppb{display:flex;gap:10px;margin:22px 0 40px}
.ppb button{min-width:0;padding:10px 18px;font-size:13px}
</style></head><body><div class="w">
<h1>TENGEN <b>天眼</b></h1><div class="sub">%SUB%</div>
<div class="row">
<button data-m="usb">USB<small>%USB_S%</small></button>
<button data-m="wifi">WI-FI<small>%WIFI_S%</small></button>
<button data-m="auto">%AUTO_T%<small>%AUTO_S%</small></button>
</div>
<div id="st"></div><div class="bar"><i id="pb"></i></div>
<div class="hint">%HINT%</div>
<button id="pb2">%PP_BTN%</button>
</div>
<div id="pp"><div class="in"><h2>%PP_H%</h2>
<div class="hint">%PP_HINT%</div>
<div id="ppl"></div>
<div class="ppb"><button id="ppt">%PP_TEST%</button><button id="ppc">%PP_DONE%</button></div></div></div>
<script>
(function(){
var TK='%TOKEN%',H={'X-Tengen-Token':TK};
function af(u){return fetch(u,{cache:'no-store',headers:H})}
var X=%PP_TX%;
var L=document.getElementById('ppl'),P=null,M=null,MC=null,ME='';
function set(k,v){af('/__app/prefs_set?k='+encodeURIComponent(k)+'&v='+encodeURIComponent(JSON.stringify(v))).then(function(r){return r.json()}).then(function(d){P=d.prefs;draw()})}
function setM(k,v){af('/__app/bridge_set?k='+encodeURIComponent(k)+'&v='+encodeURIComponent(JSON.stringify(v))).then(function(r){return r.json()}).then(function(d){M=d.bridge||d;ME=d.ok===false?(d.err||''):'';draw()})}
function row(t,h,el){var d=document.createElement('div');d.className='it';var sp=document.createElement('span');sp.textContent=t;if(h){var sm=document.createElement('small');sm.textContent=h;sp.appendChild(sm)}d.appendChild(sp);d.appendChild(el);L.appendChild(d)}
function tog(k,v){var b=document.createElement('button');b.className='tg'+(v?' on':'');b.setAttribute('aria-label',k);b.onclick=function(){set(k,!v)};return b}
function togFn(v,fn){var b=document.createElement('button');b.className='tg'+(v?' on':'');b.onclick=fn;return b}
function num(k,v,mn,mx,st){var i=document.createElement('input');i.type='number';i.min=mn;i.max=mx;i.step=st;i.value=v;i.onchange=function(){var x=Math.min(mx,Math.max(mn,+i.value));set(k,x)};return i}
function txt(tp,v,fn){var i=document.createElement('input');i.type=tp;i.value=v||'';i.onchange=function(){fn(i.value)};return i}
function numFn(v,mn,mx,fn){var i=document.createElement('input');i.type='number';i.min=mn;i.max=mx;i.step=1;i.value=v;i.onchange=function(){fn(Math.min(mx,Math.max(mn,Math.round(+i.value||mn))))};return i}
function sel(k,v,opts){var s=document.createElement('select');opts.forEach(function(o){var e=document.createElement('option');e.value=o[0];e.textContent=o[1];if(o[0]===v)e.selected=true;s.appendChild(e)});s.onchange=function(){set(k,s.value)};return s}
function h3(t){var e=document.createElement('h3');e.textContent=t;L.appendChild(e)}
function r(k){return X.rows[k]||[k,'']}
function draw(){L.innerHTML='';var p=P;
 h3(X.h_pop);
 row(r('popups')[0],r('popups')[1],tog('popups',p.popups));
 row(r('native')[0],r('native')[1],tog('native',p.native));
 row(r('style')[0],r('style')[1],sel('style',p.style,X.styles));
 row(r('corner')[0],'',sel('corner',p.corner,X.corners));
 row(r('duration')[0],'',num('duration',p.duration,2,15,0.5));
 row(r('per_min')[0],r('per_min')[1],num('per_min',p.per_min,1,30,1));
 h3(X.h_kinds);
 Object.keys(X.kinds).forEach(function(k){row(X.kinds[k][0],X.kinds[k][1],tog('kinds.'+k,p.kinds[k]))});
 h3(X.h_quiet);
 row(r('quiet')[0],r('quiet')[1],tog('quiet',p.quiet));
 row(r('quiet_from')[0],'',num('quiet_from',p.quiet_from,0,23,1));row(r('quiet_to')[0],'',num('quiet_to',p.quiet_to,0,23,1));
 row(r('quiet_trackers')[0],'',tog('quiet_trackers',p.quiet_trackers));
 h3(X.h_widget);
 row(r('widget')[0],r('widget')[1],tog('widget',p.widget));
 row(r('opacity')[0],r('opacity')[1],num('opacity',p.opacity,0.3,1,0.05));
 row(r('clickthrough')[0],r('clickthrough')[1],tog('clickthrough',p.clickthrough));
 h3(X.h_window);
 row(r('tray')[0],r('tray')[1],tog('tray',p.tray));
 row(r('start_full')[0],r('start_full')[1],tog('start_full',p.start_full));
 row(r('zoom')[0],r('zoom')[1],sel('zoom',String(p.zoom),[['0.8','80%'],['0.9','90%'],['1','100%'],['1.1','110%'],['1.25','125%'],['1.5','150%']]));
 row(r('autostart')[0],r('autostart')[1],tog('autostart',p.autostart));
 if(p.autostart)row(r('start_tray')[0],r('start_tray')[1],tog('start_tray',p.start_tray));
 if(M){
  h3(X.h_mqtt||'MQTT');
  row(r('mqtt_enabled')[0],r('mqtt_enabled')[1],togFn(M.enabled,function(){setM('enabled',!M.enabled)}));
  row(r('mqtt_host')[0],r('mqtt_host')[1],txt('text',M.host,function(v){setM('host',v)}));
  row(r('mqtt_port')[0],r('mqtt_port')[1],numFn(M.port||1883,1,65535,function(v){setM('port',v)}));
  row(r('mqtt_user')[0],r('mqtt_user')[1],txt('text',M.user,function(v){setM('user',v)}));
  row(r('mqtt_password')[0],r('mqtt_password')[1],txt('password',M.password,function(v){setM('password',v)}));
  row(r('mqtt_prefix')[0],r('mqtt_prefix')[1],txt('text',M.prefix,function(v){setM('prefix',v)}));
  row(r('mqtt_disc')[0],r('mqtt_disc')[1],txt('text',M.discovery_prefix,function(v){setM('discovery_prefix',v)}));
  var stTxt=(M.enabled?(M.connected?'ONLINE':'OFFLINE'):'OFF')+' · pub '+M.published+' · disc '+M.discovered+(M.last_error?' ('+M.last_error+')':'');
  var stEl=document.createElement('span');stEl.className='meta';stEl.textContent=stTxt;
  row(r('mqtt_status')[0],r('mqtt_status')[1],stEl);
  if(ME){var er=document.createElement('div');er.className='pp-err';er.textContent=ME;L.appendChild(er);}
 }
 if(MC){
  h3(X.h_macros||'Macros');
  var fp=document.createElement('span');fp.className='meta';fp.textContent=(MC.path||'')+' ('+MC.enabled_count+'/'+MC.count+')';
  row(r('macros_file')[0],r('macros_file')[1],fp);
  var cap=[];
  if(MC.last_ir)cap.push('IR '+MC.last_ir.proto+' addr='+MC.last_ir.addr+' cmd='+MC.last_ir.cmd);
  if(MC.last_nfc)cap.push('NFC hash='+MC.last_nfc.uid_hash);
  var cl=document.createElement('span');cl.className='meta';cl.textContent=cap.length?cap.join(' | '):'%MACRO_NONE%';
  row(r('macros_last')[0],r('macros_last')[1],cl);
  var rb=document.createElement('button');rb.className='btn';rb.textContent='↻ '+r('macros_reload')[0];
  rb.onclick=function(){af('/__app/macros_reload').then(function(res){return res.json()}).then(function(d){MC=d;draw()})};
  row(r('macros_reload')[0],r('macros_reload')[1],rb);
 }
}
function open_(){Promise.all([
 af('/__app/prefs').then(function(r){return r.json()}),
 af('/__app/bridge').then(function(r){return r.json()}).catch(function(){return null}),
 af('/__app/macros').then(function(r){return r.json()}).catch(function(){return null})
]).then(function(all){P=all[0].prefs;M=all[1];MC=all[2];ME='';draw();document.getElementById('pp').classList.add('on')})}
document.getElementById('pb2').onclick=open_;
document.getElementById('ppc').onclick=function(){document.getElementById('pp').classList.remove('on')};
document.getElementById('ppt').onclick=function(){af('/__app/test_popup')};
if(location.search.indexOf('prefs')>=0)open_();
})();
</script><script>
var TK='%TOKEN%',H={'X-Tengen-Token':TK};
function af(u){return fetch(u,{cache:'no-store',headers:H})}
var last=%LAST%,auto=%AUTO%,cd=3,timer=null;
var st=document.getElementById('st');
function go(m){clearInterval(timer);st.textContent='…';af('/__app/start?mode='+encodeURIComponent(m)).then(function(r){return r.text()}).then(function(t){if(t)st.textContent=t});}
document.querySelectorAll('button[data-m]').forEach(function(b){if(b.dataset.m===last)b.classList.add('on');b.onclick=function(){go(b.dataset.m)}});
if(auto&&last){timer=setInterval(function(){if(cd<=0){go(last);return}st.textContent='%COUNTDOWN%'.replace('{m}',last.toUpperCase()).replace('{n}',cd);cd--},1000);}
setInterval(function(){af('/__app/status').then(function(r){return r.json()}).then(function(s){if(s.msg)st.textContent=s.msg;document.getElementById('pb').style.width=(s.pct||0)+'%'}).catch(function(){})},300);
</script></body></html>"""


class App:
    def __init__(self, link, open_window=True):
        self.link = link
        self.cfg = cfg_load()
        self.engine = Engine(prefs=self.cfg.get("alerts"))
        self.eng_lock = threading.Lock()
        self.mode_on = ""              # mode HQ is really running in: usb / wifi
        self.popups = self.widget = self.tray = self.sse = None
        self.quitting = False
        self.hq_style = "denko"        # TENGEN theme (st.theme): denko / kurenai; popups and widget follow it
        self.ev_t = 0.0                # time of the last stick event
        self._place = ""
        self.focus_mode = bool(self.engine.prefs.get("quiet"))
        self.bridge = HomeAssistantBridge(cfg=self.cfg.get("mqtt"), log_fn=log)
        if self.bridge.enabled:
            self.bridge.start()
        self.macros = MacroEngine(
            path=os.path.join(APPDIR, "macros.json"),
            on_media_key=self._macro_media_key,
            on_focus_toggle=self._macro_focus_toggle,
            log_fn=log,
        )
        self.macros.ensure_file()
        self._macro_lock = threading.Lock()
        link.on_event = self.on_stick_event
        self.window = None
        self.html = None
        self.msg = ""
        self.pct = 0
        self.busy = False
        self.first = True
        self.port = PORT
        self.token = secrets.token_hex(16)

    @property
    def lang(self):
        d = self.link.dev_lang
        if d in TX and self.cfg.get("lang") != d:            # remember the firmware language so the next start uses it at once
            self.cfg["lang"] = d
            cfg_save(self.cfg)
        return d if d in TX else self.cfg.get("lang") if self.cfg.get("lang") in TX else os_lang()

    def t(self, key, **kw):
        s = TX[self.lang][key]
        return s.format(**kw) if kw else s

    def launcher_html(self, last, auto):
        rep = {"%LANG%": self.lang, "%SUB%": self.t("sub"), "%USB_S%": self.t("usb_s"), "%WIFI_S%": self.t("wifi_s"),
               "%AUTO_T%": self.t("auto"), "%AUTO_S%": self.t("auto_s"), "%HINT%": self.t("hint"),
               "%COUNTDOWN%": self.t("countdown").replace("'", "\\'"), "%LAST%": json.dumps(last), "%AUTO%": auto,
               "%TOKEN%": self.token,
               "%PP_BTN%": self.t("pp_btn"), "%PP_H%": self.t("pp_h"), "%PP_HINT%": self.t("pp_hint"),
               "%PP_TEST%": self.t("pp_test"), "%PP_DONE%": self.t("pp_done"),
               "%MACRO_NONE%": self.t("macro_none").replace("'", "\\'"),
               "%PP_TX%": json.dumps(PP_TX[self.lang], ensure_ascii=False).replace("</", "<\\/")}
        h = LAUNCHER
        for k, v in rep.items():
            h = h.replace(k, v)
        return h

    # --- window transitions ---
    def launcher(self, autostart=False, prefs=False):
        if self.window:
            self.window.load_url("http://127.0.0.1:%d/" % self.port + ("?auto=1" if autostart else "?prefs=1" if prefs else ""))

    def start(self, mode):
        if self.busy:
            return self.t("wait")
        self.cfg["mode"] = mode
        cfg_save(self.cfg)
        if mode == "auto":
            mode = "usb" if (self.link.connected() or self.link.find_port()) else "wifi"
        if mode == "wifi":
            self.msg = self.t("wifi_open")
            self.mode_on = "wifi"
            self.apply_prefs()
            if self.window:
                self.window.load_url(STICK_URL)
            return self.msg
        self.mode_on = "usb"
        self.busy = True
        self.apply_prefs()
        threading.Thread(target=self._start_usb, daemon=True).start()
        return self.t("usb_find")

    def _start_usb(self):
        try:
            t0 = time.time()
            while not self.link.connected():
                perm = getattr(self.link, "perm_err", "")
                self.msg = self.t("usb_perm", p=perm) if perm else self.t("usb_find2")
                if time.time() - t0 > 30:
                    self.msg = self.t("usb_none")
                    return
                time.sleep(0.3)

            def prog(got, size):
                self.pct = int(100 * got / max(1, size))
                self.msg = self.t("usb_load", p=self.pct)
            self.html = self.link.get_page(progress=prog)
            self.pct = 100
            self.msg = ""
            if self.window:
                self.window.load_url("http://127.0.0.1:%d/full" % self.port)
        except Exception as e:
            self.msg = self.t("failed", e=self.t(e.key, **e.kw) if isinstance(e, Msg) else e)
            log("USB старт:", e)
        finally:
            self.busy = False

    # ---------- alerts, widget, tray, bridge, macros ----------
    def _macro_media_key(self, key_name):
        pm.press(key_name)

    def _macro_focus_toggle(self):
        with self.eng_lock:
            self.focus_mode = not bool(self.focus_mode)
            on = self.focus_mode
            p = dict(self.engine.prefs)
            p["quiet"] = on
            self.engine.set_prefs(p)
            self.cfg["alerts"] = self.engine.prefs
        cfg_save(self.cfg)
        self.show_note({
            "kind": "macro",
            "kj": "集中" if on else "解除",
            "title": "FOCUS MODE ON" if on else "FOCUS MODE OFF",
            "text": self.t("focus_on" if on else "focus_off"),
            "sev": "info",
        })
        return on

    def _run_macro_event(self, ev, data):
        with self._macro_lock:
            res = self.macros.handle(ev, data)
        for item in res:
            if not item.get("ok"):
                log("макрос ошибка:", item.get("rule_id"), item.get("error"))
                if item.get("error") == "cloud_blocked":
                    self.show_note({
                        "kind": "macro",
                        "kj": "遮断",
                        "title": "MACRO BLOCKED",
                        "text": "%s · LAN only" % item.get("name", ""),
                        "sev": "alert",
                    })
            else:
                log("макрос выполнен:", item.get("rule_id"), item.get("action_type"), item.get("detail"))
                if item.get("action_type") != "focus_mode_toggle":
                    self.show_note({
                        "kind": "macro",
                        "kj": "連動",
                        "title": "MACRO EXECUTED",
                        "text": "%s (%s)" % (item.get("name", ""), item.get("detail") or item.get("action_type")),
                        "sev": "info",
                    })

    def bridge_json(self):
        st = self.bridge.status()
        st["password"] = self.bridge.config.get("password", "")
        return json.dumps(st, ensure_ascii=False)

    def set_mqtt_pref(self, k, v):
        cfg = self.bridge.config
        if k not in MQTT_DEF:
            return False, "unknown_key"
        cfg[k] = v
        try:
            self.bridge.configure(cfg)
        except ValueError:
            return False, self.t("mqtt_bad_host")
        saved = dict(self.bridge.config)
        self.cfg["mqtt"] = saved
        cfg_save(self.cfg)
        self.apply_prefs()
        return True, ""

    def macros_json(self):
        return json.dumps(self.macros.summary(), ensure_ascii=False)

    def reload_macros(self):
        with self._macro_lock:
            self.macros.load()
        self.apply_prefs()
        return self.macros.summary()

    def _ble_to_bridge(self):
        if not self.bridge.enabled:
            return
        try:
            if self.mode_on == "usb" and self.link.connected():
                js = self.link.api("/api/ble", timeout=3)
            elif self.mode_on == "wifi":
                with urllib.request.urlopen("http://192.168.4.1/api/ble", timeout=3) as r:
                    js = r.read().decode("utf-8")
            else:
                return
            data = json.loads(js)
            if isinstance(data, dict):
                self.bridge.feed("ble_api", data)
        except Exception:
            pass

    def on_stick_event(self, ev, js):
        parsed = None
        if ev != "_link" and isinstance(js, str) and js.startswith("{"):
            try:
                parsed = json.loads(js)
            except Exception:
                parsed = None
        with self.eng_lock:
            if ev == "_link":
                self.engine.link(js == "true")
                return
            self.ev_t = time.time()
            if ev == "st" and isinstance(parsed, dict):     # device theme: popup and widget style
                th = parsed.get("theme")
                if th in ("denko", "kurenai") and th != self.hq_style:
                    self.hq_style = th
                    if self.widget:
                        threading.Thread(target=self.widget.apply_style, daemon=True).start()
            elif ev == "intel" and isinstance(parsed, dict):
                pn = parsed.get("placeName")
                if isinstance(pn, str):
                    self._place = pn
            self.engine.feed_raw(ev, js)
        if isinstance(parsed, dict):
            if self.bridge.enabled and ev in ("ble", "sens", "wx", "intel", "ir", "nfc"):
                self.bridge.feed(ev, parsed)
            if ev in ("ir", "nfc"):
                threading.Thread(target=self._run_macro_event, args=(ev, parsed), daemon=True).start()

    def on_sse_link(self, ok):
        with self.eng_lock:
            self.engine.link(ok)

    def need_events(self):
        p = self.engine.prefs
        ir_m, nfc_m = self.macros.has_enabled_triggers()
        return bool(p.get("popups") or p.get("widget") or self.bridge.enabled or ir_m or nfc_m)

    def apply_prefs(self):
        """Turn on/off what alerts need, for the current mode and settings."""
        need = self.need_events()
        self.link.set_extra("ble,ir,nfc,sens,wx" if need and self.mode_on == "usb" else "")
        if need and self.mode_on == "wifi":
            if self.sse is None:
                import overlay
                self.sse = overlay.SseFeed(self.on_stick_event, self.on_sse_link)
            self.sse.start()
        elif self.sse:
            self.sse.stop()
        if self.widget:
            self.widget.set_shown(bool(self.engine.prefs.get("widget")))
        if self.tray:
            self.tray.refresh()

    def set_pref(self, k, v):
        if k == "zoom":
            try:
                v = min(1.5, max(0.8, float(v)))
            except Exception:
                v = 1.0
            if self.window:
                try:
                    self.window.evaluate_js(zoom_js(v))
                except Exception:
                    pass
        elif k == "autostart":
            v = bool(v)
            if not autostart_set(v):
                v = autostart_get()                       # failed: show the real state
        with self.eng_lock:
            p = dict(self.engine.prefs)
            if k.startswith("kinds."):
                kk = dict(p["kinds"])
                kk[k[6:]] = bool(v)
                p["kinds"] = kk
            else:
                p[k] = v
                if k == "quiet":
                    self.focus_mode = bool(v)
            self.engine.set_prefs(p)
            self.cfg["alerts"] = self.engine.prefs
        cfg_save(self.cfg)
        self.apply_prefs()
        if self.widget and k in ("opacity", "clickthrough", "style"):
            self.widget.apply_style()

    def toggle_pref(self, k):
        self.set_pref(k, not bool(self.engine.prefs.get(k)))

    def style(self):
        s = self.engine.prefs.get("style", "auto")
        s = {"nerv": "denko", "domain": "kurenai"}.get(s, s)          # legacy config values
        return self.hq_style if s not in ("denko", "kurenai") else s

    def show_main(self, prefs=False):
        w = self.window
        if not w:
            return
        try:
            w.show()
            w.restore()
        except Exception:
            pass
        if prefs:
            self.launcher(prefs=True)

    def quit(self):
        self.quitting = True
        try:
            self.bridge.stop()
        except Exception:
            pass
        if self.tray:
            self.tray.stop()
        try:
            import webview
            for w in list(webview.windows):
                w.destroy()
        except Exception:
            pass
        os._exit(0)

    def _settings_from_stick(self):
        try:
            if self.mode_on == "usb" and self.link.connected():
                js = self.link.api("/api/settings", timeout=3)
            elif self.mode_on == "wifi":
                with urllib.request.urlopen("http://192.168.4.1/api/settings", timeout=3) as r:
                    js = r.read().decode("utf-8")
            else:
                return
            c = cfg_from_settings(json.loads(js))
            if c:
                with self.eng_lock:
                    self.engine.set_cfg(c)
        except Exception:
            pass

    def ticker(self):
        """5 times a second: show ready popups, update the widget; every 30 s fetch alert settings from TENGEN.
        Popup style follows the device theme (st event)."""
        last_cfg = 0.0
        last_ble = 0.0
        while not self.quitting:
            time.sleep(0.2)
            now = time.time()
            if self.need_events() and now - last_cfg > 30:
                last_cfg = now
                threading.Thread(target=self._settings_from_stick, daemon=True).start()
            if self.bridge.enabled and now - last_ble > 10:
                last_ble = now
                threading.Thread(target=self._ble_to_bridge, daemon=True).start()
            if self.mode_on == "usb":
                self.on_stick_event("_link", "true" if (self.link.connected() and now - self.ev_t < 8) else "false")
            with self.eng_lock:
                notes = self.engine.pop()
                snap = self.engine.snapshot() if (self.widget and self.widget.shown) else None
                place = self._place
                focus = self.focus_mode
            for n in notes:
                self.show_note(n)
            if snap is not None:
                snap["place"] = place
                snap["focus"] = bool(focus)
                self.widget.update(snap)

    def show_note(self, n):
        p = self.engine.prefs
        n = dict(n, title=note_title(n.get("title", ""), self.lang))
        log("оповещение:", n["kind"], n["title"], n["text"])
        if p.get("native") or not self.popups:
            if self.tray and self.tray.notify("%s  %s" % (n.get("kj", ""), n["title"]), n["text"]):
                return
        if self.popups:
            self.popups.show(n, self.style(), p.get("duration", 4.5))

    def prefs_json(self):
        return json.dumps({"prefs": self.engine.prefs, "kinds": KINDS}, ensure_ascii=False)

    def full_html(self):
        h = self.html or "<html><body style='background:#000;color:#fff'>%s</body></html>" % self.t("no_page")
        i = h.find("<head>")
        inj = BRIDGE.replace("%TOKEN%", self.token) + "<script>" + KEYS + "</script>"
        return h[:i + 6] + inj + h[i + 6:] if i >= 0 else inj + h


def make_handler(app):
    link = app.link

    class H(http.server.BaseHTTPRequestHandler):
        def log_message(self, *a):
            pass

        def _send(self, body, ctype="application/json; charset=utf-8", code=200):
            b = body.encode("utf-8") if isinstance(body, str) else body
            self.send_response(code)
            self.send_header("Content-Type", ctype)
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(b)))
            self.end_headers()
            self.wfile.write(b)

        def _auth_ok(self, path):
            if path == "/__app/show" and not self.headers.get("Origin"):
                return True                                # local single_instance() check from second process
            return secrets.compare_digest(self.headers.get("X-Tengen-Token") or "", app.token)

        def do_GET(self):
            u = urllib.parse.urlparse(self.path)
            q = urllib.parse.parse_qs(u.query)
            p = u.path
            if (p.startswith("/__link/") or p.startswith("/__app/")) and not self._auth_ok(p):
                self._send('{"ok":false,"err":"forbidden"}', code=403)
                return
            if p == "/":
                last = app.cfg.get("mode", "")
                auto = "true" if ("auto" in q or app.first) and last else "false"
                app.first = False
                self._send(app.launcher_html(last, auto), "text/html; charset=utf-8")
            elif p in ("/full", "/tablet"):
                self._send(app.full_html(), "text/html; charset=utf-8")
            elif p == "/__link/want":
                link.want(q.get("q", [""])[0])
                self._send('{"ok":true}')
            elif p == "/__link/api":
                self._send(link.api(q.get("p", [""])[0]))
            elif p == "/__link/poll":
                self._send(link.poll())
            elif p == "/__app/start":
                self._send(app.start(q.get("mode", ["auto"])[0]), "text/plain; charset=utf-8")
            elif p == "/__app/status":
                self._send(json.dumps({"msg": app.msg, "pct": app.pct, "usb": link.connected(), "port": link.port_name}))
            elif p == "/__app/fs":
                if app.window:
                    app.window.toggle_fullscreen()
                self._send('{"ok":true}')
            elif p == "/__app/home":
                app.launcher()
                self._send('{"ok":true}')
            elif p == "/__app/show":                      # second launch of the app: show this window
                app.show_main()
                self._send('{"ok":true}')
            elif p == "/__app/prefs":
                self._send(app.prefs_json())
            elif p == "/__app/prefs_set":
                k = q.get("k", [""])[0]
                try:
                    v = json.loads(q.get("v", ["null"])[0])
                except Exception:
                    v = q.get("v", [""])[0]
                if k:
                    app.set_pref(k, v)
                self._send(app.prefs_json())
            elif p == "/__app/test_popup":                # "test" button in settings
                app.show_note({"kind": "new", "kj": "接近警告", "title": "TEST · NEW DEVICE NEARBY",
                               "text": app.t("test_text"), "sev": "alert"})
                self._send('{"ok":true}')
            elif p == "/__app/bridge":
                self._send(app.bridge_json())
            elif p == "/__app/bridge_set":
                k = q.get("k", [""])[0]
                try:
                    v = json.loads(q.get("v", ["null"])[0])
                except Exception:
                    v = q.get("v", [""])[0]
                ok, err = app.set_mqtt_pref(k, v) if k else (False, "missing_key")
                if ok:
                    self._send(json.dumps({"ok": True, "bridge": json.loads(app.bridge_json())}, ensure_ascii=False))
                else:
                    self._send(json.dumps({"ok": False, "err": err, "bridge": json.loads(app.bridge_json())},
                                          ensure_ascii=False), code=400)
            elif p == "/__app/macros":
                self._send(app.macros_json())
            elif p == "/__app/macros_reload":
                self._send(json.dumps(app.reload_macros(), ensure_ascii=False))
            else:
                self._send('{"ok":false}', code=404)

        def do_POST(self):
            u = urllib.parse.urlparse(self.path)
            p = u.path
            if not p.startswith("/__app/") or not self._auth_ok(p):
                self._send('{"ok":false,"err":"forbidden"}', code=403)
                return
            if p == "/__app/audit/save":
                try:
                    ln = int(self.headers.get("Content-Length") or 0)
                except Exception:
                    ln = 0
                if ln <= 0 or ln > audit_mod.MAX_REPORT_BYTES + 4096:
                    self._send('{"ok":false,"err":"bad_length"}', code=413)
                    return
                try:
                    body = json.loads(self.rfile.read(ln).decode("utf-8"))
                    kind = body.get("kind", "html")
                    if kind not in ("html", "json"):
                        self._send('{"ok":false,"err":"bad_kind"}', code=400)
                        return
                    ext = ".json" if kind == "json" else ".html"
                    saved = audit_mod.save_report(os.path.join(APPDIR, "audits"), body.get("filename", ""), body.get("content", ""), default_ext=ext)
                    self._send(json.dumps({"ok": True, "path": saved}, ensure_ascii=False))
                except Exception as e:
                    self._send(json.dumps({"ok": False, "err": str(e)}, ensure_ascii=False), code=400)
                return
            self._send('{"ok":false}', code=404)

    return H


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


def serve(app, port=PORT):
    """Local window server. The port is fixed (page settings persist per origin);
    if taken (second app window), use the next free one."""
    for p in range(port, port + 20):
        try:
            srv = Server(("127.0.0.1", p), make_handler(app))
        except OSError:
            continue
        app.port = p
        threading.Thread(target=srv.serve_forever, daemon=True).start()
        return srv
    raise RuntimeError("нет свободного порта для окна")


def main():
    import webview
    import overlay
    if os.environ.get("TENGEN_SELFTEST"):
        # CI: check PyInstaller packed everything (window, its engine, monitor, alerts) without starting the UI;
        # on a headless box Chromium has no GPU and crashes through no fault of ours.
        import overlay_html, events, bridge, macros, audit     # noqa: F401
        if sys.platform.startswith("linux"):
            import webview.platforms.qt                 # noqa: F401  (window engine on Linux: Qt WebEngine)
        print("selftest OK: webview + window engine + modules import", flush=True)
        log("selftest OK")
        return
    log("=== TENGEN desktop ===")
    for m in _MIGRATE_MSGS:
        log("миграция:", m)
    autostart_migrate()
    if not overlay.single_instance(PORT):
        log("уже запущено — показал окно первой копии")
        return
    link = Link(log_fn=log)
    Monitor(link, log_fn=log)
    app = App(link)
    serve(app)
    pr = app.engine.prefs
    if bool(pr.get("autostart")) != autostart_get():          # changed in the OS by hand: trust the OS
        app.set_pref("autostart", autostart_get())
    # window: previous position/size (if still on screen), maximized / fullscreen, start in tray
    geo = {"width": 1600, "height": 1000}
    r = pr.get("win_rect")
    W, H = overlay.screen_size()
    if isinstance(r, list) and len(r) == 4 and all(isinstance(v, (int, float)) for v in r) \
            and r[2] >= 900 and r[3] >= 600 and -50 <= r[0] <= W - 200 and -10 <= r[1] <= H - 100:
        geo = {"x": int(r[0]), "y": int(r[1]), "width": int(r[2]), "height": int(r[3])}
    hidden = "--tray" in sys.argv and bool(pr.get("start_tray", True))
    win = webview.create_window(APP_NAME, "http://127.0.0.1:%d/" % app.port, background_color="#000000",
                                min_size=(900, 600), js_api=JsApi(app), maximized=bool(pr.get("win_max")),
                                fullscreen=bool(pr.get("start_full")), hidden=hidden, **geo)
    app.window = win
    app.win_fs = bool(pr.get("start_full"))
    app.win_max = bool(pr.get("win_max"))
    rect = [geo.get("x"), geo.get("y"), geo["width"], geo["height"]]
    save_tmr = [None]

    def save_rect_later():
        if save_tmr[0] is not None:
            save_tmr[0].cancel()

        def go():
            if None not in rect:
                app.set_pref("win_rect", list(rect))
        tmr = threading.Timer(1.0, go)
        tmr.daemon = True
        save_tmr[0] = tmr
        tmr.start()

    def on_moved(x, y):
        if not (app.win_max or app.win_fs):
            rect[0], rect[1] = x, y
            save_rect_later()

    def on_resized(w, h):
        if not (app.win_max or app.win_fs):
            rect[2], rect[3] = w, h
            save_rect_later()

    def on_max():
        app.win_max = True
        app.set_pref("win_max", True)

    def on_restored():
        if app.win_max:
            app.win_max = False
            app.set_pref("win_max", False)
    for ev, fn in (("moved", on_moved), ("resized", on_resized), ("maximized", on_max), ("restored", on_restored)):
        try:
            getattr(win.events, ev).__iadd__(fn)
        except Exception as e:
            log("окно: нет события", ev, e)
    # alerts and widget (docs/tech/en/05-applications.md, 3.4): own always-on-top windows + tray icon
    for name, make in (("popups", overlay.Popups), ("widget", overlay.Widget), ("tray", overlay.Tray)):
        try:
            setattr(app, name, make(app))
        except Exception as e:
            log("не включилось:", name, e)

    def on_closing():
        # The close button (and taskbar "Close window") only hides the window if the app should live on:
        # a tray icon (and it is enabled) or the widget is on, which works standalone.
        # Quit is in the tray menu or the widget menu (right click).
        if not app.quitting:
            tray_ok = app.tray and app.tray.icon and app.engine.prefs.get("tray", True)
            widget_on = app.widget and app.engine.prefs.get("widget")
            if tray_ok or widget_on:
                win.hide()
                return False
        app.quit()
    win.events.closing += on_closing
    threading.Thread(target=app.ticker, daemon=True).start()

    first = [True]

    def on_loaded():
        try:
            wt = "Виджет поверх окон — F3" if app.lang == "ru" else "Widget on top — F3"
            win.evaluate_js(KEYS.replace("%WT%", wt))   # F11 / F2 / F3 and the widget button, also on the stick page (Wi-Fi)
            if float(app.engine.prefs.get("zoom", 1) or 1) != 1:
                win.evaluate_js(zoom_js(app.engine.prefs.get("zoom")))
        except Exception:
            pass
        if first[0]:
            first[0] = False
            if hidden and not (app.tray and app.tray.icon):   # "start in tray" requested but there is no icon: show the window
                try:
                    win.show()
                except Exception:
                    pass
    win.events.loaded += on_loaded
    # Linux: Qt WebEngine window (pip install, packs reliably); Windows / macOS: the system engine
    gui = "qt" if sys.platform.startswith("linux") else None
    webview.start(private_mode=False, storage_path=os.path.join(APPDIR, "webview"), gui=gui)


if __name__ == "__main__":
    main()
