# Contributing to TENGEN 天眼

Contributions are welcome! Whether it is a bug fix, a new declarative decoder profile, or documentation improvements, please follow the project guardrails below.

---

## Non-Negotiable Guardrails

1. **Strict Receive-Only (RX-Only):** TENGEN never transmits RF/IR attacks or writes to NFC cards. Pull requests adding active jamming, deauth, replay TX, or card writing will not be accepted.
2. **Local-First / Zero Cloud:** Keep WebUI, firmware, Android, and Desktop 100% functional offline on LAN/USB with zero external URLs or telemetry.
3. **Hardware & Memory Discipline (`T-Embed CC1101 Plus`):**
   - Share `&tft.getSPIinstance()`, wrap non-TFT SPI transactions properly, restore `SET_BUS_READ_MODE` when reading, and never touch SPI from an ISR.
   - Allocate large buffers (`> 4 KB`) in 8 MB Octal PSRAM via `psAlloc<T>()`.
4. **UI & Localization Parity:**
   - Use `theme.cpp` semantic tokens (`DENKO` / `KURENAI`) for device UI colors.
   - Keep English and Russian strings in sync (`L("EN", "RU")` in firmware; `tools/webapp/i18n/en.json` and `ru.json` in WebUI).

---

## Local Verification Before Opening a PR

Run these checks locally before submitting changes:

```bash
# 1. WebApp bundle, EN/RU i18n parity, and offline URL/budget checks
python tools/webapp/build.py --check
node tools/webapp/test_audit.mjs

# 2. Host C++ test suites (Intel, RadioScheduler, COBS+CBOR/SHA1, Swarm, nRF24, WebUI, Decoders)
python tools/intel_test/run_tests.py

# 3. Desktop unit tests
python tools/desktop/test_events.py
python tools/desktop/test_bridge.py
python tools/desktop/test_transport.py
python tools/desktop/test_audit.py

# 4. Firmware & LittleFS WebUI build
pio run
pio run -t buildfs
```

---

## Contributing Declarative Decoders (`/decoders/*.json`)

You can add support for new 433 MHz OOK sensors, IR remotes, or BLE sensors without modifying C++ firmware. See [docs/decoders/README.md](docs/decoders/README.md) and the example JSON profiles in [docs/decoders/](docs/decoders/).

---

## Для участников из России (кратко)

- Проект строго **RX-Only** (без атак и передачи в эфир) и **Zero Cloud** (без облаков и внешних CDN).
- Все строки интерфейса должны иметь перевод на **EN и RU** (`L("EN", "RU")` в прошивке и `en.json`/`ru.json` в WebApp).
- Перед Pull Request прогоните `build.py --check`, `tools/intel_test/run_tests.py`, тесты `tools/desktop/test_*.py` и сборку `pio run` + `pio run -t buildfs`.
