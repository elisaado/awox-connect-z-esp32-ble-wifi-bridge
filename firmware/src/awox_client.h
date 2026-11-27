#pragma once
// ============================================================================
//  awox_client — NimBLE-based GATT client for the AwoX/EGLO Connect-Z lamp.
//
//  Runs in its own FreeRTOS task (BLE stack + blocking GATT operations must
//  not run on the same core as the WiFi/HTTP loop). Responsibilities:
//    * connect to the lamp (hardcoded MAC), re-authenticate on every reconnect
//      with exponential backoff (1 s → 30 s max)
//    * keep the link alive with periodic status queries
//    * execute queued commands with the required >=120 ms write spacing
//    * decode status notifications into the global state store
// ============================================================================

#include <cstdint>
#include <vector>

#include "awox_state.h"

enum class CmdType : uint8_t {
  Power = 0,      // p1 = 0/1
  Brightness,     // p1 = percent 0-100
  Colour,         // p1 = hue degrees 0-360, p2 = saturation percent 0-100
  WhiteTemp,      // p1 = mireds 153-454
  Candle,         // p1 = level percent 0-100
  Refresh,        // status query
};

struct LampCommand {
  CmdType type;
  int p1 = 0;
  int p2 = 0;
};

class NimBLEClient;
class NimBLERemoteCharacteristic;

class AwoxClient {
 public:
  // Initialises NimBLE, the state store hook and spawns the worker task.
  void begin();

  // Queue a command; executed as soon as the link allows (>=120 ms spacing).
  bool enqueue(const LampCommand& cmd);

  bool isConnected() const { return connected_; }
  uint16_t meshAddress() const { return mesh_address_; }

  // Called by the NimBLE client-callbacks shim from the host task.
  void clientDisconnectHandler(NimBLEClient* /*client*/, int /*reason*/);

 private:
  void run();
  bool connectAndAuthenticate();
  void detectMeshAddress();
  void handleAuthResponse(const uint8_t* data, size_t len);
  void pumpQueue();
  void sendCommand(const LampCommand& cmd);
  void waitForWriteGap();
  void sendFrame(const std::vector<uint8_t>& frame, const char* label);
  void sendStatusQuery();
  void sendTimeSync();
  void tryTimeSync();
  void handleStatusBlock(const std::vector<uint8_t>& block);

  // ---- NimBLE glue (static callbacks forward to the singleton) -------------
  static void notifyCallback(NimBLERemoteCharacteristic* ch, uint8_t* data,
                             size_t len, bool isNotify);

  static AwoxClient& instance() { return *s_instance; }
  static AwoxClient* s_instance;

  NimBLEClient* client_ = nullptr;
  NimBLERemoteCharacteristic* ch_notify_ = nullptr;  // …1911 notifications
  NimBLERemoteCharacteristic* ch_write_ = nullptr;   // …1912 commands
  NimBLERemoteCharacteristic* ch_pair_ = nullptr;    // …1914 auth
  void* task_ = nullptr;                             // TaskHandle_t
  void* queue_mutex_ = nullptr;                      // protects command_queue_
  void* auth_sem_ = nullptr;                         // auth response handshake

  // 16-bit mesh address; 0 = auto-detect from the advertisement at connect
  // time (see config.h MESH_ADDRESS and docs/protocol.md §9).
  uint16_t mesh_address_ = 0;

  std::vector<LampCommand> command_queue_;

  uint8_t session_key_[16] = {0};
  uint8_t session_random_[8] = {0};
  uint8_t response_random_[8] = {0};

  volatile bool connected_ = false;
  volatile bool auth_ok_ = false;
  volatile bool auth_failed_ = false;
  volatile bool time_synced_ = false;  // lamp clock set this session
  unsigned long last_write_ms_ = 0;
  unsigned long last_poll_ms_ = 0;
  // Timestamp (millis()) when a follow-up status query is due after a command
  // write; 0 = none pending. See pumpQueue() and docs/protocol.md §5.
  volatile unsigned long pending_status_query_at_ms_ = 0;
};

// Global client instance (defined in awox_client.cpp); the HTTP handlers and
// main sketch queue commands into it.
extern AwoxClient g_awox_client;
