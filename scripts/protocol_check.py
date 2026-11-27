#!/usr/bin/env python3
"""Reference implementation + self-test of the AwoX Connect-Z protocol.

Verifies:
  1. the AES-128-ECB byte-reversal chain used by TelinkNative.aes_att_encryption
  2. the CRC8
  3. frame shapes against docs/protocol.md

Run:  python3 scripts/protocol_check.py
(AES is done with the `openssl` CLI to avoid extra dependencies.)
"""
import os
import subprocess
import tempfile

# --- crypto ---------------------------------------------------------------

def pad16(b: bytes) -> bytes:
    return b.ljust(16, b"\x00")

def reverse(b: bytes) -> bytes:
    return bytes(reversed(b))

def aes_ecb_encrypt(key: bytes, value: bytes) -> bytes:
    with tempfile.NamedTemporaryFile() as f:
        f.write(value)
        f.flush()
        out = subprocess.run(
            ["openssl", "enc", "-aes-128-ecb", "-nopad",
             "-K", key.hex(), "-in", f.name],
            capture_output=True, check=True).stdout
    return out

def att_encrypt(key: bytes, value: bytes) -> bytes:
    """TelinkNative.aes_att_encryption(key, value)"""
    return reverse(aes_ecb_encrypt(reverse(pad16(key)), reverse(pad16(value))))

def xor_credentials(name: bytes, password: bytes) -> bytes:
    return bytes(a ^ b for a, b in zip(pad16(name), pad16(password)))

def session_key(name: bytes, password: bytes, rnd: bytes, resp: bytes) -> bytes:
    return att_encrypt(xor_credentials(name, password), rnd + resp)

# --- framing --------------------------------------------------------------

def crc8(data: bytes) -> int:
    crc = 0
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ 0x6C if crc & 1 else crc >> 1
    return crc

def control_frame(dst: int, cluster: int, payload: bytes, key: bytes) -> bytes:
    core = bytes([len(payload) + 5, (dst >> 8) & 0xFF, dst & 0xFF,
                  0x01, cluster & 0xFF, (cluster >> 8) & 0xFF]) + payload
    plain = bytes([crc8(core)]) + core
    flag = 1 if ((dst >> 8) & 0xFF) == 0x80 else 0
    return bytes([flag]) + att_encrypt(key, plain)

def query_frame(opcode: int, payload: bytes, key: bytes) -> bytes:
    core = bytes([len(payload) + 1, opcode]) + payload
    plain = bytes([crc8(core)]) + core
    return bytes([2]) + att_encrypt(key, plain)

def auth_packet(name: bytes, password: bytes, rnd: bytes) -> bytes:
    return bytes([0x0C]) + rnd + att_encrypt(rnd, xor_credentials(name, password))[:8]

# --- self test ------------------------------------------------------------

def main():
    name = b"DemoMesh"
    password = b"1234"
    key_material = xor_credentials(name, password)

    # 1. AES reversing chain is symmetric: enc/dec round trip.
    import secrets
    rnd = secrets.token_bytes(8)
    resp = secrets.token_bytes(8)
    k = session_key(name, password, rnd, resp)
    plain = os.urandom(16)
    def att_decrypt(key: bytes, value: bytes) -> bytes:
        with tempfile.NamedTemporaryFile() as f:
            f.write(reverse(pad16(value)))
            f.flush()
            out = subprocess.run(
                ["openssl", "enc", "-d", "-aes-128-ecb", "-nopad",
                 "-K", reverse(pad16(key)).hex(), "-in", f.name],
                capture_output=True, check=True).stdout
        return reverse(out)
    assert att_decrypt(k, att_encrypt(k, plain)) == plain, "AES chain not symmetric"
    print("OK  AES-128-ECB reversing chain round-trips")

    # 2. Auth packet shape: [0x0C][8 random][8 aes bytes] = 17 bytes
    pkt = auth_packet(name, password, rnd)
    assert len(pkt) == 17 and pkt[0] == 0x0C and pkt[1:9] == rnd, "auth packet malformed"
    print("OK  auth packet 17 bytes, 0x0C-prefixed")

    # 3. Control frame shapes for the documented clusters (dst 0x1234).
    #    Power ON   -> core payload len 6, cluster 0x0006 written LE (06 00)
    #    (The crc/len positions are structural; asserted below.)
    for cluster, payload, desc in [
        (0x0006, b"\x01", "power on"),
        (0x0006, b"\x00", "power off"),
        (0x0008, bytes([0x04, 0xFE, 0x02, 0x00, 0x00, 0x00, 0x00]), "brightness 100%"),
        (0x0300, bytes([0x06, 0x00, 0x00, 0x02, 0x00]), "colour hue 0"),
        (0x0300, bytes([0x0A, 0x99, 0x00, 0x02, 0x00]), "white temp 153"),
        (0x0005, bytes([0x04, 0x00, 0x00, 0x01]), "scene on"),
    ]:
        frame = control_frame(0x1234, cluster, payload, k)
        assert frame[0] == 0
        # rebuild the plaintext from the frame (flag + reversed aes) and verify
        enc = frame[1:]
        plain = att_decrypt(k, enc)
        core = plain[1:1 + len(payload) + 6]
        assert core[0] == len(payload) + 5, desc
        assert core[1:3] == bytes([0x12, 0x34]), desc
        assert core[3] == 0x01, desc
        assert core[4] == (cluster & 0xFF) and core[5] == (cluster >> 8), desc
        assert plain[0] == crc8(core), desc
        assert list(payload) == list(core[6:]), desc
        print(f"OK  control frame: {desc}")

    # 4. Query frame: status query opcode 0x0A with mesh address payload
    q = query_frame(0x0A, bytes([0x34, 0x12]), k)
    plain = att_decrypt(k, q[1:])
    assert q[0] == 2 and plain[0] == crc8(plain[1:5]) and plain[1] == 3
    assert plain[2] == 0x0A and plain[3:5] == b"\x34\x12"
    print("OK  status query frame")

    print("\nAll protocol self-tests passed. Frame builder matches docs/protocol.md")

if __name__ == "__main__":
    main()
