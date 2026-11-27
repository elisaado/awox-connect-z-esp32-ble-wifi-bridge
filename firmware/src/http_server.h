#pragma once
// ============================================================================
//  http_server — REST API on top of the synchronous ESP32 WebServer.
//
//  Routes (see firmware/README.md for the full contract):
//    GET  /api/status            — full lamp + connection state as JSON
//    POST /api/power             — {"on": true|false}
//    POST /api/brightness        — {"percent": 0-100}
//    POST /api/color             — {"hue": 0-360, "saturation": 0-100}
//    POST /api/white_temperature — {"mireds": 153-454} or {"percent": 0-100}
//    POST /api/candle            — {"level": 0-100}
//    POST /api/refresh           — trigger a status query
//  Malformed bodies / out-of-range values get a 400 with a JSON error object.
// ============================================================================

void http_server_begin();
void http_server_loop();  // call from Arduino loop()
