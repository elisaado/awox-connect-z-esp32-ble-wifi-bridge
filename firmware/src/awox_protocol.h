#pragma once
// ============================================================================
//  awox_protocol — AwoX/Telink Connect-Z BLE mesh frame building & crypto.
//
//  Pure computation, no Arduino/BLE dependencies, so it can be unit-tested in
//  isolation. All wire formats are documented in docs/protocol.md; the frame
//  layouts below were additionally verified against the decompiled app
//  (g9/c.java frame builders, TelinkNative AES primitives).
//
//  Crypto: AES-128-ECB, single block, with byte-reversal:
//      att_encrypt(key, value) = reverse(AES_ECB_encrypt(reverse(pad16(key)),
//                                                        reverse(pad16(value))))
//  Decryption of lamp notifications uses the same primitive with the AES
//  *decrypt* direction (verified against libCryptoUtil-lib.so: the JNI
//  aes_att_encryption/aes_att_decryption differ only in the block cipher
//  direction; both reverse key & data before/after).
//
//  AES is done with the ESP32's mbedtls/esp_aes (hardware accelerated).
// ============================================================================

#include <cstddef>
#include <cstdint>
#include <vector>

namespace awox {

// Frame flag bytes (plaintext prefix before the encrypted block).
enum FrameFlag : uint8_t {
  FLAG_CONTROL      = 0x00,  // control frame, unicast destination
  FLAG_CONTROL_GROUP = 0x01, // control frame, group destination 0x8xxx
  FLAG_QUERY        = 0x02,  // query frame
};

// Auth packet type bytes.
enum AuthType : uint8_t {
  AUTH_REQUEST  = 0x0C,
  AUTH_OK       = 0x0D,
  AUTH_REJECTED = 0x0E,
};

// --- primitives -------------------------------------------------------------

// CRC-8 used by the mesh: init 0, for every byte: crc ^= byte; then 8 times:
// crc = (crc & 1) ? (crc >> 1) ^ 0x6C : crc >> 1.
uint8_t crc8(const uint8_t* data, size_t len);

// att_encrypt(): AES-128-ECB encrypt of the reversed, zero-padded-to-16
// inputs, output reversed again. `value_len` may be < 16 (zero padded).
void att_encrypt(const uint8_t key[16], const uint8_t* value, size_t value_len,
                 uint8_t out[16]);

// Same transform with the AES decrypt direction (used on received blocks).
void att_decrypt(const uint8_t key[16], const uint8_t* data, uint8_t out[16]);

// K1 = xor(name, password): byte-wise XOR of both, zero-padded to 16 bytes.
void credential_mask(const char* name, const char* password, uint8_t out[16]);

// --- handshake --------------------------------------------------------------

// 17-byte pairing packet written to char …1914:
//   0x0C | session_random(8) | att_encrypt(session_random, K1)[0:8]
size_t build_auth_packet(const uint8_t session_random[8], const char* name,
                         const char* password, uint8_t out[17]);

// Per-connection session key:
//   K = att_encrypt(K1, session_random || response_random)
void compute_session_key(const char* name, const char* password,
                         const uint8_t session_random[8],
                         const uint8_t response_random[8], uint8_t out_key[16]);

// --- commands & queries -----------------------------------------------------

// Control frame (flag 0x00/0x01), written to char …1912:
//   plaintext = [crc8][len][dst_hi][dst_lo][0x01][cluster_le][payload...]
//   len = payload_len + 5; crc over [len][dst..][payload..]
//   frame = [flag] + att_encrypt(K, plaintext[0:16]) + plaintext[16:]
std::vector<uint8_t> build_control_frame(uint16_t dst, uint16_t cluster,
                                         const uint8_t* payload,
                                         size_t payload_len,
                                         const uint8_t session_key[16]);

// Query frame (flag 0x02):
//   plaintext = [crc8][len][opcode][payload...]
//   len = 1 + payload_len (the opcode is counted); crc over [len][opcode][...]
std::vector<uint8_t> build_query_frame(uint8_t opcode, const uint8_t* payload,
                                       size_t payload_len,
                                       const uint8_t session_key[16]);

// Status query (opcode 0x0A): payload = mesh address LE.
std::vector<uint8_t> build_status_query(uint16_t mesh_address,
                                        const uint8_t session_key[16]);

// Clock sync (opcode 0x30): u32 seconds-since-2000-UTC + i32 UTC offset, LE.
std::vector<uint8_t> build_time_query(uint32_t seconds_since_2000,
                                      int32_t utc_offset,
                                      const uint8_t session_key[16]);

// --- status notifications ---------------------------------------------------

// Decrypt a status notification received on char …1911:
//   [0x80|0x82][16 encrypted][up to 3 clear tail bytes]
// The 16 encrypted bytes are decrypted with the session key; the clear tail is
// appended, yielding the ~19-byte block D (docs/protocol.md §8).
// Returns false if the frame is not a status notification.
bool decrypt_status_notification(const uint8_t* data, size_t len,
                                 const uint8_t session_key[16],
                                 std::vector<uint8_t>& out_block);

// Decoded state block D[12:18].
struct StateBlock {
  uint8_t flags;        // bit0 = on/off, bit1 = colour mode, bit2 = sequence,
                        // bit4 = candle mode
  uint8_t brightness;   // native 2-254 (percent = (v-2)/252*100)
  uint16_t mireds;      // 153-454 (LE in the block)
  uint8_t hue;          // 0-254  (degrees = v*360/254)
  uint8_t saturation;   // 0-254
};

// Extract StateBlock from a decrypted block D (must be >= 18 bytes).
bool parse_state_block(const std::vector<uint8_t>& block, uint16_t expected_addr,
                       StateBlock& out);
bool detect_mesh_address(const uint8_t* mfg, size_t len, uint16_t& out);

// --- unit conversions (percent <-> native ranges) ---------------------------
inline uint8_t brightness_to_native(int percent) {
  if (percent <= 0) return 2;
  if (percent >= 100) return 254;
  return static_cast<uint8_t>(2 + (percent * 252 + 50) / 100);
}
inline int native_to_brightness(uint8_t v) {
  int lo = 2, hi = 254;
  if (v < lo) v = lo;
  if (v > hi) v = hi;
  return (v - 2) * 100 / 252;
}
inline uint16_t mireds_from_percent(int percent) {
  if (percent <= 0) return 153;
  if (percent >= 100) return 454;
  return static_cast<uint16_t>(153 + (percent * 301 + 50) / 100);
}
inline int mireds_to_percent(uint16_t mireds) {
  if (mireds < 153) mireds = 153;
  if (mireds > 454) mireds = 454;
  return (mireds - 153) * 100 / 301;
}
inline uint8_t hue_deg_to_native(int degrees) {
  if (degrees < 0) degrees = 0;
  if (degrees > 360) degrees = 360;
  return static_cast<uint8_t>((static_cast<int64_t>(degrees) * 254 + 180) / 360);
}
inline int native_to_hue_deg(uint8_t v) {
  return v * 360 / 254;
}
inline uint8_t saturation_to_native(int percent) {
  if (percent <= 0) return 0;
  if (percent >= 100) return 254;
  return static_cast<uint8_t>((percent * 254 + 50) / 100);
}
inline int native_to_saturation(uint8_t v) {
  return v * 100 / 254;
}

}  // namespace awox
