// Host-test stub of the ESP32 esp_aes API (backed by the reference AES in
// aes_ref.cpp). Only used for test_protocol; the firmware uses the real
// hardware-accelerated implementation from the arduino-esp32 core.
#pragma once

#include <cstdint>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  int dummy;
} esp_aes_context;

void esp_aes_init(esp_aes_context* ctx);
void esp_aes_free(esp_aes_context* ctx);
int esp_aes_setkey(esp_aes_context* ctx, const unsigned char* key,
                   unsigned int keybits);
int esp_aes_crypt_ecb(esp_aes_context* ctx, int mode,
                      const unsigned char input[16], unsigned char output[16]);

#ifdef __cplusplus
}
#endif
