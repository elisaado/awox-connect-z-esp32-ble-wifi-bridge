// ============================================================================
//  awox_state — implementation.
// ============================================================================

#include "awox_state.h"

#include <Arduino.h>

#include "../include/config.h"

StateStore g_lamp_state;

void StateStore::begin() {
  mutex_ = xSemaphoreCreateMutex();
}

LampState StateStore::get() const {
  LampState out;
  if (mutex_ && xSemaphoreTake(static_cast<SemaphoreHandle_t>(mutex_), pdMS_TO_TICKS(100)) == pdTRUE) {
    out = state_;
    xSemaphoreGive(static_cast<SemaphoreHandle_t>(mutex_));
  }
  return out;
}

void StateStore::set_connected(bool connected, bool authenticated) {
  if (!mutex_) return;
  if (xSemaphoreTake(static_cast<SemaphoreHandle_t>(mutex_), portMAX_DELAY) == pdTRUE) {
    state_.connected = connected;
    state_.authenticated = authenticated;
    xSemaphoreGive(static_cast<SemaphoreHandle_t>(mutex_));
  }
}

void StateStore::apply_state_block(bool on, int brightness_pct, int hue_deg,
                                   int saturation_pct, int mireds, LampMode mode) {
  if (!mutex_) return;
  if (xSemaphoreTake(static_cast<SemaphoreHandle_t>(mutex_), portMAX_DELAY) == pdTRUE) {
    state_.on = on;
    state_.brightness = brightness_pct;
    state_.color_hue = hue_deg;
    state_.color_saturation = saturation_pct;
    state_.white_temperature = mireds;
    state_.mode = mode;
    state_.last_update_ms = millis();
    xSemaphoreGive(static_cast<SemaphoreHandle_t>(mutex_));
  }
}

void StateStore::set_power(bool on) {
  if (!mutex_) return;
  if (xSemaphoreTake(static_cast<SemaphoreHandle_t>(mutex_), portMAX_DELAY) == pdTRUE) {
    state_.on = on;
    xSemaphoreGive(static_cast<SemaphoreHandle_t>(mutex_));
  }
}

void StateStore::set_brightness(int percent) {
  if (!mutex_) return;
  if (xSemaphoreTake(static_cast<SemaphoreHandle_t>(mutex_), portMAX_DELAY) == pdTRUE) {
    state_.brightness = percent;
    xSemaphoreGive(static_cast<SemaphoreHandle_t>(mutex_));
  }
}

void StateStore::set_color(int hue_deg, int saturation_pct) {
  if (!mutex_) return;
  if (xSemaphoreTake(static_cast<SemaphoreHandle_t>(mutex_), portMAX_DELAY) == pdTRUE) {
    state_.color_hue = hue_deg;
    state_.color_saturation = saturation_pct;
    xSemaphoreGive(static_cast<SemaphoreHandle_t>(mutex_));
  }
}

void StateStore::set_mireds(int mireds) {
  if (!mutex_) return;
  if (xSemaphoreTake(static_cast<SemaphoreHandle_t>(mutex_), portMAX_DELAY) == pdTRUE) {
    state_.white_temperature = mireds;
    xSemaphoreGive(static_cast<SemaphoreHandle_t>(mutex_));
  }
}

void StateStore::set_mode(LampMode mode) {
  if (!mutex_) return;
  if (xSemaphoreTake(static_cast<SemaphoreHandle_t>(mutex_), portMAX_DELAY) == pdTRUE) {
    state_.mode = mode;
    xSemaphoreGive(static_cast<SemaphoreHandle_t>(mutex_));
  }
}
