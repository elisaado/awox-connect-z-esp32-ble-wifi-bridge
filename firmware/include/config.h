#pragma once
// ============================================================================
//  AwoX / EGLO Connect-Z lamp controller — build-time configuration
//
//  Edit the values below, then rebuild & flash (see firmware/README.md).
//
//  How to find each value:
//
//  * LAMP_MAC       — the lamp's Bluetooth MAC. Open nRF Connect (Android/iOS),
//                     scan, and look for a device whose name starts with
//                     "Awox" / "EGLO" or whose address starts with A4:C1:…
//                     (all Connect-Z lamps use the Telink/AwoX OUI A4:C1:…).
//                     Copy the address exactly, with colons.
//
//  * MESH_NAME      — the Zigbee-over-BLE mesh network name. In the AwoX Home
//                     Control / EGLO app: Settings → (your hub/lamp) → the
//                     mesh is created when you pair your first lamp. If you
//                     never changed it it is usually derived from your account
//                     or simply the default; common default: "awox_mesh".
//                     (Stored by the app in SharedPreferences
//                     `com.awox.core.model.Mesh` — see docs/protocol.md §3.)
//
//  * MESH_PASSWORD  — the mesh network password. Default for new networks:
//                     "1234". Same source as MESH_NAME.
//
//  * MESH_ADDRESS   — the lamp's 16-bit mesh address (per device, NOT derived
//                     from the MAC). Leave 0x0000 to AUTO-DETECT it from the
//                     lamp's BLE advertisement at boot (recommended — check
//                     the serial log for "Auto-detected mesh address").
//                     Two ways to find it manually:
//                       1. nRF Connect: expand the advertisement manufacturer
//                          data (company 0x0160) — the mesh address is a u16
//                          LE near the start of the payload.
//                       2. AwoX app → device → settings/info screen.
//
//  * WIFI_SSID / WIFI_PASSWORD — obvious. 2.4 GHz only (ESP32 limitation).
//
//  * HTTP_PORT      — TCP port of the REST API (default 80).
// ============================================================================

// --- Lamp (BLE) -------------------------------------------------------------
#define LAMP_MAC       "A4:C1:11:22:33:44"  // TODO: your lamp's MAC
#define MESH_NAME      "awox_mesh"          // TODO: your mesh name
#define MESH_PASSWORD  "1234"               // TODO: your mesh password
#define MESH_ADDRESS   0x0000               // 0x0000 = auto-detect from advert

// --- WiFi / HTTP ------------------------------------------------------------
#define WIFI_SSID      "MyNetwork"          // TODO: your WiFi SSID (2.4 GHz)
#define WIFI_PASSWORD  "MyPassword"         // TODO: your WiFi password
#define HTTP_PORT      80

// --- Time sync (best effort, sent after authentication) ---------------------
// The firmware NTP-syncs in UTC, then tells the lamp the clock (needed only
// for schedules, harmless otherwise). TZ_OFFSET_SEC is handed to the lamp as
// its own UTC offset in the 0x30 frame — do not expect local time on the ESP32.
#define NTP_SERVER     "pool.ntp.org"
#define TZ_OFFSET_SEC  0                    // your UTC offset in seconds

// --- Tunables ---------------------------------------------------------------
#define STATUS_POLL_MS  60000   // periodic status refresh / keep-alive
#define MIN_WRITE_GAP_MS 120    // >=120 ms between GATT writes (protocol rule)
#define MAX_BACKOFF_MS  30000   // max reconnect delay
