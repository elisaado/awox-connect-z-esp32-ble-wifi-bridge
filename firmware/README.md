# AwoX / EGLO Connect-Z ESP32 firmware

ESP32 (classic) firmware that controls a **Connect-Z / EGLO** lamp over BLE and
exposes a REST API over WiFi. The protocol is documented in
[`../docs/protocol.md`](../docs/protocol.md); every frame format was
additionally verified against the decompiled AwoX app (`g9/c.java`, `i9/*.java`,
`TelinkNative` AES primitives).

## Layout

```
firmware/
├── firmware.ino          # main sketch: WiFi bring-up + HTTP loop + task spawn
├── include/config.h      # ALL user configuration (MAC, mesh creds, WiFi, port)
├── src/
│   ├── awox_protocol.{h,cpp}   # crypto (AES-128-ECB + byte reversal), CRC-8,
│   │                           # frame builders, status-block decoder
│   ├── awox_state.{h,cpp}      # thread-safe lamp state store
│   ├── awox_client.{h,cpp}     # NimBLE GATT client: connect, auth, keep-alive,
│   │                           # command queue, reconnect w/ exponential backoff
│   └── http_server.{h,cpp}     # REST API (synchronous ESP32 WebServer)
└── test/                 # host-side unit tests for the protocol module
```

The BLE worker runs as a FreeRTOS task pinned to core 0; the HTTP server is
serviced from the Arduino loop on core 1. HTTP handlers only *enqueue*
commands — the BLE task executes them with the protocol-mandated >=120 ms
write spacing, so the API never blocks on the radio.

## Configuration

Edit `include/config.h`:

| Constant | Meaning | How to find it |
|---|---|---|
| `LAMP_MAC` | lamp BLE address | nRF Connect — all Connect-Z lamps start `A4:C1:…` |
| `MESH_NAME` | mesh network name | AwoX/EGLO app (per *network*) |
| `MESH_PASSWORD` | mesh network password | app; default `"1234"` on new installs |
| `MESH_ADDRESS` | lamp's 16-bit mesh address | app device info, or the lamp's BLE advertisement (company ID `0x013C`, u16 LE at payload offset ~11) via nRF Connect |
| `WIFI_SSID` / `WIFI_PASSWORD` | WiFi credentials | 2.4 GHz only (ESP32) |
| `HTTP_PORT` | REST API port | default 80 |
| `TZ_OFFSET_SEC` / `NTP_SERVER` | best-effort clock sync | only matters for lamp schedules |

## Build

Requires the [dev shell](../flake.nix) (`nix develop`), which provides
`arduino-cli`, `esptool`, `curl` and `python3`. On first use install the ESP32
board package and NimBLE-Arduino:

```sh
nix develop
arduino-cli config init --overwrite
arduino-cli config set board_manager.additional_urls \
    https://espressif.github.io/arduino-esp32/package_esp32_index.json
arduino-cli core update-index
arduino-cli core install esp32:esp32
arduino-cli lib install NimBLE-Arduino
```

Compile (huge_app partition — the default 1.2 MB app partition is ~97% full
with WiFi+BLE+logging):

```sh
arduino-cli compile --fqbn "esp32:esp32:esp32:PartitionScheme=huge_app,DebugLevel=info" firmware
```

`DebugLevel=info` is what enables the serial event log (`log_i`); `DebugLevel=none`
(the default) compiles all logging out.

## Flash & monitor

```sh
arduino-cli upload --fqbn "esp32:esp32:esp32:PartitionScheme=huge_app,DebugLevel=info" \
    -p /dev/ttyUSB0 firmware
arduino-cli monitor -p /dev/ttyUSB0 --config 115200
```

(Adjust the port; on Linux you may need to add yourself to the `dialout` group.
For a DOIT/DevKit board you can also use
`--fqbn esp32:esp32:esp32doit-devkit-v1` — that board pins the default
partition scheme, which still compiles but leaves little headroom.)

## HTTP API

All endpoints return JSON. Mutations return `{"ok":true}` (or
`{"ok":false,"error":"queue full"}` with HTTP 200, `{"error":…}` with HTTP 400
for invalid bodies, 404 for unknown paths).

| Method & path | Body | Effect |
|---|---|---|
| `GET /api/status` | — | full state: `connected`, `authenticated`, `on`, `brightness` (0-100), `color_hue` (0-360), `color_saturation` (0-100), `white_temperature` (mireds 153-454), `mode` (`white`/`colour`/`candle`/`sequence`/`unknown`), `mesh_address`, `last_update_ms`, `uptime_ms`, `wifi_rssi`, `ip` |
| `POST /api/power` | `{"on": true}` | power on/off (cluster `0x0006`) |
| `POST /api/brightness` | `{"percent": 0-100}` | white/colour brightness (cluster `0x0008`, sub `0x04`) |
| `POST /api/color` | `{"hue": 0-360, "saturation": 0-100}` | HSB colour (cluster `0x0300`, sub `0x06`) |
| `POST /api/white_temperature` | `{"mireds": 153-454}` or `{"percent": 0-100}` | colour temperature (cluster `0x0300`, sub `0x0A`) |
| `POST /api/candle` | `{"level": 0-100}` | candle mode (cluster `0x0008`, sub `0x10`) |
| `POST /api/refresh` | — | queue a status query |

Example session:

```sh
curl -s http://esp32.local/api/status
curl -s -X POST http://esp32.local/api/power -d '{"on":true}'
curl -s -X POST http://esp32.local/api/brightness -d '{"percent":40}'
curl -s -X POST http://esp32.local/api/color -d '{"hue":200,"saturation":80}'
curl -s -X POST http://esp32.local/api/white_temperature -d '{"mireds":370}'
```

## Behaviour notes

* The firmware re-authenticates on **every** reconnect (session keys die with
  the GATT link) using exponential backoff: 1 s → 2 s → … → 30 s max. After
  authentication it requests MTU 64, sends the best-effort clock sync
  (opcode `0x30`, only valid once NTP has synced) and a status query.
* A status query doubles as keep-alive every `STATUS_POLL_MS` (60 s); there is
  no dedicated heartbeat frame.
* After each command the lamp pushes a status notification; the firmware also
  sends an explicit status query >=120 ms later so `/api/status` converges even
  if the push is lost. The state store applies optimistic values when a command
  is queued and corrects them on the next status report.
* If the lamp answers `0x0E` (credentials rejected) the firmware logs loudly and
  retries at the slow cadence — check `MESH_NAME`/`MESH_PASSWORD` in
  `include/config.h`.
* The first ~20 s after boot may show `WiFi not connected yet` if DHCP is slow;
  WiFi auto-reconnects in the background.

## WiFi + BLE coexistence (important)

Two arduino-esp32 core behaviours must be respected — both caused real boot
crashes during development:

1. **BT controller memory**: cores >= 3.x free the BT controller memory during
   `initArduino()` unless a BLE library claims it (`bleInUse()` on core 4.x,
   `btInUse()` on older cores). NimBLE-Arduino predates the 4.x hook, so
   `firmware.ino` defines a strong `bleInUse()` override. Without it,
   `esp_bt_controller_init()` fails with `ESP_ERR_INVALID_STATE` (259) and the
   NPL port asserts → reboot loop.
2. **Init order & modem sleep**: `setup()` starts BLE before WiFi, and
   `WiFi.setSleep(false)` must **not** be used. With software coexistence the
   WiFi modem sleep has to stay enabled (default `WIFI_PS_MIN_MODEM`);
   disabling it before NimBLE init also makes
   `esp_bt_controller_init()` fail — see h2zero/NimBLE-Arduino#437.

Because BLE comes up before WiFi/NTP, the lamp clock sync is deferred until
NTP has a valid time (retried in the service loop, sent once per session).

## Host-side tests

`test/` contains a small harness that exercises the frame builders on the host
(AES checked against the NIST SP 800-38A vectors) — see `test/README.md`.
