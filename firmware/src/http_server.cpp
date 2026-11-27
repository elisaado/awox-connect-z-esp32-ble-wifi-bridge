// ============================================================================
//  http_server — implementation.
//
//  Uses the synchronous WebServer shipped with the arduino-esp32 core (no
//  extra dependency). JSON is built with snprintf and parsed with a tiny
//  key extractor — the request bodies are single-object, flat and small, so a
//  full JSON parser dependency is not warranted.
// ============================================================================

#include "http_server.h"

#include <Arduino.h>
#include <WebServer.h>
#include <WiFi.h>

#include <ctype.h>
#include <stdlib.h>

#include "../include/config.h"
#include "awox_client.h"
#include "awox_protocol.h"
#include "awox_state.h"

namespace {

WebServer server(HTTP_PORT);

// ---------------------------------------------------------------------------
// Tiny JSON helpers (flat single-object bodies only)
// ---------------------------------------------------------------------------

// Find the value following `"key":` in a flat JSON body.
String jsonValue(const String& body, const char* key) {
  String needle = String("\"") + key + "\"";
  int k = body.indexOf(needle);
  if (k < 0) return "";
  int colon = body.indexOf(':', k + needle.length());
  if (colon < 0) return "";
  int i = colon + 1;
  while (i < static_cast<int>(body.length()) && isspace(body[i])) ++i;
  int j = i;
  while (j < static_cast<int>(body.length()) &&
         (isalnum(body[j]) || body[j] == '-' || body[j] == '+' || body[j] == '.')) {
    ++j;
  }
  return body.substring(i, j);
}

bool jsonNumber(const String& body, const char* key, double& out) {
  String v = jsonValue(body, key);
  if (v.length() == 0) return false;
  char* end = nullptr;
  double val = strtod(v.c_str(), &end);
  if (end == v.c_str()) return false;
  out = val;
  return true;
}

bool jsonBool(const String& body, const char* key, bool& out) {
  String v = jsonValue(body, key);
  v.toLowerCase();
  if (v == "true") {
    out = true;
    return true;
  }
  if (v == "false") {
    out = false;
    return true;
  }
  return false;
}

void sendJson(int code, const String& json) {
  server.send(code, "application/json", json);
}

void sendError(int code, const char* message) {
  String s = "{\"error\":\"";
  s += message;
  s += "\"}";
  sendJson(code, s);
}

// ---------------------------------------------------------------------------
// Route handlers
// ---------------------------------------------------------------------------

void handleStatus() {
  LampState st = g_lamp_state.get();

  const char* mode = "unknown";
  switch (st.mode) {
    case LampMode::White:   mode = "white"; break;
    case LampMode::Colour:  mode = "colour"; break;
    case LampMode::Sequence: mode = "sequence"; break;
    case LampMode::Candle:  mode = "candle"; break;
    case LampMode::Unknown: break;
  }

  char buf[512];
  snprintf(buf, sizeof(buf),
           "{\"connected\":%s,\"authenticated\":%s,\"on\":%s,"
           "\"brightness\":%d,\"color_hue\":%d,\"color_saturation\":%d,"
           "\"white_temperature\":%d,\"mode\":\"%s\","
           "\"mesh_address\":\"0x%04X\",\"last_update_ms\":%lu,"
           "\"uptime_ms\":%lu,\"wifi_rssi\":%d,\"ip\":\"%s\"}",
           st.connected ? "true" : "false",
           st.authenticated ? "true" : "false",
           st.on ? "true" : "false", st.brightness, st.color_hue,
           st.color_saturation, st.white_temperature, mode,
           g_awox_client.meshAddress(),
           st.last_update_ms, millis(), WiFi.RSSI(),
           WiFi.localIP().toString().c_str());
  sendJson(200, buf);
}

void handlePower() {
  bool on = false;
  if (!jsonBool(server.arg("plain"), "on", on)) {
    sendError(400, "expected {\"on\": true|false}");
    return;
  }
  LampCommand cmd{CmdType::Power, on ? 1 : 0, 0};
  g_lamp_state.set_power(on);
  sendJson(200, g_awox_client.enqueue(cmd)
                    ? "{\"ok\":true}"
                    : "{\"ok\":false,\"error\":\"queue full\"}");
}

void handleBrightness() {
  double pct;
  const String& body = server.arg("plain");
  if (!jsonNumber(body, "percent", pct) || pct < 0 || pct > 100) {
    sendError(400, "expected {\"percent\": 0-100}");
    return;
  }
  LampCommand cmd{CmdType::Brightness, static_cast<int>(pct), 0};
  g_lamp_state.set_brightness(static_cast<int>(pct));
  sendJson(200, g_awox_client.enqueue(cmd)
                    ? "{\"ok\":true}"
                    : "{\"ok\":false,\"error\":\"queue full\"}");
}

void handleColor() {
  double hue, sat;
  const String& body = server.arg("plain");
  if (!jsonNumber(body, "hue", hue) || hue < 0 || hue > 360) {
    sendError(400, "expected {\"hue\": 0-360, \"saturation\": 0-100}");
    return;
  }
  if (!jsonNumber(body, "saturation", sat) || sat < 0 || sat > 100) {
    sendError(400, "expected {\"hue\": 0-360, \"saturation\": 0-100}");
    return;
  }
  LampCommand cmd{CmdType::Colour, static_cast<int>(hue),
                  static_cast<int>(sat)};
  g_lamp_state.set_color(static_cast<int>(hue), static_cast<int>(sat));
  g_lamp_state.set_mode(LampMode::Colour);
  sendJson(200, g_awox_client.enqueue(cmd)
                    ? "{\"ok\":true}"
                    : "{\"ok\":false,\"error\":\"queue full\"}");
}

void handleWhiteTemperature() {
  double mireds;
  const String& body = server.arg("plain");
  if (jsonNumber(body, "mireds", mireds)) {
    if (mireds < 153 || mireds > 454) {
      sendError(400, "mireds out of range (153-454)");
      return;
    }
  } else if (jsonNumber(body, "percent", mireds)) {
    if (mireds < 0 || mireds > 100) {
      sendError(400, "percent out of range (0-100)");
      return;
    }
    mireds = awox::mireds_from_percent(static_cast<int>(mireds));
  } else {
    sendError(400, "expected {\"mireds\": 153-454} or {\"percent\": 0-100}");
    return;
  }
  LampCommand cmd{CmdType::WhiteTemp, static_cast<int>(mireds), 0};
  g_lamp_state.set_mireds(static_cast<int>(mireds));
  g_lamp_state.set_mode(LampMode::White);
  sendJson(200, g_awox_client.enqueue(cmd)
                    ? "{\"ok\":true}"
                    : "{\"ok\":false,\"error\":\"queue full\"}");
}

void handleCandle() {
  double level;
  const String& body = server.arg("plain");
  if (!jsonNumber(body, "level", level) || level < 0 || level > 100) {
    sendError(400, "expected {\"level\": 0-100}");
    return;
  }
  LampCommand cmd{CmdType::Candle, static_cast<int>(level), 0};
  g_lamp_state.set_mode(LampMode::Candle);
  sendJson(200, g_awox_client.enqueue(cmd)
                    ? "{\"ok\":true}"
                    : "{\"ok\":false,\"error\":\"queue full\"}");
}

void handleRefresh() {
  LampCommand cmd{CmdType::Refresh, 0, 0};
  sendJson(200, g_awox_client.enqueue(cmd)
                    ? "{\"ok\":true}"
                    : "{\"ok\":false,\"error\":\"queue full\"}");
}

void handleNotFound() {
  sendError(404, "not found");
}

}  // namespace

void http_server_begin() {
  server.on("/api/status", HTTP_GET, handleStatus);
  server.on("/api/power", HTTP_POST, handlePower);
  server.on("/api/brightness", HTTP_POST, handleBrightness);
  server.on("/api/color", HTTP_POST, handleColor);
  server.on("/api/white_temperature", HTTP_POST, handleWhiteTemperature);
  server.on("/api/candle", HTTP_POST, handleCandle);
  server.on("/api/refresh", HTTP_POST, handleRefresh);
  server.onNotFound(handleNotFound);
  server.begin();
  log_i("HTTP server on port %d", HTTP_PORT);
}

void http_server_loop() {
  server.handleClient();
}
