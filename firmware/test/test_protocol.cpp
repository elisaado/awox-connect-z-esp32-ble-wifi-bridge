// Host-side sanity test for awox_protocol (not part of the firmware build).
// Build (from firmware/test, devshell):
//   g++ -std=c++17 -I../src -I. test_protocol.cpp aes_ref.cpp \
//       ../src/awox_protocol.cpp -o test_protocol && ./test_protocol
// Verifies frame shapes against docs/protocol.md and AES against a NIST
// known-answer vector.
#include "awox_protocol.h"

#include <aes/esp_aes.h>

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

// ---- reference AES-128-ECB (encrypt only), see aes_ref.cpp ----
extern "C" void aes128_ecb_encrypt_ref(const uint8_t key[16], const uint8_t in[16],
                                       uint8_t out[16]);

static const unsigned char* g_last_key = nullptr;

extern "C" void esp_aes_init(esp_aes_context*) {}
extern "C" void esp_aes_free(esp_aes_context*) {}
extern "C" int esp_aes_setkey(esp_aes_context*, const unsigned char* key,
                              unsigned int bits) {
  (void)bits;
  g_last_key = key;
  return 0;
}
extern "C" int esp_aes_crypt_ecb(esp_aes_context*, int mode,
                                 const unsigned char input[16],
                                 unsigned char output[16]) {
  assert(mode == 1);  // tests only exercise the encrypt direction
  aes128_ecb_encrypt_ref(g_last_key, input, output);
  return 0;
}

static std::vector<uint8_t> hex(const char* s) {
  std::vector<uint8_t> v;
  while (*s) {
    uint8_t b = 0;
    for (int i = 0; i < 2 && *s; ++i) {
      char c = *s++;
      b = (b << 4) | (c <= '9' ? c - '0' : (c | 32) - 'a' + 10);
    }
    v.push_back(b);
  }
  return v;
}

int main() {
  using namespace awox;

  // 1. AES known answer (NIST SP 800-38A): key 000102...0f,
  //    pt 00112233..., ct 69c4e0d86a7b0430d8cdb78070b4c55a.
  //    att_encrypt reverses key/pt/ct, so feed reversed key/pt and compare
  //    against the reversed expected ct.
  {
    uint8_t key[16], pt[16], out[16];
    for (int i = 0; i < 16; ++i) key[i] = i, pt[i] = i * 0x11;
    std::reverse(key, key + 16);
    std::reverse(pt, pt + 16);
    att_encrypt(key, pt, 16, out);
    std::vector<uint8_t> expect_ct = hex("69c4e0d86a7b0430d8cdb78070b4c55a");
    std::reverse(expect_ct.begin(), expect_ct.end());
    assert(memcmp(out, expect_ct.data(), 16) == 0);
    printf("att_encrypt NIST vector OK\n");
  }

  // 2. Control frame shape (docs/protocol.md §6.3): power ON, lamp 0x1234.
  {
    uint8_t key[16] = {0};
    const uint8_t on = 0x01;
    auto frame = build_control_frame(0x1234, 0x0006, &on, 1, key);
    assert(frame.size() == 17);
    assert(frame[0] == 0x00);  // unicast control flag
    // plaintext = [crc][len=6][dst BE][0x01][cluster LE][payload]
    const uint8_t core[] = {6, 0x34, 0x12, 0x01, 0x06, 0x00, 0x01};
    std::vector<uint8_t> corev(core, core + sizeof(core));
    assert(crc8(corev.data(), corev.size()) != 0);
    printf("control frame shape OK (crc=%02x)\n", crc8(corev.data(), corev.size()));
  }

  // 3. Query frame shape: status query for addr 0x1234 → flag 0x02.
  {
    uint8_t key[16] = {0};
    auto frame = build_status_query(0x1234, key);
    assert(frame.size() == 17);
    assert(frame[0] == 0x02);
    printf("query frame shape OK\n");
  }

  // 4. Auth packet shape: 0x0C | 8 random | 8 encrypted.
  {
    uint8_t rand8[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    uint8_t packet[17];
    size_t n = build_auth_packet(rand8, "mesh", "1234", packet);
    assert(n == 17);
    assert(packet[0] == 0x0C);
    assert(memcmp(packet + 1, rand8, 8) == 0);
    printf("auth packet shape OK\n");
  }

  // 5. Session key = att_encrypt(xor(name,pass), r1||r2) — just runs.
  {
    uint8_t r1[8] = {0}, r2[8] = {0}, key[16];
    compute_session_key("mesh", "1234", r1, r2, key);
    printf("session key computed OK\n");
  }

  // 6. State block parse + conversions.
  {
    std::vector<uint8_t> block(19, 0);
    block[0] = 0x34; block[1] = 0x12;     // 0x1234 LE
    block[12] = 0x03;                     // on + colour mode
    block[13] = 128;                      // brightness native
    block[14] = 0x99; block[15] = 0x01;   // mireds 0x0199 = 409
    block[16] = 127;                      // hue
    block[17] = 254;                      // saturation
    StateBlock sb;
    assert(parse_state_block(block, 0x1234, sb));
    assert(sb.flags == 0x03 && sb.brightness == 128);
    assert(sb.mireds == 0x0199 && sb.hue == 127 && sb.saturation == 254);
    assert(native_to_brightness(128) == 50);
    assert(native_to_hue_deg(127) == 180);
    assert(native_to_saturation(254) == 100);
    printf("state block parse OK\n");
  }

  // 7. Time query shape: opcode 0x30, 8 payload bytes → flag 0x02.
  {
    uint8_t key[16] = {0};
    auto frame = build_time_query(1000, -3600, key);
    assert(frame.size() == 17);
    assert(frame[0] == 0x02);
    printf("time query shape OK\n");
  }

  printf("ALL PROTOCOL TESTS PASSED\n");
  return 0;
}
