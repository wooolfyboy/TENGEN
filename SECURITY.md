# Security Policy / Политика безопасности

## Supported Versions / Поддерживаемые версии

| Version | Supported | Notes |
|---|---|---|
| `1.1.x` | :white_check_mark: Yes | Active release (16 MB layout with LittleFS `webui` partition) |
| `< 1.1` | :x: No | Upgrade via USB (`flash_tengen.html` or `tengen_full_0x0.bin`) |

---

## Security & RF Safety Model

TENGEN 天眼 is built around two non-negotiable invariants:

1. **Strict Receive-Only (RX-Only):**
   - CC1101 never issues `STX` strobe; IR TX (`GPIO 2`) remains held `LOW`.
   - PN532 NFC only performs passive reads (UID / ATQA / SAK / open NDEF / `SELECT PPSE`) and never writes to cards.
   - `nRF24L01+` operates strictly in `PRIM_RX = 1` sweep mode.
   - Wi-Fi capture is passive (headers/counters only; no deauth or beacon injection).
2. **Strict Local-First / Zero Cloud:**
   - No cloud accounts, telemetry uploads, or external HTTP(S) CDN dependencies in the WebUI or Desktop app.
   - TENGEN Desktop MQTT/Home Assistant Discovery and webhook macros are strictly restricted to `localhost`, `*.local`, and private LAN subnets.

---

## Reporting a Vulnerability / Сообщение об уязвимости

**English:**  
Please **do not** open a public GitHub Issue for security vulnerabilities (such as path traversal in `webui_fs`/`StorageFS`, USB/WebSocket parser memory corruption, replay protection bypass in `TGN2`, or LAN-restriction bypasses in Desktop macros/bridge).

Instead, report privately via **GitHub Security Advisories** (**Security → Advisories → Report a vulnerability**). Include:
- Affected version and component (Firmware, WebUI, Android APK, or TENGEN Desktop)
- Steps to reproduce or minimal proof-of-concept
- Potential impact

**Русский:**  
Пожалуйста, **не публикуйте** уязвимости в открытых Issues (например, обход путей в `webui_fs`/`StorageFS`, переполнение буферов в парсерах USB/WS, обход защиты от повторов в `TGN2` или обход проверки локальной сети в макросах/мосте Desktop).

Сообщайте о них приватно через вкладку **Security → Advisories → Report a vulnerability** с указанием версии, компонента и шагов воспроизведения.
