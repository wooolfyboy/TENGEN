# Declarative Decoder Profiles (`/decoders/`)

TENGEN loads custom **receive-only** decoder profiles at boot (and via `GET /api/decoders/reload`) from `/decoders/*.json` on **microSD** (primary) or **LittleFS** (fallback). Up to **16 profiles per modality** (`ook`, `ir`, `ble`) are stored in PSRAM.

Every profile is a single flat/nested JSON object (`<= 4096` bytes) with `"type": "ook" | "ir" | "ble"`.

## 1. OOK (`"type": "ook"`)
Supports `ppm`, `pwm`, and `manchester` demodulation, sync/strip bits, `crc8`, `crc8_ref`, `sum8`, `xor8`, and `nibble_sum4` integrity checks, plus bit-field extraction (`id`, `ch`, `temp`, `hum`, `bat`, `btn`) with `scale`, `offset`, `signed`, `lsb`, `sign_mag`, and `invert`.
- `"kind": "remote"` hashes extracted ID bits with FNV-16 and never exposes raw remote hex (`rowBits = 0`).

See [`example_ook_sensor.json`](example_ook_sensor.json).

## 2. IR (`"type": "ir"`)
Supports `pdm` (pulse-distance) and `pwm` (pulse-width) bursts with optional header mark/space, repeat space, fixed preamble bits, toggle bit, and inverted address/command verification.

See [`example_ir_remote.json`](example_ir_remote.json).

## 3. BLE Passive Sensors (`"type": "ble"`)
Matches `ad_type` (`"0x16"` Service Data or `"0xFF"` Manufacturer Data) + 16-bit `id16` + optional hex `prefix`, and extracts `temp`, `hum`, `batt`, `press`, `co2`, `lux`, `door`, `motion`, `leak` fields from payload byte offsets.

See [`example_ble_sensor.json`](example_ble_sensor.json).

## Inspection & Reload
- `GET /api/decoders` — returns loaded profile names and active storage backend.
- `GET /api/decoders/reload` — re-scans `/decoders/` without rebooting.
