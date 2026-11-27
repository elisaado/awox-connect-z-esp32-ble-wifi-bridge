// ============================================================================
//  awox_protocol — implementation. See header for format documentation.
// ============================================================================

#include "awox_protocol.h"

#include <cstring>

// ESP32 hardware-accelerated AES (part of the precompiled mbedtls component;
// include path mbedtls/port/include is added by the arduino-esp32 core).
#include "aes/esp_aes.h"

namespace awox {

namespace {

// esp_aes_crypt_ecb() follows the MBEDTLS convention: 1 = encrypt, 0 = decrypt.
constexpr int kAesEncrypt = 1;
constexpr int kAesDecrypt = 0;

void reverse_bytes(uint8_t* p, size_t n) {
  for (size_t i = 0, j = n - 1; i < j; ++i, --j) {
    uint8_t t = p[i];
    p[i] = p[j];
    p[j] = t;
  }
}

// Shared frame builder: frame = [flag] + enc(plain[0:16]) + plain[16:]
std::vector<uint8_t> encrypt_frame(uint8_t flag, const std::vector<uint8_t>& plain,
                                   const uint8_t session_key[16]) {
  std::vector<uint8_t> frame;
  frame.reserve(1 + 16 + (plain.size() > 16 ? plain.size() - 16 : 0));
  frame.push_back(flag);
  uint8_t enc[16];
  att_encrypt(session_key, plain.data(), plain.size() < 16 ? plain.size() : 16, enc);
  frame.insert(frame.end(), enc, enc + 16);
  if (plain.size() > 16) {
    frame.insert(frame.end(), plain.begin() + 16, plain.end());
  }
  return frame;
}

}  // namespace

uint8_t crc8(const uint8_t* data, size_t len) {
  uint8_t crc = 0;
  for (size_t i = 0; i < len; ++i) {
    crc ^= data[i];
    for (int b = 0; b < 8; ++b) {
      crc = (crc & 1) ? static_cast<uint8_t>((crc >> 1) ^ 0x6C)
                      : static_cast<uint8_t>(crc >> 1);
    }
  }
  return crc;
}

void att_encrypt(const uint8_t key[16], const uint8_t* value, size_t value_len,
                 uint8_t out[16]) {
  // pad16 + reverse both key and value, AES-ECB encrypt, reverse the output.
  uint8_t k[16] = {0};
  uint8_t v[16] = {0};
  memcpy(k, key, 16);
  size_t n = value_len < 16 ? value_len : 16;
  if (n) memcpy(v, value, n);
  reverse_bytes(k, 16);
  reverse_bytes(v, 16);

  esp_aes_context ctx;
  esp_aes_init(&ctx);
  esp_aes_setkey(&ctx, k, 128);
  // Output of esp_aes must not overlap input, so run into a scratch buffer.
  uint8_t scratch[16];
  esp_aes_crypt_ecb(&ctx, kAesEncrypt, v, scratch);
  esp_aes_free(&ctx);

  memcpy(out, scratch, 16);
  reverse_bytes(out, 16);
}

void att_decrypt(const uint8_t key[16], const uint8_t* data, uint8_t out[16]) {
  uint8_t k[16] = {0};
  uint8_t v[16] = {0};
  memcpy(k, key, 16);
  memcpy(v, data, 16);
  reverse_bytes(k, 16);
  reverse_bytes(v, 16);

  esp_aes_context ctx;
  esp_aes_init(&ctx);
  esp_aes_setkey(&ctx, k, 128);  // decrypt still uses the enc key schedule
  uint8_t scratch[16];
  esp_aes_crypt_ecb(&ctx, kAesDecrypt, v, scratch);
  esp_aes_free(&ctx);

  memcpy(out, scratch, 16);
  reverse_bytes(out, 16);
}

void credential_mask(const char* name, const char* password, uint8_t out[16]) {
  uint8_t n[16] = {0};
  uint8_t p[16] = {0};
  if (name) {
    strncpy(reinterpret_cast<char*>(n), name, 15);
  }
  if (password) {
    strncpy(reinterpret_cast<char*>(p), password, 15);
  }
  for (int i = 0; i < 16; ++i) {
    out[i] = static_cast<uint8_t>(n[i] ^ p[i]);
  }
}

size_t build_auth_packet(const uint8_t session_random[8], const char* name,
                         const char* password, uint8_t out[17]) {
  out[0] = AUTH_REQUEST;
  memcpy(out + 1, session_random, 8);
  // att_encrypt(session_random, xor(name, password)), take the first 8 bytes.
  uint8_t mask[16];
  credential_mask(name, password, mask);
  uint8_t enc[16];
  att_encrypt(session_random, mask, 16, enc);
  memcpy(out + 9, enc, 8);
  return 17;
}

void compute_session_key(const char* name, const char* password,
                         const uint8_t session_random[8],
                         const uint8_t response_random[8], uint8_t out_key[16]) {
  uint8_t mask[16];
  uint8_t randoms[16];
  credential_mask(name, password, mask);
  memcpy(randoms, session_random, 8);
  memcpy(randoms + 8, response_random, 8);
  att_encrypt(mask, randoms, 16, out_key);
}

std::vector<uint8_t> build_control_frame(uint16_t dst, uint16_t cluster,
                                         const uint8_t* payload,
                                         size_t payload_len,
                                         const uint8_t session_key[16]) {
  // core = [len][dst_hi][dst_lo][0x01][cluster_lo][cluster_hi][payload...]
  // (byte order verified against the decompiled g9.c.f(): dst big-endian,
  //  cluster little-endian, len = payload_len + 5, crc over the whole core).
  std::vector<uint8_t> core;
  core.reserve(payload_len + 6);
  core.push_back(static_cast<uint8_t>(payload_len + 5));
  core.push_back(static_cast<uint8_t>(dst >> 8));
  core.push_back(static_cast<uint8_t>(dst & 0xFF));
  core.push_back(0x01);
  core.push_back(static_cast<uint8_t>(cluster & 0xFF));
  core.push_back(static_cast<uint8_t>(cluster >> 8));
  core.insert(core.end(), payload, payload + payload_len);

  std::vector<uint8_t> plain;
  plain.reserve(core.size() + 1);
  plain.push_back(crc8(core.data(), core.size()));
  plain.insert(plain.end(), core.begin(), core.end());

  // Group destinations 0x8xxx use flag 0x01 (g9.c.f(): dst_hi == 0x80).
  uint8_t flag = ((dst & 0xFF00) == 0x8000) ? FLAG_CONTROL_GROUP : FLAG_CONTROL;
  return encrypt_frame(flag, plain, session_key);
}

std::vector<uint8_t> build_query_frame(uint8_t opcode, const uint8_t* payload,
                                       size_t payload_len,
                                       const uint8_t session_key[16]) {
  // core = [len][opcode][payload...], len = 1 + payload_len
  std::vector<uint8_t> core;
  core.reserve(payload_len + 2);
  core.push_back(static_cast<uint8_t>(1 + payload_len));
  core.push_back(opcode);
  core.insert(core.end(), payload, payload + payload_len);

  std::vector<uint8_t> plain;
  plain.reserve(core.size() + 1);
  plain.push_back(crc8(core.data(), core.size()));
  plain.insert(plain.end(), core.begin(), core.end());

  return encrypt_frame(FLAG_QUERY, plain, session_key);
}

std::vector<uint8_t> build_status_query(uint16_t mesh_address,
                                        const uint8_t session_key[16]) {
  const uint8_t payload[2] = {static_cast<uint8_t>(mesh_address & 0xFF),
                              static_cast<uint8_t>(mesh_address >> 8)};
  return build_query_frame(0x0A, payload, sizeof(payload), session_key);
}

std::vector<uint8_t> build_time_query(uint32_t seconds_since_2000,
                                      int32_t utc_offset,
                                      const uint8_t session_key[16]) {
  uint8_t payload[8];
  payload[0] = static_cast<uint8_t>(seconds_since_2000 & 0xFF);
  payload[1] = static_cast<uint8_t>((seconds_since_2000 >> 8) & 0xFF);
  payload[2] = static_cast<uint8_t>((seconds_since_2000 >> 16) & 0xFF);
  payload[3] = static_cast<uint8_t>((seconds_since_2000 >> 24) & 0xFF);
  uint32_t off = static_cast<uint32_t>(utc_offset);
  payload[4] = static_cast<uint8_t>(off & 0xFF);
  payload[5] = static_cast<uint8_t>((off >> 8) & 0xFF);
  payload[6] = static_cast<uint8_t>((off >> 16) & 0xFF);
  payload[7] = static_cast<uint8_t>((off >> 24) & 0xFF);
  return build_query_frame(0x30, payload, sizeof(payload), session_key);
}

bool decrypt_status_notification(const uint8_t* data, size_t len,
                                 const uint8_t session_key[16],
                                 std::vector<uint8_t>& out_block) {
  if (len < 17) return false;
  if (data[0] != 0x80 && data[0] != 0x82) return false;
  uint8_t dec[16];
  att_decrypt(session_key, data + 1, dec);
  out_block.assign(dec, dec + 16);
  // Clear tail bytes (up to 3) follow the encrypted block.
  if (len > 17) {
    out_block.insert(out_block.end(), data + 17, data + len);
  }
  return true;
}

bool parse_state_block(const std::vector<uint8_t>& block, uint16_t expected_addr,
                       StateBlock& out) {
  if (block.size() < 18) return false;
  const uint16_t addr = static_cast<uint16_t>(block[0] | (block[1] << 8));
  if (addr != expected_addr) return false;
  out.flags = block[12];
  out.brightness = block[13];
  out.mireds = static_cast<uint16_t>(block[14] | (block[15] << 8));
  out.hue = block[16];
  out.saturation = block[17];
  return true;
}

bool detect_mesh_address(const uint8_t* mfg, size_t len, uint16_t& out) {
  // The mesh address sits in the advertisement manufacturer data (company
  // 0x0160 — NimBLE's getManufacturerData() includes those 2 bytes). The app
  // knows several generations of layouts (n7.a legacy 29-byte rebuild with
  // the address LE at raw[11:13]; the newer scan-record sections with it at
  // [13:15] or [15:17] of the payload after the company bytes). Try each in
  // order and take the first plausible value; the caller logs the raw bytes
  // so a wrong pick is visible and MESH_ADDRESS can be hardcoded instead.
  if (mfg == nullptr || len < 17) return false;
  auto le16 = [](const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
  };
  auto plausible = [](uint16_t v) { return v != 0 && v < 0xFF00; };

  if (len >= 13 && mfg[0] == 0x60 && mfg[1] == 0x01) {
    uint16_t v = le16(mfg + 11);  // legacy layout (raw includes company id)
    if (plausible(v)) {
      out = v;
      return true;
    }
  }
  const uint8_t* p = mfg + 2;  // payload after the company bytes
  // Observed on real Connect-Z hardware (EBF_RGB_Zm generation): the mesh
  // address sits at raw[9:11] (before it: a 2-byte header + the reversed MAC
  // tail). The older n7.h/n7.i generations put it at [13:15] / [15:17] of the
  // scan-record section. Try the observed one first, then the others.
  const uint8_t* offsets[] = {p + 7, p + 11, p + 13, p + 9};
  for (const uint8_t* off : offsets) {
    if (off + 2 > mfg + len) continue;
    uint16_t v = le16(off);
    if (plausible(v)) {
      out = v;
      return true;
    }
  }
  return false;
}

}  // namespace awox
