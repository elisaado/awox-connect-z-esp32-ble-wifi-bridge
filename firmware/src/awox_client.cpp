// ============================================================================
//  awox_client — implementation.
//
//  Frame shapes, the auth handshake and the timing rules follow
//  docs/protocol.md (§5 connection sequence, §6 frame formats, §7 commands,
//  §8 status decoding). Key protocol facts baked in here:
//
//    * service  00010203-0405-0607-0809-0a0b0c0d1910
//    * notify   …1911   (status, subscribe)
//    * write    …1912   (commands, write-with-response)
//    * pairing  …1914   (auth: write 0x0C packet, expect 0x0D / 0x0E)
//    * MTU 64 requested after auth (best effort; frames fit MTU 23 anyway)
//    * >=120 ms between writes; session keys die with the link, so
//      re-authenticate on every reconnect.
// ============================================================================

#include "awox_client.h"

#include <Arduino.h>
#include <NimBLEDevice.h>
#include <esp_system.h>
#include <time.h>

#include "../include/config.h"
#include "awox_protocol.h"

namespace {

const char* kServiceUuid = "00010203-0405-0607-0809-0a0b0c0d1910";
const char* kNotifyUuid = "00010203-0405-0607-0809-0a0b0c0d1911";
const char* kWriteUuid = "00010203-0405-0607-0809-0a0b0c0d1912";
const char* kPairUuid = "00010203-0405-0607-0809-0a0b0c0d1914";

// Zigbee clusters tunneled over the mesh (docs/protocol.md §7).
constexpr uint16_t kClusterOnOff = 0x0006;
constexpr uint16_t kClusterLevel = 0x0008;
constexpr uint16_t kClusterColour = 0x0300;

// AwoX epoch: 2000-01-01T00:00:00Z in Unix seconds.
constexpr uint32_t kEpoch2000 = 946684800u;

void fill_random(uint8_t* buf, size_t n) {
  for (size_t i = 0; i < n; ++i) {
    buf[i] = static_cast<uint8_t>(esp_random() & 0xFF);
  }
}

// NimBLE pushes client events from its host task; the shim just forwards the
// disconnect event into the singleton (never touch GATT ops from here).
class ClientCallbacks : public NimBLEClientCallbacks {
 public:
  explicit ClientCallbacks(AwoxClient* owner) : owner_(owner) {}

  void onDisconnect(NimBLEClient* client, int reason) override {
    owner_->clientDisconnectHandler(client, reason);
  }

 private:
  AwoxClient* owner_;
};

}  // namespace

AwoxClient* AwoxClient::s_instance = nullptr;

AwoxClient g_awox_client;

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

void AwoxClient::begin() {
  s_instance = this;

  g_lamp_state.begin();

  mesh_address_ = MESH_ADDRESS;

  NimBLEDevice::init("awox-esp32-ctrl");
  // The app requests MTU 64 after auth; frames fit MTU 23 but bigger is
  // friendlier for the time_with_timezone frame. Best effort.
  NimBLEDevice::setMTU(64);

  queue_mutex_ = xSemaphoreCreateMutex();
  auth_sem_ = xSemaphoreCreateBinary();

  g_lamp_state.set_connected(false, false);

  xTaskCreatePinnedToCore(
      [](void* arg) {
        static_cast<AwoxClient*>(arg)->run();
      },
      "awox_ble", 6144, this, 5, nullptr, 0 /* BLE core; loop/WiFi on core 1 */);
}

bool AwoxClient::enqueue(const LampCommand& cmd) {
  if (!queue_mutex_) return false;
  bool ok = false;
  if (xSemaphoreTake(static_cast<SemaphoreHandle_t>(queue_mutex_), pdMS_TO_TICKS(100)) == pdTRUE) {
    if (command_queue_.size() < 16) {
      command_queue_.push_back(cmd);
      ok = true;
    }
    xSemaphoreGive(static_cast<SemaphoreHandle_t>(queue_mutex_));
  }
  return ok;
}

// ---------------------------------------------------------------------------
// Worker task
// ---------------------------------------------------------------------------

void AwoxClient::run() {
  unsigned long backoff_ms = 1000;

  for (;;) {
    if (!connectAndAuthenticate()) {
      g_lamp_state.set_connected(false, false);
      if (auth_failed_) {
        // Credentials rejected (0x0E): the app resets to the default password
        // here; we log loudly and retry slowly instead of hammering the lamp.
        log_e("Auth rejected by lamp; check MESH_NAME/MESH_PASSWORD. Slow retry.");
        backoff_ms = MAX_BACKOFF_MS;
        auth_failed_ = false;
      }
      log_i("Reconnecting in %lu ms", backoff_ms);
      vTaskDelay(pdMS_TO_TICKS(backoff_ms));
      backoff_ms = backoff_ms < MAX_BACKOFF_MS ? backoff_ms * 2 : MAX_BACKOFF_MS;
      continue;
    }

    backoff_ms = 1000;  // success — reset the reconnect backoff
    log_i("Session established");

    // Service loop: pump commands, keep alive, detect disconnect.
    while (connected_ && client_ && client_->isConnected()) {
      pumpQueue();

      // Lamp clock sync once NTP has a valid time (harmless after the first
      // success; the flag is reset on every reconnect).
      tryTimeSync();

      // Follow-up status query scheduled by pumpQueue() (>=120 ms after the
      // command write; sendFrame() enforces the exact gap, docs/protocol.md
      // §5). Keeps /api/status converging even if the lamp's push is lost.
      if (pending_status_query_at_ms_ != 0 &&
          static_cast<long>(millis() - pending_status_query_at_ms_) >= 0) {
        pending_status_query_at_ms_ = 0;
        sendStatusQuery();
        last_poll_ms_ = millis();
      }

      unsigned long now = millis();
      if (now - last_poll_ms_ > STATUS_POLL_MS) {
        sendStatusQuery();  // doubles as keep-alive (no dedicated heartbeat)
        last_poll_ms_ = now;
      }
      vTaskDelay(pdMS_TO_TICKS(10));
    }

    log_w("BLE link lost; will re-authenticate");
    connected_ = false;
    auth_ok_ = false;
    g_lamp_state.set_connected(false, false);
  }
}

bool AwoxClient::connectAndAuthenticate() {
  NimBLEAddress addr(LAMP_MAC, 0 /* BLE_ADDR_PUBLIC */);

  if (mesh_address_ == 0) {
    // Unknown mesh address: the lamp advertises it (docs/protocol.md §9).
    // Scan briefly and parse it before connecting; commands are addressed to
    // it, so without it nothing works.
    detectMeshAddress();
  }

  if (!client_) {
    client_ = NimBLEDevice::createClient();
    if (!client_) {
      log_e("Failed to create BLE client");
      return false;
    }
    client_->setClientCallbacks(new ClientCallbacks(this), true /* deleteCallbacks */);
  }

  g_lamp_state.set_connected(false, false);
  log_i("Connecting to %s ...", LAMP_MAC);

  // Blocking connect; deleteAttributes=true so services are re-discovered on
  // every new connection, exchangeMTU=true requests MTU 64.
  if (!client_->connect(addr, true, false, true)) {
    log_w("Connect failed");
    NimBLEDevice::deleteClient(client_);
    client_ = nullptr;
    return false;
  }
  connected_ = true;

  NimBLERemoteService* svc = client_->getService(kServiceUuid);
  if (!svc) {
    log_e("Mesh service %s not found", kServiceUuid);
    client_->disconnect();
    return false;
  }
  ch_notify_ = svc->getCharacteristic(kNotifyUuid);
  ch_write_ = svc->getCharacteristic(kWriteUuid);
  ch_pair_ = svc->getCharacteristic(kPairUuid);
  if (!ch_notify_ || !ch_write_ || !ch_pair_) {
    log_e("Missing mesh characteristics (1911/1912/1914)");
    client_->disconnect();
    return false;
  }

  // Subscribe to notifications on BOTH 1911 (status) and 1914 (auth reply).
  if (!ch_notify_->subscribe(true, &AwoxClient::notifyCallback, true)) {
    log_e("Subscribe to 1911 failed");
    client_->disconnect();
    return false;
  }
  if (!ch_pair_->subscribe(true, &AwoxClient::notifyCallback, true)) {
    // Without 1914 notifications the auth response is never seen and every
    // attempt would time out — bail out with the root cause instead.
    log_e("Subscribe to 1914 failed");
    client_->disconnect();
    return false;
  }

  // --- authentication ------------------------------------------------------
  fill_random(session_random_, sizeof(session_random_));
  uint8_t packet[17];
  awox::build_auth_packet(session_random_, MESH_NAME, MESH_PASSWORD, packet);

  auth_ok_ = false;
  auth_failed_ = false;
  time_synced_ = false;
  xSemaphoreTake(static_cast<SemaphoreHandle_t>(auth_sem_), 0);  // drain

  log_i("Authenticating (mesh '%s') ...", MESH_NAME);
  if (!ch_pair_->writeValue(packet, sizeof(packet), true)) {
    log_e("Auth write to 1914 failed");
    client_->disconnect();
    return false;
  }
  // The auth write is a write too — stamp it so the post-auth time sync and
  // status query wait out the §5 gap via sendFrame()/waitForWriteGap().
  last_write_ms_ = millis();

  // The lamp answers with 0x0D | response_random (ok) or 0x0E (rejected).
  // Connect-Z firmwares expose …1914 WITHOUT a CCCD, so the response arrives
  // as a READ RESULT, not a notification — the app writes the auth packet and
  // immediately queues a read of …1914 (g9.j.q() + onCharacteristicRead()).
  // Poll-read here; a notification is still handled by notifyCallback() as a
  // fallback for firmwares that do send one.
  unsigned long deadline = millis() + 8000;
  while (!auth_ok_ && !auth_failed_ && static_cast<long>(millis() - deadline) < 0) {
    NimBLEAttValue v = ch_pair_->readValue();
    if (v.size() > 0) {
      handleAuthResponse(reinterpret_cast<const uint8_t*>(v.data()), v.size());
    }
    if (!auth_ok_ && !auth_failed_) {
      vTaskDelay(pdMS_TO_TICKS(100));
    }
  }
  if (!auth_ok_ && !auth_failed_) {
    log_e("Auth timeout (no response to the auth read) — is the lamp a Connect-Z model?");
    client_->disconnect();
    return false;
  }
  if (!auth_ok_) {
    // 0x0E — teardown; run() applies the slow-retry cadence.
    client_->disconnect();
    return false;
  }

  // session_key_ was derived inside handleAuthResponse() (before auth_ok_ was
  // set), so status notifications can never be decrypted with a stale key.
  log_i("Authenticated (mesh address 0x%04X)", mesh_address_);

  g_lamp_state.set_connected(true, true);

  // Best-effort clock sync (needed only for schedules; retried from the
  // service loop until NTP has a valid clock, since BLE now comes up before
  // WiFi), then a status query so /api/status is populated immediately. Both
  // are writes: sendFrame() blocks until the >=120 ms gap since the auth
  // write has elapsed (§5).
  tryTimeSync();
  sendStatusQuery();
  last_poll_ms_ = millis();
  return true;
}

void AwoxClient::tryTimeSync() {
  if (time_synced_) return;
  // sendTimeSync() itself skips while NTP has no valid clock.
  time_t now = time(nullptr);
  if (now < 1600000000) return;
  sendTimeSync();
  time_synced_ = true;
}

void AwoxClient::detectMeshAddress() {
  NimBLEScan* scan = NimBLEDevice::getScan();
  if (scan == nullptr) {
    log_e("Mesh address auto-detect: no scanner");
    return;
  }
  scan->setActiveScan(false);
  scan->setDuplicateFilter(false);
  if (!scan->start(3000, false, true)) {  // blocking in NimBLE 2.x
    log_e("Mesh address auto-detect: scan failed");
    return;
  }
  NimBLEScanResults results = scan->getResults();
  const NimBLEAdvertisedDevice* dev =
      results.getDevice(NimBLEAddress(LAMP_MAC, 0 /* BLE_ADDR_PUBLIC */));
  if (dev == nullptr) {
    log_e("Mesh address auto-detect: lamp %s not seen advertising in 3s", LAMP_MAC);
    return;
  }
  std::string mfg = dev->getManufacturerData(0);
  {
    // Hex log so a wrong auto-pick can be debugged against the raw bytes.
    char hex[3 * 32 + 1] = {0};
    size_t n = mfg.size() < 32 ? mfg.size() : 32;
    for (size_t i = 0; i < n; ++i) {
      snprintf(hex + 3 * i, sizeof(hex) - 3 * i, "%02X ",
               static_cast<unsigned char>(mfg[i]));
    }
    log_i("Advertisement from %s: %u bytes mfg data: %s", LAMP_MAC,
          static_cast<unsigned>(mfg.size()), hex);
  }
  uint16_t detected = 0;
  if (awox::detect_mesh_address(reinterpret_cast<const uint8_t*>(mfg.data()),
                                mfg.size(), detected)) {
    mesh_address_ = detected;
    log_i("Auto-detected mesh address 0x%04X", detected);
  } else {
    log_e("Mesh address auto-detect failed — set MESH_ADDRESS in include/config.h");
  }
}

void AwoxClient::handleAuthResponse(const uint8_t* data, size_t len) {
  if (len >= 9 && data[0] == awox::AUTH_OK) {
    memcpy(response_random_, data + 1, 8);
    awox::compute_session_key(MESH_NAME, MESH_PASSWORD, session_random_,
                              response_random_, session_key_);
    auth_ok_ = true;
  } else if (len >= 1 && data[0] == awox::AUTH_REJECTED) {
    log_e("Auth rejected (0x0E) — check MESH_NAME/MESH_PASSWORD");
    auth_ok_ = false;
    auth_failed_ = true;
  }
}

void AwoxClient::pumpQueue() {
  LampCommand cmd;
  bool have = false;
  if (xSemaphoreTake(static_cast<SemaphoreHandle_t>(queue_mutex_), pdMS_TO_TICKS(20)) == pdTRUE) {
    if (!command_queue_.empty() && millis() - last_write_ms_ >= MIN_WRITE_GAP_MS) {
      cmd = command_queue_.front();
      command_queue_.erase(command_queue_.begin());
      have = true;
    }
    xSemaphoreGive(static_cast<SemaphoreHandle_t>(queue_mutex_));
  }
  if (!have) return;

  sendCommand(cmd);

  // After a command the lamp pushes a status notification; we also ask for one
  // explicitly so /api/status converges even if the push is lost. The query is
  // a write too, so schedule it >=120 ms out — sendFrame() enforces the exact
  // gap when it fires (docs/protocol.md §5).
  if (cmd.type != CmdType::Refresh) {
    pending_status_query_at_ms_ = millis() + MIN_WRITE_GAP_MS;
  }
}

void AwoxClient::sendCommand(const LampCommand& cmd) {
  if (!connected_ || !auth_ok_) {
    log_w("Command skipped, not connected");
    return;
  }
  std::vector<uint8_t> frame;
  switch (cmd.type) {
    case CmdType::Power: {
      // Cluster 0x0006, payload [0x01] on / [0x00] off.
      const uint8_t on = cmd.p1 ? 0x01 : 0x00;
      frame = awox::build_control_frame(mesh_address_, kClusterOnOff, &on, 1,
                                        session_key_);
      g_lamp_state.set_power(cmd.p1 != 0);
      break;
    }
    case CmdType::Brightness: {
      // Cluster 0x0008, [0x04][value 2-254][0x02][0x00][0x00][0x00][0x00]
      const uint8_t v = awox::brightness_to_native(cmd.p1);
      const uint8_t payload[] = {0x04, v, 0x02, 0x00, 0x00, 0x00, 0x00};
      frame = awox::build_control_frame(mesh_address_, kClusterLevel, payload,
                                        sizeof(payload), session_key_);
      g_lamp_state.set_brightness(cmd.p1);
      break;
    }
    case CmdType::Colour: {
      // Cluster 0x0300, [0x06][hue 0-254][sat 0-254][0x02][0x00]
      const uint8_t hue = awox::hue_deg_to_native(cmd.p1);
      const uint8_t sat = awox::saturation_to_native(cmd.p2);
      const uint8_t payload[] = {0x06, hue, sat, 0x02, 0x00};
      frame = awox::build_control_frame(mesh_address_, kClusterColour, payload,
                                        sizeof(payload), session_key_);
      g_lamp_state.set_color(cmd.p1, cmd.p2);
      g_lamp_state.set_mode(LampMode::Colour);
      break;
    }
    case CmdType::WhiteTemp: {
      // Cluster 0x0300, [0x0A][mired_lo][mired_hi][0x02][0x00]
      const uint16_t m = static_cast<uint16_t>(cmd.p1);
      const uint8_t payload[] = {0x0A, static_cast<uint8_t>(m & 0xFF),
                                 static_cast<uint8_t>(m >> 8), 0x02, 0x00};
      frame = awox::build_control_frame(mesh_address_, kClusterColour, payload,
                                        sizeof(payload), session_key_);
      g_lamp_state.set_mireds(cmd.p1);
      g_lamp_state.set_mode(LampMode::White);
      break;
    }
    case CmdType::Candle: {
      // Cluster 0x0008, [0x10][level 2-254][0x01]
      const uint8_t v = awox::brightness_to_native(cmd.p1);
      const uint8_t payload[] = {0x10, v, 0x01};
      frame = awox::build_control_frame(mesh_address_, kClusterLevel, payload,
                                        sizeof(payload), session_key_);
      g_lamp_state.set_mode(LampMode::Candle);
      break;
    }
    case CmdType::Refresh:
      sendStatusQuery();
      return;
  }
  if (!frame.empty()) {
    sendFrame(frame, "command");
  }
}

void AwoxClient::sendStatusQuery() {
  if (!connected_ || !auth_ok_) return;
  // Query frame, opcode 0x0A, payload = mesh address LE.
  sendFrame(awox::build_status_query(mesh_address_, session_key_), "status query");
}

void AwoxClient::sendTimeSync() {
  // Query opcode 0x30: u32 seconds since 2000-01-01 UTC + i32 UTC offset.
  // configTime() is called with offset 0 (firmware.ino), so time() already
  // returns true UTC; the lamp applies TZ_OFFSET_SEC itself (§7.1) — never
  // send local time here or the offset would be applied twice.
  time_t now = time(nullptr);
  if (now < 1600000000) {  // NTP not synced yet — skip silently
    return;
  }
  uint32_t seconds = static_cast<uint32_t>(now) - kEpoch2000;
  sendFrame(awox::build_time_query(seconds, TZ_OFFSET_SEC, session_key_),
            "time sync");
}

void AwoxClient::waitForWriteGap() {
  // §5: >=120 ms between two writes — the lamp silently drops writes that
  // arrive faster. Block the worker task until the gap since the last write
  // (of ANY kind: commands, queries, auth) has elapsed.
  while (millis() - last_write_ms_ < MIN_WRITE_GAP_MS) {
    vTaskDelay(pdMS_TO_TICKS(5));
  }
}

void AwoxClient::sendFrame(const std::vector<uint8_t>& frame, const char* label) {
  if (!ch_write_) return;
  // Enforce the §5 write spacing centrally: wait out the gap, then stamp it
  // after the write so every writer (auth, time sync, queries, commands) is
  // spaced >=120 ms apart.
  waitForWriteGap();
  // write-with-response per protocol.
  bool ok = ch_write_->writeValue(frame.data(), frame.size(), true);
  last_write_ms_ = millis();
  log_i("write %s (%u bytes): %s", label, static_cast<unsigned>(frame.size()),
        ok ? "ok" : "FAIL");
}

void AwoxClient::handleStatusBlock(const std::vector<uint8_t>& block) {
  // The decrypted block starts with the sender's mesh address (docs/protocol.md
  // §8). When we don't know our address yet (auto-detect off or failed), the
  // status notification is the authoritative source — adopt it, then re-issue
  // a properly addressed status query.
  if (block.size() >= 2 && mesh_address_ == 0) {
    uint16_t learned = static_cast<uint16_t>(block[0] | (block[1] << 8));
    mesh_address_ = learned;
    log_i("Learned mesh address 0x%04X from status notification", learned);
    pending_status_query_at_ms_ = millis() + MIN_WRITE_GAP_MS;
  }

  awox::StateBlock sb;
  if (!awox::parse_state_block(block, mesh_address_, sb)) {
    if (block.size() >= 2) {
      log_i("Status block for other address 0x%04X ignored (ours 0x%04X)",
            block[0] | (block[1] << 8), mesh_address_);
    }
    return;
  }
  // flags: bit0 = on/off, bit1 = colour mode, bit2 = sequence, bit4 = candle.
  bool on = (sb.flags & 0x01) != 0;
  bool colour = (sb.flags & 0x02) != 0;
  bool sequence = (sb.flags & 0x04) != 0;
  bool candle = (sb.flags & 0x10) != 0;
  (void)sequence;
  LampMode mode = colour ? LampMode::Colour
                         : candle ? LampMode::Candle
                                  : sequence ? LampMode::Sequence : LampMode::White;

  g_lamp_state.apply_state_block(
      on, awox::native_to_brightness(sb.brightness),
      awox::native_to_hue_deg(sb.hue), awox::native_to_saturation(sb.saturation),
      sb.mireds, mode);

  log_i("Status: on=%d bri=%d%% hue=%d deg sat=%d%% mireds=%u mode=%d", on ? 1 : 0,
        awox::native_to_brightness(sb.brightness), awox::native_to_hue_deg(sb.hue),
        awox::native_to_saturation(sb.saturation), sb.mireds,
        static_cast<int>(mode));
}

// ---------------------------------------------------------------------------
// NimBLE callbacks (run in the NimBLE host task — keep them short)
// ---------------------------------------------------------------------------

void AwoxClient::notifyCallback(NimBLERemoteCharacteristic* ch, uint8_t* data,
                                size_t len, bool /*isNotify*/) {
  AwoxClient* self = s_instance;
  if (!self) return;

  const NimBLEUUID pairUuid(kPairUuid);
  if (ch->getUUID() == pairUuid) {
    // Fallback path: some firmwares notify 0x0D/0x0E on …1914 (most deliver
    // the response as a read result — see connectAndAuthenticate()).
    self->handleAuthResponse(data, len);
    return;
  }

  // 1911 status notifications — only meaningful once authenticated.
  if (!self->auth_ok_) return;
  std::vector<uint8_t> block;
  if (awox::decrypt_status_notification(data, len, self->session_key_, block)) {
    self->handleStatusBlock(block);
  }
}

void AwoxClient::clientDisconnectHandler(NimBLEClient* /*client*/, int /*reason*/) {
  AwoxClient* self = s_instance;
  if (self) {
    self->connected_ = false;
    self->auth_ok_ = false;
  }
}
