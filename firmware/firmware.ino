// ============================================================================
//  AwoX / EGLO Connect-Z lamp controller — ESP32 firmware.
//
//  firmware/firmware.ino — main sketch: WiFi bring-up, HTTP server loop and
//  the BLE worker task (awox_client). Protocol details: docs/protocol.md,
//  build & flash instructions: firmware/README.md.
//
//  Configuration lives in include/config.h.
// ============================================================================

#include <Arduino.h>
#include <WiFi.h>

#include "include/config.h"
#include "src/awox_client.h"
#include "src/awox_state.h"
#include "src/http_server.h"

// ---------------------------------------------------------------------------
// arduino-esp32 core >= 3.x frees the BT controller memory during initArduino()
// unless a BLE library claims it (core 4.x: `bleInUse()`, older cores:
// `btInUse()`). NimBLE-Arduino predates the 4.x hook, so without this override
// esp_bt_controller_init() fails with ESP_ERR_INVALID_STATE (259) and the NPL
// port asserts — see docs/firmware-review.md and the crash log it fixed.
// An extra strong symbol for a hook that does not exist is harmless.
// ---------------------------------------------------------------------------
extern "C" bool bleInUse(void) { return true; }
#if defined(ESP_ARDUINO_VERSION) && ESP_ARDUINO_VERSION < ESP_ARDUINO_VERSION_VAL(4, 0, 0)
extern "C" bool btInUse(void) { return true; }
#endif

// ---------------------------------------------------------------------------
// WiFi station mode with auto-reconnect. 2.4 GHz only (ESP32 limitation).
//
// NOTE: do NOT call WiFi.setSleep(false) in this sketch. With software
// coexistence (WiFi + BLE on the classic ESP32) the WiFi modem sleep must
// stay enabled; disabling it before NimBLE init makes esp_bt_controller_init
// fail (err 259 / coex assert) — h2zero/NimBLE-Arduino#437. The default
// WIFI_PS_MIN_MODEM is required and costs only a little latency.
// ---------------------------------------------------------------------------
static void wifi_begin() {
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  unsigned long start = millis();
  log_i("Connecting to WiFi '%s'", WIFI_SSID);
  while (WiFi.status() != WL_CONNECTED && millis() - start < 20000) {
    delay(250);
    Serial.print('.');
  }
  Serial.println();
  if (WiFi.status() == WL_CONNECTED) {
    log_i("WiFi connected, IP: %s", WiFi.localIP().toString().c_str());
  } else {
    log_w("WiFi not connected yet; will keep retrying in background");
  }

  // NTP so the best-effort clock sync after BLE auth has a valid time.
  // Offset 0 on purpose: time() must return UTC — TZ_OFFSET_SEC is passed to
  // the lamp in the 0x30 time-sync frame only (§7.1), which applies it itself.
  // Passing it here too would double-apply it and shift the lamp's schedules.
  configTime(0, 0, NTP_SERVER);
}

void setup() {
  Serial.begin(115200);
  delay(200);
  log_i("AwoX Connect-Z controller starting");

  // BLE must be initialised BEFORE WiFi: with software coexistence on the
  // classic ESP32, esp_bt_controller_init() fails when the WiFi stack is
  // already up with modem sleep disabled (see note in wifi_begin() and
  // h2zero/NimBLE-Arduino#437). The BLE worker connects to the lamp on its
  // own; the time sync is deferred until NTP has a valid clock.
  g_awox_client.begin();

  wifi_begin();

  // REST API (loop() below services it).
  http_server_begin();
}

void loop() {
  http_server_loop();
  // Small delay to feed the WiFi stack; the BLE worker runs on core 0.
  delay(2);
}
