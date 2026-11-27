#pragma once
// ============================================================================
//  awox_state — thread-safe store for the lamp's known state.
//
//  Written by the BLE task (status notifications) and read by the HTTP server
//  task; all access goes through a FreeRTOS mutex.
// ============================================================================

#include <cstdint>

// Which "mode" the lamp reports (derived from the flags byte of the state
// block: bit1 = colour, bit2 = sequence, bit4 = candle).
enum class LampMode { Unknown, White, Colour, Sequence, Candle };

struct LampState {
  // Connection
  bool connected = false;
  bool authenticated = false;

  // Lamp state (as reported by status notifications)
  bool on = false;
  int brightness = 0;         // percent 0-100
  int color_hue = 0;          // degrees 0-360
  int color_saturation = 0;   // percent 0-100
  int white_temperature = 285;  // mireds 153-454
  LampMode mode = LampMode::Unknown;

  // Bookkeeping
  unsigned long last_update_ms = 0;  // millis() of last status notification
  unsigned long connect_attempts = 0;
};

class StateStore {
 public:
  void begin();

  // Full-snapshot accessors (mutex protected).
  LampState get() const;
  void set_connected(bool connected, bool authenticated);
  void apply_state_block(bool on, int brightness_pct, int hue_deg,
                         int saturation_pct, int mireds, LampMode mode);

  // Individual optimistic updates used right after a command is queued so the
  // API reflects intent immediately (the lamp's status push corrects it).
  void set_power(bool on);
  void set_brightness(int percent);
  void set_color(int hue_deg, int saturation_pct);
  void set_mireds(int mireds);
  void set_mode(LampMode mode);

 private:
  mutable void* mutex_ = nullptr;  // SemaphoreHandle_t, kept opaque in header
  LampState state_{};
};

// Global store instance (defined in awox_state.cpp).
extern StateStore g_lamp_state;
