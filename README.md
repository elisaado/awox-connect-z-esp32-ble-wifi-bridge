# Awox Connect-Z BLE WiFi Bridge

## Vibecode disclaimer

Everything in this repository has been produced by a Large Language Model. It was tasked with reverse engineering the protocol to control the Awox Connect-Z lamps, as these lamps do not work using existing projects targeting older Awox models. Afterwards, it was tasked with creating firmware for the ESP32 to be able to control the lamp over WiFi.

The produced firmware went through multiple cycles of debugging and testing by me, reporting the issues back to the model. The result is a fully working firmware for ESP32's that is able to fully control a Connect-Z series lamp.

Now, the following disclaimer from the MIT license applies (this does not mean this repository is MIT licensed!):

```
THE SOFTWARE IS PROVIDED “AS IS”, WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
```

## What is this?

ESP32 firmware + protocol documentation for controlling **AwoX / EGLO Connect-Z** lamps
directly over BLE (no cloud, no vendor app).

* [`docs/protocol.md`](docs/protocol.md) — the reverse-engineered protocol: discovery,
  connection, auth, status, and every command frame (power, brightness, colour, white
  temperature, …).
* [`docs/apk-notes.md`](docs/apk-notes.md) — where each piece lives inside the
  `com.awox.homecontrol` v1.14.11 APK (evidence/provenance).
* [`firmware/`](firmware/) — ESP32 firmware: BLE client for the lamp, keep-alive,
  state tracking and a WiFi REST API.

## Firmware configuration

All credentials are compile-time constants in `firmware/include/config.h`:

* `LAMP_MAC` — lamp Bluetooth address (Connect-Z lamps start with `A4:C1:…`),
* `MESH_NAME` / `MESH_PASSWORD` — the AwoX mesh credentials (defaults to `unpaired`/`1234`
  style values from the app; password default `1234`),
* `MESH_ADDRESS` — the lamp's 16-bit mesh address (visible in the app's device status or
  captured with nRF Connect from the advertisement),
* `WIFI_SSID` / `WIFI_PASSWORD`, plus the HTTP port.

## HTTP API (port 80)

| Method & path | Description |
|---|---|
| `GET /api/status` | full current state as JSON (`on`, `brightness`, `color_hue`, `color_saturation`, `white_temperature`, `mode`, `connection`) |
| `POST /api/power` | `{"on": true}` |
| `POST /api/brightness` | `{"percent": 0-100}` |
| `POST /api/color` | `{"hue": 0-360, "saturation": 0-100}` |
| `POST /api/white_temperature` | `{"mireds": 153-454}` or `{"percent": 0-100}` |
| `POST /api/candle` | `{"level": 0-100}` (optional feature) |
| `POST /api/refresh` | force a status query |

## Development shell

```
nix develop
```

provides jadx, apktool, python3, esptool, etc. (see `flake.nix`).
