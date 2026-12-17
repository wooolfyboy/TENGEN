<div align="center">

<img src="docs/boot.gif" width="640" alt="TENGEN boot animation">

# TENGEN 天眼

**See the invisible radio world around you — beautifully.**

Bluetooth · Wi-Fi · Sub-GHz · IR · NFC · sound · PC monitor turned into a living tactical HUD<br>
on the LilyGO T-Embed CC1101 Plus, on a tablet (TENGEN Tablet) and on a computer (TENGEN Desktop).<br>
**Receive-only sensing.** TENGEN never transmits on CC1101/nRF24/IR and never writes to cards.

[![release](https://img.shields.io/github/v/release/wooolfyboy/TENGEN?include_prereleases&style=flat-square&color=3fd9ff&label=release)](https://github.com/wooolfyboy/TENGEN/releases/latest)
[![build](https://img.shields.io/github/actions/workflow/status/wooolfyboy/TENGEN/build.yml?style=flat-square&label=build)](https://github.com/wooolfyboy/TENGEN/actions/workflows/build.yml)
[![license](https://img.shields.io/github/license/wooolfyboy/TENGEN?style=flat-square&color=7f97a3)](LICENSE)
![ESP32-S3](https://img.shields.io/badge/ESP32--S3-T--Embed%20CC1101%20Plus-3fd9ff?style=flat-square)
![receive only](https://img.shields.io/badge/RF-receive%20only-7f97a3?style=flat-square)
![languages](https://img.shields.io/badge/lang-EN%20%C2%B7%20RU-02090b?style=flat-square&labelColor=7f97a3)
![style](https://img.shields.io/badge/theme-DENKO-02090b?style=flat-square&labelColor=3fd9ff)
![style](https://img.shields.io/badge/theme-KURENAI-0b0b0b?style=flat-square&labelColor=e5262f)

[**Web Flasher**](https://wooolfyboy.github.io/TENGEN/) ·
[**Download**](https://github.com/wooolfyboy/TENGEN/releases/latest) ·
[What you need](#-what-you-need) ·
[Quick start](#-quick-start) ·
[Sections](#-sections) ·
[Tablet & desktop](#-tengen-tablet-and-tengen-desktop) ·
[FAQ](#-faq) ·
[Build](#-building-from-source) ·
[**Русский**](README.ru.md)

</div>

---

> **天眼 (tengen)** is Japanese for "heavenly eye" — the sight that sees what is hidden and far away.
> TENGEN shows what your eyes can't: the radio world around you — phones, earbuds, routers, remotes,
> key fobs, outdoor sensors, cards.

<div align="center">
<img src="docs/tablet_hq.jpg" width="100%" alt="TENGEN HQ on a tablet — every source on one screen">
<br><sub><b>HQ</b> on a tablet: the radio horizon, alerts, sensors, sound, remotes and cards on one screen. The device sends numbers — the tablet draws.</sub>
</div>

## ✨ Features

| | Section | What it shows |
|:-:|---|---|
| 📶 | **Bluetooth** | how many devices are nearby and what they are: phones, earbuds, watches, **item trackers**; AT-radar, BLE thermometers |
| 🎯 | **Locator / Swarm** | 2D/3D BLE room trilateration (up to **6 nodes** over encrypted `TGN2` ESP-NOW: **M5StickC Plus**, ESP32-C3/S3/C5) plus **5 GHz Wi-Fi** offloading via ESP32-C5 |
| 🛜 | **Wi-Fi** | networks around you, channel load, air activity, passive link diagnostics, finding the spot with the best signal |
| 📡 | **Wi-Fi Repeater** | pocket 2.4 GHz NAT repeater (`AP+STA` with NAPT), configured right on the device |
| 📻 | **Sub-GHz · 2.4G** | 315 / 433 / 868 / 915 MHz (`CC1101`) + **2.4 GHz wideband spectrum (`nRF24`)**, waterfall, bursts, **433 MHz outdoor weather sensors** |
| 🔦 | **IR · NFC** | "whose remote?" — protocol, brand, button code, **emergency IR shutdown**; "what card?" — card/tag type; **JSON decoders** without reflashing |
| 🎙 | **Sound** | 32-band SIMD spectrum (`esp-dsp`), 3D terrain, oscilloscope — from the microphone or from your computer's audio |
| 🛰 | **HQ & Intel** | **Command**, **Holo 3D**, **Locator 3D**, **Archive**, **Autopilot** + **Intelligence Engine** (learned places, Evil Twin, 433 jamming, **Co-Travel anti-stalking**) |
| 📓 | **Watch** | **Black Box** autonomous stealth RF recorder (PSRAM + **microSD** / LittleFS) with Time-Machine playback in HQ |
| 📋 | **Audit** | offline RF site survey and self-contained **HTML / PDF audit report** export (DENKO or KURENAI theme) |
| 💻 | **PC · Smart Home** | computer load, **now playing**, volume + in **TENGEN Desktop**: local **Home Assistant (MQTT)** bridge and **IR/NFC macros** |
| 🌀 | **Gallery** | 4D hypercube, torus, Life, pendulum, **planetarium**, **the ISS above you**, radio weather |
| ⚙️ | **Settings** | general, per section, **alerts** and **emergency** — the same on the device, tablet and computer |

<div align="center">
<img src="docs/screens.png" width="100%" alt="TENGEN screens">
<br><sub>The 320×170 device screen at 2×. Every image is the real drawing code captured in the simulator.</sub>
</div>

## 🧰 What you need

| | |
|---|---|
| **Device** | **LilyGO T-Embed CC1101 Plus** (ESP32-S3, 320×170 screen, wheel, CC1101, IR, PN532 NFC, microphone, speaker, LEDs, battery). The non-Plus T-Embed CC1101 works too, without the NFC section |
| **To install** | a computer with **Chrome** or **Edge** and a USB-C cable — nothing to install |
| **Optional** | an Android tablet or phone (TENGEN Tablet), any browser on the same Wi-Fi, a computer with TENGEN Desktop (Windows, macOS, Linux), or an **M5StickC Plus** as "Ear #2" for 2-stick BLE triangulation |

## 🚀 Quick start

<table>
<tr>
<td width="55%">

1. Download the flasher from [**Releases**](https://github.com/wooolfyboy/TENGEN/releases/latest):
   **`flash_tengen.html`** — one firmware for English and Russian.
2. Connect the T-Embed to your computer with a USB cable and open the file in **Chrome** or **Edge**.
3. Press **Install firmware**, pick *USB JTAG/serial debug unit* and **Connect**.
4. When it says **Done**, reconnect the cable. At first start TENGEN asks for the language: **English** or **Русский**.

The firmware is inside the file — no addresses, no file picking. Settings are **kept** when you reflash.

> Later updates can go **over the air**: Web section → page → **Update** tab.

</td>
<td width="45%"><img src="docs/flasher.png" alt="Single-file flasher in the browser"></td>
</tr>
</table>

**Language** is chosen on the device (Settings › Language) — the tablet and desktop interfaces follow it.

## 🕹 Controls

| | Action |
|---|---|
| **Wheel** | switch screens · select a row · change a value |
| **Wheel press** | the screen's main action (details, frequency, pause…) — shown at the bottom |
| **Side button** | back: details → screen → screen list → main menu |
| **Side button, hold 2 s** | power off · power on — hold ~1 s |

A section runs **only while it is open**: in the main menu the radios, microphone and CC1101 are off, which saves battery.

<div align="center">
<img src="docs/shutdown.gif" width="480" alt="Power-off animation">
</div>

## 📡 Sections

### 📶 Bluetooth

| Screen | What it shows |
|---|---|
| **Overview** | how many devices are nearby, the 2-minute trend, what the crowd is made of |
| **Scope** | distance by signal strength; trackers highlighted |
| **Nearest** | the nearest device on a gauge, distance estimate, closer/farther ticks |
| **Devices** | list; press for details: addresses, services, vendor, signal graph |
| **Weather** | BLE thermometers: Xiaomi (PVVX/ATC), BTHome, Govee, Qingping, SwitchBot, Ruuvi |

<details>
<summary><b>How TENGEN recognizes devices</b></summary>

- **Type** (phone, computer, audio, watch, TV, tracker, beacon, sensor…) — from what the device broadcasts itself:
  name, Appearance, services, Apple message types (AirPods, AirTag, iPhone…).
- **Vendor** — the Bluetooth SIG database is built in: ~4000 companies and ~700 member services.
- **No duplicates.** Phones rotate random addresses; when one goes silent and a new one with the same
  "handwriting" appears, they are merged into one device.
- **Range** — Settings › Bluetooth › Range: from "all" to "very near" (−60 dBm).
- **Your own devices** can be named ("my AirPods") from the tablet or computer.

</details>

### 🎯 Locator & Swarm (Up to 6 Nodes + 5 GHz Offloading)

Pair the T-Embed with 1 to 5 external nodes — **M5StickC Plus**, **ESP32-C3 SuperMini**, **ESP32-S3 Zero**, or **ESP32-C5** running the **Unified Ear** firmware (`nodes/ear_unified/`, backward-compatible with `nodes/m5stickc_plus/`).
Nodes scan BLE (and **5 GHz Wi-Fi** on ESP32-C5) and stream snapshots over encrypted **ESP-NOW (`TGN2`, Channel 6, compatible with `TGN1`)** to the T-Embed coordinator, which runs a weighted 2D/3D Levenberg-Marquardt solver to compute room coordinates with an error radius.

- **Wheel**: adjust baseline distance between Stick #1 and Stick #2 (1–12 m).
- **Wheel press**: 1-tap **Reference Anchor calibration** (calibrates antenna offsets and room path-loss exponent).
- **HQ › Locator 3D** on a tablet or PC renders 1–6 3D receiver monoliths, trilateration spheres, filter modes (`ALL`, `2X ONLY`, `NEAR`), and device naming.

### 📡 Wi-Fi Repeater (2.4 GHz NAT Router)

Built-in pocket Wi-Fi repeater (`AP+STA` + native lwIP NAPT): connects to an upstream 2.4 GHz router and broadcasts its own access point (`TENGEN-EXT` by default) with live client count, RSSI, and DL/UL throughput telemetry. Pick an upstream network from the scanner, set passwords with the wheel keyboard, and start/stop with one click — relaying continues in the background when you return to the menu.

### 🛜 Wi-Fi

| Screen | What it shows |
|---|---|
| **Networks** | networks (strongest first): channel, security, open networks; press for details and the router vendor (~39,000 in the database) |
| **Channels** | each network is a hill of its real width on its channel — which of 1 / 6 / 11 is free |
| **Activity** | packets per second on each channel and air noise |
| **Clients** | how many devices are in each network and how many are looking for Wi-Fi — counts only |
| **Find** | the selected network's signal, big, with ticks — find where Wi-Fi is best |

<sub>ESP32-S3 sees 2.4 GHz only. Scanning is passive: packet contents are never read, only headers for counting.</sub>

### 📻 Sub-GHz (CC1101) & 2.4 GHz Spectrum (nRF24)

| Screen | What it shows |
|---|---|
| **Spectrum** | ±2 MHz sweep around 315 / 433 / 868 / 915 MHz (`CC1101`) + **2.4 GHz ISM** (`2400–2525 MHz` via onboard `nRF24L01+`) plus a **waterfall** — the air's history |
| **Monitor** | one frequency and its **bursts**: key fobs, gates, doorbells, sensors |
| **Sensors** | 433 MHz outdoor thermometers (Nexus, Rubicson, LaCrosse, Acurite, Bresser, Fine Offset…) and a pulse analysis of the last packet |

<sub>CC1101 and nRF24 are never switched to transmit. Remotes and doorbells show only a fingerprint; codes are not stored. Custom OOK / IR / BLE protocols can be loaded without recompiling from `/decoders/*.json` (examples in `docs/decoders/`).</sub>

### 🔦 IR · NFC

- **IR — "whose remote?"**: point a remote at TENGEN and press a button. Protocol (NEC, Samsung, Sony, RC5/RC6, LG…),
  likely brand, address and button code, waveform, press history.
- **Emergency IR shutdown**: in **Settings › Emergency**, bind any remote button to trigger a countdown with siren and red LED strobe before deep sleep.
- **NFC — "what card?"**: touch a card or tag. Type (MIFARE, NTAG, DESFire, FeliCa…), a hint ("transit card",
  "tag"), public tag records. **Bank cards: number and name are never read** — only "is it a payment card".
  The UID is partly hidden.

### 🎙 Sound

32-band spectrum, 3D terrain, reactor, level meter, oscilloscope and X-Y figures.
**Source** — Settings › Sound › Source: auto / mic / PC. With TENGEN Desktop the screens follow the audio
playing on the computer — clean, no microphone.

### 🛰 HQ, Intelligence & RF Audit

Five HQ sub-views in the tablet/desktop UI (styled in Evangelion MAGI × Zen) plus the **Audit** view:

- **Command**: everything on one screen — radio horizon (Bluetooth, Wi-Fi, 433 MHz sensors), air-activity level with per-source breakdown, outdoor temperature, sound, last remote and card, event log, and the **Time-Machine** archive scrubber.
- **Contextual Intelligence (`IntelEngine`)**: automatically learns GPS-free Wi-Fi place fingerprints and 24-hour baselines (Welford's algorithm), detecting **433 MHz jamming**, **Wi-Fi Evil Twin**, new stationary emitters (**Room Snapshot**), and **Co-Travel anti-stalking** (a tracker following you across multiple environments).
- **Holo 3D**: interactive 360° WebGL Sephirotic / AT-Field dome with toggleable RF layers and live event shockwaves.
- **Locator 3D**: 3D room trilateration view (when paired with 1–5 `Unified Ear` / `Ear #2` nodes).
- **Archive**: Black Box event log, Time-Machine replay, and CSV/JSON export from PSRAM + microSD / LittleFS.
- **Autopilot**: Cinema Director mode that cycles through 3D/HUD views, hides chrome when idle, and jumps to live RF / IR / NFC / tracker events.
- **Audit (RF Site Survey)**: dedicated walkthrough / overnight survey view exporting a self-contained offline **HTML / PDF report** (DENKO or KURENAI print theme).

**Alerts** are configurable: what counts as "near", when a new device or a tracker raises an alert, sensitivity,
the attention and alarm thresholds, which sources count, blinking and the "接近警告" plate.
The same settings live in Settings › Alerts on the device, tablet and computer, and behind the ⚙ button on the HQ screen.

### 📓 Watch (Black Box)

Autonomous stealth RF recorder ("Дозор") built on a PSRAM ring buffer + **microSD** daily archive (`/tengen/bb/YYYYMMDD.bbf/.bbe`, up to 512 MB) with automatic fallback to internal LittleFS:

- **Stealth Watch**: when armed, periodically wakes BLE, Wi-Fi, Sub-GHz, and Sound to log 32-byte telemetry snapshots and 48-byte RF/probe events (15 s cycle on USB, 30 s on battery).
- **Archive**: view recorded frames, events, and storage usage on the device, or scrub and export history in **HQ › Command** and **HQ › Archive**.

### 🌀 Gallery

<div align="center"><img src="docs/tesseract.gif" width="420" alt="Tesseract — 4D hypercube"></div>

**Tesseract**, **torus**, Conway's **Life**, **double pendulum** — beautiful on their own.
**Sky** — a planetarium over your city: ~1600 stars, constellations, the Sun, the Moon with its phase, planets.
**Globe** — the ISS, Tiangong and Hubble on their real orbits and the next pass over you.
**Weather** — "radio weather": clouds from the devices around, rain from 433 MHz packets, thunder from loud sound,
plus the temperature from an outdoor sensor.

<sub>City — Settings › General › City (or the tablet's GPS). Exact time and orbits come from TENGEN Desktop;
the device remembers them and keeps computing on its own, offline.</sub>

## 📱 TENGEN Tablet and TENGEN Desktop

<div align="center">
<img src="docs/tablet_sections.jpg" width="100%" alt="TENGEN Tablet — Bluetooth AT-radar, Holo 3D dome, Wi-Fi channels, Sub-GHz spectrum, sound, gallery">
</div>

Every section at full screen resolution: a volumetric AT-radar, Holo 3D dome, Locator 3D room field, Wi-Fi ridges, a deep Sub-GHz waterfall,
sound terrain, HQ, Black Box Archive, Cinema Autopilot, and the gallery. TENGEN sends only numbers; the tablet or computer draws everything —
60 frames per second, no internet. The page is served **by the device itself**, so it always matches the
firmware and updates together with it.


| | How to connect |
|---|---|
| **Browser** (phone, tablet, computer) | open **Web** on TENGEN → scan the QR code or join `TENGEN-XXXX` → `192.168.4.1`. Choose **LITE** (a light page for phones) or **FULL** (the full scene) |
| **TENGEN Tablet** (Android, `tengen_tablet.apk`) | the same scene full screen, plus **GPS**: sky and globe use your coordinates. Install: copy the APK to the tablet, open it, allow installation |
| **TENGEN Desktop** (Windows `tengen_desktop.exe`; macOS / Linux — see below) | HQ and every section in a window **over the USB cable** (your computer keeps its internet) or over TENGEN's Wi-Fi. Includes the PC monitor: load, now playing, volume, PC audio for Sound, exact time and satellite orbits |

<div align="center">
<img src="docs/desktop_pc.jpg" width="100%" alt="TENGEN Desktop — PC monitor">
<br><sub>TENGEN Desktop on a laptop: the PC section — load, memory, network, battery, now playing.</sub>
</div>

<details>
<summary><b>TENGEN Desktop details</b></summary>

- Start: connect TENGEN with a cable and run `tengen_desktop.exe` — the device opens Web by itself.
  Modes: **USB**, **Wi-Fi**, **Auto** (the last choice is remembered). F11 — full screen, F2 — mode choice.
- **Settings, Smart Home & Macros**: **F2 → ⚙ Alerts & widget** (or **Smart Home · MQTT** in **Settings › Actions**) — popups, always-on-top widget, UI scale (80–150%), start to tray, local **Home Assistant MQTT Discovery** bridge (LAN/localhost only: BLE & 433 MHz weather sensors, Intel state, IR/NFC triggers) and **local macros** (`%APPDATA%\TENGEN\macros.json` — trigger media keys, Focus mode, local LAN webhooks, or OS commands from an IR remote button or NFC tag tap).
- The track title comes from the Windows "Now playing" panel; if an app doesn't report it there, from the
  window title (Spotify, a YouTube tab).
- Log file: `%APPDATA%\TENGEN\desktop.log`.
- The EXE is not code-signed (that needs a paid certificate), so at first start Windows SmartScreen may say
  "Windows protected your PC" — press **More info → Run anyway**.

</details>

<details>
<summary><b>macOS and Linux (community builds, untested on real hardware)</b></summary>

The releases also carry **`TENGEN-Desktop-mac.zip`** (Apple Silicon) and
**`TENGEN-Desktop-linux-x86_64.AppImage`**. They are built and smoke-tested automatically, but nobody has
run them with a real TENGEN yet — reports are welcome.

| | macOS | Linux |
|---|---|---|
| HQ window, USB and Wi-Fi modes | ✅ | ✅ (Qt WebEngine) |
| Load, memory, network, battery | ✅ | ✅ |
| Media keys (play/pause, tracks, volume) | ✅ Spotify / Music + system volume | ✅ via `playerctl` + `pactl`/`amixer` |
| Track title | ✅ Spotify / Music | ✅ any MPRIS player or browser (`playerctl`) |
| PC audio for Sound | ❌ (macOS has no system loopback) | ✅ PulseAudio / PipeWire monitor |
| Popups, widget, tray | ✅ (notifications via the system) | ✅ (`notify-send`; tray needs AppIndicator or X11) |

- **macOS:** unzip, move **TENGEN Desktop.app** to Applications. The app is not signed by Apple, so the
  first time open it with **right-click → Open → Open**. The serial port is `/dev/cu.usbmodem…`.
  Log: `~/Library/Application Support/TENGEN/desktop.log`.
- **Linux:** `chmod +x TENGEN-Desktop-linux-x86_64.AppImage` and run it. Access to the USB port needs the
  `dialout` group: `sudo usermod -aG dialout $USER`, then log out and back in (the app shows this hint if
  the port is denied). Optional: `sudo apt install playerctl` (track title and media keys), `libfuse2`
  (to run AppImages on newer distros), `libportaudio2` (PC audio). Log: `~/.config/TENGEN/desktop.log`.

</details>

<details>
<summary><b>Over-the-air updates and rollback</b></summary>

Web → page → **Update** accepts `tengen_full_0x0.bin` and `tengen_firmware_ota.bin` from the release.
The new firmware goes to the second slot as a trial: if it does not run for 15 seconds, the bootloader
**restores the previous one** by itself.

</details>

## 🎨 Themes — DENKO 電光 and KURENAI 紅

The theme is chosen on the device: Settings › Theme. The tablet, phone and computer follow it.
Until a screen knows the device's theme, startup is plain black and white.

- **DENKO 電光** — a glowing HUD on a dark background: cyan neon, bloom, scanlines. HQ is orange.
- **KURENAI 紅** — manga punk: only black, white and red, skewed white plates, big condensed numbers,
  no glow — which also makes it faster.

<img src="docs/tablet_kurenai.jpg" width="100%" alt="Sections on a tablet — KURENAI theme">

<img src="docs/screens_kurenai.png" width="100%" alt="Device screens — KURENAI theme">

## 🔒 Privacy, the receive-only principle and responsible use

- TENGEN **transmits nothing** in sensing modes: CC1101, nRF24, and IR are never switched to transmit, NFC only reads, and Wi-Fi scanning is passive.
  The only permitted local RF transmissions are its own Wi-Fi access point while **Web** is open, **ESP-NOW** telemetry between **Swarm** nodes, and the manually enabled **Wi-Fi Repeater**.
- It shows only what devices already broadcast to everyone around. Wi-Fi packet contents are never read,
  remote codes are not stored, bank card numbers and names are not read.
- Everything works **offline**, with no cloud: data never leaves the device and your tablet/computer.
- TENGEN is for looking at the radio world around you, not for interfering with it. Laws on radio reception and privacy differ
  between countries — use it where and how it is legal, and respect other people's privacy.

## ❓ FAQ

<details>
<summary><b>What hardware do I need?</b></summary>

**LilyGO T-Embed CC1101 Plus** (ESP32-S3, 320×170 screen, wheel, CC1101, IR, PN532 NFC, microphone, speaker,
LEDs, battery). The non-Plus version works too, without the NFC section.

</details>

<details>
<summary><b>Can it find direction and exact distance?</b></summary>

With a single stick it can only tell "closer / farther", and meters are a rough estimate from signal
strength — walls and bodies change it a lot. The angle on the radar is for visual clarity.
To get 2D/3D room coordinates `(X, Z)`, use **Locator 2x** mode with a second **M5StickC Plus** ("Ear #2").

</details>

<details>
<summary><b>Why are many devices "unknown"?</b></summary>

Modern phones deliberately broadcast very little and rotate their addresses. TENGEN merges such addresses,
but the type and vendor can't always be known.

</details>

<details>
<summary><b>Does it see 5 GHz networks?</b></summary>

The onboard ESP32-S3 radio works in 2.4 GHz only. For **5 GHz Wi-Fi** visibility, pair an external **ESP32-C5** Swarm node running `nodes/ear_unified/` — it streams discovered 5 GHz networks to TENGEN over ESP-NOW.

</details>

<details>
<summary><b>How do I switch the language?</b></summary>

On the device: **Settings › Language** (English / Русский). It switches at once; TENGEN Tablet and TENGEN Desktop follow the device.

</details>

## 🛠 Building from source

**Version** — one for everything, in `VERSION`. Release: Actions → build → Run workflow, `release_tag = vX.Y`.

**Technical documentation** — architecture, protocols, algorithms, build: [`docs/tech/en/`](docs/tech/en/) (also as PDF in every release; Russian: [`docs/tech/ru/`](docs/tech/ru/)).

<details>
<summary><b>Firmware</b></summary>

You need [PlatformIO](https://platformio.org/). One firmware for both languages: strings are written as
`L("English", "Русский")` (`src/core/lang.h`), the language is chosen on the device.

```bash
pio run
pio run -t buildfs
```

Board profile — `boards/T_Embed_PN532.json` (from the LilyGO repository), 16 MB partition table — `boards/partitions_tengen_16mb.csv`.
Merged firmware image for offset `0x0` (when flashing manually via `esptool`, also flash `littlefs.bin` / `tengen_webui.bin` at `0xef0000`; to preserve NVS settings, prefer `flash_tengen.html`):

```bash
esptool --chip esp32s3 merge-bin -o tengen_full_0x0.bin 0x0 bootloader.bin 0x8000 partitions.bin 0xe000 boot_app0.bin 0x10000 firmware.bin
```

Single-file flasher (skips NVS and flashes `webui` at `0xef0000`): `python tools/flasher/make_flasher.py tengen_full_0x0.bin flash_tengen.html vX.Y --webui .pio/build/t-embed-cc1101/littlefs.bin`.

</details>

<details>
<summary><b>WebApp (tablet & desktop UI)</b></summary>

`tools/webapp/src` (Vite + ESM, HTML, CSS, JS) → `python3 tools/webapp/build.py` → `tools/webapp/dist_fs/` (gzipped bundles + `manifest.json` for the 1 MB LittleFS `webui` partition).
UI text is written in English; `tools/webapp/i18n/en.json` and `ru.json` are checked for 100% key parity (`check_i18n.py`).
CI check: `python tools/webapp/build.py --check`.
Without a device: `python3 tools/webapp/mock.py page.html 8090 [ru] [kurenai]`.

</details>

<details>
<summary><b>TENGEN Desktop and TENGEN Tablet</b></summary>

- Desktop: `tools/desktop` (Python + pywebview), single-file build — `tools/desktop/build_exe.py` (PyInstaller, CI on Windows); macOS / Linux — `tools/desktop/build_xplat.py` (CI: `.github/workflows/desktop-xplat.yml`).
- Tablet: `app/` (Capacitor, Android), the APK is built in CI. Official APKs are signed with the TENGEN key
  from the repository secrets; a build without it (a fork, your own build) is signed with the Android debug key —
  it works, but installs as a separate app, not as an update over the official one.

</details>

<details>
<summary><b>Screen simulator</b></summary>

`tools/sim/build.sh` compiles the real drawing code on a PC and saves every screen to `tools/sim/out/`.

</details>

<details>
<summary><b>Project layout</b></summary>

```
src/main.cpp              startup and main loop
src/core/                 menu, display, themes, buttons, power, battery, settings, RadioScheduler, StorageFS (SD/LittleFS), decoders, blackbox
src/ble/ src/wifi/        Bluetooth, Wi-Fi, diagnostics, and Wi-Fi Repeater (NAPT)
src/intel/                Contextual Intelligence Engine: place profiles, anomalies, Co-Travel anti-stalking
src/locator/ src/swarm/   Swarm 2D/3D BLE trilateration & 5 GHz offloading (ESP-NOW TGN2/TGN1)
src/subghz/               CC1101 (receive only) & nRF24 (2.4 GHz spectrum): spectrum, monitor, 433 MHz sensors
src/probe/                IR receiver and NFC (read only) + declarative decoders
src/audio/                microphone (esp-dsp SIMD FFT), spectrum, PC audio
src/web/                  Wi-Fi AP, LittleFS WebUI, WebSocket /ws, API, OTA, USB link
src/link/                 binary COBS+CBOR+CRC16 protocol & non-blocking PSRAM output queue
src/pc/  src/gallery/     PC monitor; gallery, sky, globe, radio weather
nodes/ear_unified/        unified Swarm Ear firmware (M5StickC Plus / C3 / S3 / C5)
tools/webapp/             modular WebApp (Vite + ESM, EN/RU, RF Audit)
tools/desktop/            TENGEN Desktop (USB/Wi-Fi, PC monitor, MQTT/HA bridge, IR/NFC macros)
tools/intel_test/         standalone C++17 host test suites
tools/flasher/            single-file flasher (esptool-js)
tools/sim/                screen simulator
```

</details>

## 📜 Licenses

Project code — **MIT** (`LICENSE`).

- Fonts (one family draws both Latin and Cyrillic, so switching the language never shifts the layout): **Exo 2**, **Oswald**,
  **JetBrains Mono** — SIL OFL 1.1; the 天眼 seal — **IPAGothic** (IPA Font License).
- Flasher: [**esptool-js**](https://github.com/espressif/esptool-js) © Espressif — Apache 2.0.
- Libraries: TFT_eSPI, NimBLE-Arduino, Adafruit NeoPixel, ESP-IDF / Arduino-ESP32.
- Data: Bluetooth SIG (Company ID, member UUID), IEEE OUI; [d3-celestial](https://github.com/ofrohn/d3-celestial) — BSD-3;
  [world-atlas](https://github.com/topojson/world-atlas) — ISC; orbits — [CelesTrak](https://celestrak.org);
  433 MHz sensor decoding follows the protocol notes of [rtl_433](https://github.com/merbanan/rtl_433).

<div align="center">
<br>
<b>// TENGEN 天眼</b>
</div>
