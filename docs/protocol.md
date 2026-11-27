# AwoX Connect-Z (Zigbee-over-BLE) protocol — reverse engineering notes

This document describes how the **AwoX Home Control** app (`com.awox.homecontrol` v1.14.11)
controls **Connect-Z / EGLO Connect.Z** lamps (models such as `EBF_RGB_Zm`, `SMLm`-family,
“Connect-Z” series) directly over BLE, without the cloud. The Connect-Z lamps are *Zigbee*
devices that expose a **Zigbee-CLUSTER-style command set tunneled over the AwoX/Telink BLE
mesh GATT protocol**. That is why legacy BLE-mesh projects (Telink `0x60 0x01` raw opcodes)
connect and authenticate fine but every command silently fails: the *framing* of commands is
different, even though the *crypto and GATT service* are identical.

> Everything below was extracted from the APK decompiled with jadx/apktool (see
> `docs/apk-notes.md` for class references) and cross-checked against the published
> protocol description of independent projects (paul-schoettl/awox-mesh,
> Leiaz/python-awox-mesh-light, fsaris/EspHome-AwoX-BLE-mesh-hub), which agree on the
> crypto and the frame shapes.

## 1. TL;DR

* GATT service `00010203-0405-0607-0809-0a0b0c0d1910` with characteristics
  `…1911` (notify), `…1912` (write), `…1914` (pairing/auth), `…1913`/`…1915` (OTA).
* Pairing is the classic AwoX/Telink handshake (`0x0c` / `0x0d`), AES-128-ECB with
  byte-reversed key/value.
* Commands are wrapped in a **ZCL-like frame**:
  `[flag][crc8][len][dst_hi][dst_lo][0x01][cluster_le…][payload…]`, AES-ECB-encrypted in
  16-byte blocks with the session key.
* Power on/off = **cluster `0x0006`, payload `0x01` (on) / `0x00` (off)** — exactly as the
  community hint says. Brightness = cluster `0x0008`, colour/temperature = `0x0300`.
* Status arrives on `…1911` as `0x80`/`0x82` notifications containing the lamp's full state.

## 2. GATT layout

| UUID | Purpose |
|---|---|
| `00010203-0405-0607-0809-0a0b0c0d1910` | Service (all mesh traffic) |
| `00010203-0405-0607-0809-0a0b0c0d1911` | Notifications (commands results, status) |
| `00010203-0405-0607-0809-0a0b0c0d1912` | Writes (commands & queries) |
| `00010203-0405-0607-0809-0a0b0c0d1914` | Pairing / authentication |
| `00010203-0405-0607-0809-0a0b0c0d1913` | OTA (legacy char) |
| `00010203-0405-0607-0809-0a0b0c0d1915` | OTA (newer firmware) |

Writes to `…1912` use **write-with-response**. The app requests **MTU 64** after
authentication (frames up to ~40 bytes are used for `time_with_timezone`; ordinary commands
are 17–20 bytes and fit MTU 23).

## 3. Credentials

* **Mesh name** (`zigbee_mesh_name`) and **mesh password** (`zigbee_mesh_password`,
  default `"1234"`) come from the AwoX/EGLO cloud account and are stored by the app in
  SharedPreferences file `com.awox.core.model.Mesh` (`MeshCredentialsUtils`).
* Some firmware generations support a **secure per-device password** derived as
  `SHA256(mac_bytes || "this is a salt string"??…)` — see `h9/a.java`; the result's first 16
  bytes replace the default password. **This is optional**: the default stored mesh password
  (`"1234"` on new installations) is accepted by every observed Connect-Z lamp, and the app
  falls back to it.
* Each lamp additionally has a **mesh address** (16-bit, e.g. `0x1234`). It is *not*
  derived from the MAC; it is visible in the lamp's BLE advertisement (manufacturer data,
  see §9) and in the status block. The mesh *name/password* are per *network*, the mesh
  *address* is per *device*.

For a self-implemented controller you need: `MESH_NAME`, `MESH_PASSWORD`, the lamp `MAC`
(all Connect-Z lamps start `A4:C1:…`) and the lamp `MESH_ADDRESS`.

## 4. Crypto primitives

All AES uses **AES-128-ECB, single block, with key and plaintext byte-reversed before and
after** (verified in `libCryptoUtil-lib.so`, `TelinkNative_aes_att_encryption`):

```
att_encrypt(key, value):
    k = reverse(pad16(key))          # pad16 = zero-pad to 16 bytes
    v = reverse(pad16(value))
    return reverse(AES128-ECB-encrypt(k, v))
```

* `xor(name, password)` = byte-wise XOR of the 16-byte zero-padded name and password.
* The **session key** (per connection) is
  `K = att_encrypt(xor(name, password), session_random || response_random)`.

## 5. Connection & authentication sequence

1. BLE connect to the lamp (address `A4:C1:xx:xx:xx:xx`), discover the `…1910` service.
2. **Subscribe** to notifications on `…1911` (and `…1914`; the auth response is delivered
   on `…1914`).
3. Generate an 8-byte `session_random`. Build the auth packet and **write it to `…1914`**:

   ```
   0x0C | session_random (8) | att_encrypt(session_random, xor(name, password))[0:8]
   ```

   (17 bytes; the AES input is the zero-padded 8-byte random → 16 bytes.)
4. The lamp answers on `…1914`: `0x0D | response_random (8)` (18 bytes) on success, or
   `0x0E` if credentials are rejected (retry up to 3×, then the app resets the stored
   password).
5. Compute the session key
   `K = att_encrypt(xor(name, password), session_random || response_random)`.
6. (App requests MTU 64 here.)
7. Send a **clock sync** (needed for schedules; harmless otherwise):
   * `time` query frame (§7, opcode `0x30`) with
     `seconds_since_2000_UTC (u32 LE)` + `utc_offset_seconds (i32 LE)`;
   * firmware ≥ 4.3 also accepts `time_with_timezone` (opcode `0x29`, 37-byte frame → needs
     MTU ≥ 41) which is sent first, with `time` as fallback.
8. The connection is now up; keep it alive by sending commands/queries — there is no
   dedicated heartbeat frame. The lamp pushes status notifications whenever a valid command
   or query arrives.

Timing rules observed in the app: **≥120 ms between two writes**, and a query is delayed so
that two writes are **≥500 ms** apart when a burst is pending.

## 6. Frame formats

Two frame shapes exist; both are zero-padded to 16 bytes, AES-ECB-encrypted with the
session key, and prefixed with one **plaintext flag byte**. Plaintext longer than 16 bytes
is sent as 16 encrypted bytes + clear tail.

```
encrypted_frame = [flag] + att_encrypt(K, plaintext[0:16]) + plaintext[16:]
```

### 6.1 Control frame (flag `0x00`, or `0x01` for group destinations `0x8xxx`)

```
plaintext = [crc8][len][dst_hi][dst_lo][0x01][cluster_lo][cluster_hi][payload…]
len       = payload_len + 5
crc8      = CRC-8 over [len][dst_hi][dst_lo][0x01][cluster…][payload…]
            (init 0, poly: for each byte: crc ^= byte; 8×: crc = (crc&1) ? (crc>>1)^0x6C : crc>>1)
```

The whole plaintext (including `crc8` and `len`) is what gets encrypted; only the `flag`
byte travels in the clear.

### 6.2 Query frame (flag `0x02`)

```
plaintext = [crc8][len][opcode][payload…]
```

### 6.3 Worked example — power ON, lamp `0x1234`, any session

```
payload  = 0x01
len      = 6
core     = 06 34 12 01 06 00 01        # len, dst BE, 0x01, cluster 0x0006 LE, payload
crc8     = <computed over core>
plain    = [crc8] + core               # 8 bytes → pad to 16, encrypt
frame    = 00 + AES(...)               # 17 bytes → write to …1912
```

## 7. Command catalogue (Connect-Z clusters)

All commands are control frames addressed to the lamp's mesh address, unless noted.
Sub-type is the first payload byte where applicable; `0x0002` = transition time (LE short).

| Function | Cluster | Payload |
|---|---|---|
| **Power on/off** | `0x0006` | `[0x01]` = on, `[0x00]` = off |
| **White/colour brightness** | `0x0008` | `[0x04][value 2–254][0x02][0x00][0x00][0x00][0x00]` |
| **Candle mode** | `0x0008` | `[0x10][level 2–254][0x01]` |
| **Colour (HSB)** | `0x0300` | `[0x06][hue 0–254][sat 0–254][0x02][0x00]` (hue 254 = 360°, sat 254 = 1.0) |
| **White temperature** | `0x0300` | `[0x0A][mired_lo][mired_hi][0x02][0x00]` (mireds 153–454) |
| **Scene on/off (group)** | `0x0005` | on: `[0x04][0x00][0x00][scene]`, off: `[0x05][0x00][0x00][scene]` |
| Start colour sequence | `0x0300` | `[seq][0x01][dur_lo][dur_hi]` |
| Stop sequence | `0x0300` | `[0x47][0x00][0x00][0x00]` |
| Dual-light power | `0xFF52` | `[state][zone]` (state 0=off, 1=on, 2=…) |
| Dual-light brightness | `0xFF52` | `[0x10][zone][value][0x00][0x02]` |
| Dual-light colour | `0xFF52` | `[0x20][zone][hue][sat][0x00][0x02]` |
| Dual-light temperature | `0xFF52` | `[0x21][zone][mired_lo][mired_hi][0x00][0x02]` |
| Set mesh group | `0x000c`-style raw | (see `i9/n`; used by app for group management) |
| Provision network | `0x0004` raw | (pairing only) |
| Quiet mode | `0x0040`-style raw | (app-only feature) |

Percent-based API values map as: brightness percent → `2 + round(p*252/100)`; mireds
percent → `153 + round(p*301/100)`; hue → `round(hue_deg*254/360)`; sat → `round(pct*254)`.

### 7.1 Query frames (flag `0x02`)

| Function | Opcode | Payload |
|---|---|---|
| **Status query** | `0x0A` | `[mesh_addr_lo][mesh_addr_hi]` |
| Set clock | `0x30` | `seconds_since_2000 (u32 LE)` + `utc_offset (i32 LE)` |
| Write schedule | `0x33` | 12-byte schedule body (see `i9/r`) |
| Read schedule | `0x35` | `[routine_id]` (1=presence,2=timer,3=program,5/6=nightlight,7/8=dawn) |
| Power-cut read | `0x43` | `[mesh_lo][mesh_hi]` |
| Power-cut write | `0x42` | `[mesh_lo][mesh_hi][flags][brightness][x][y][mode]` |
| Time w/ timezone | `0x29` | `u32 seconds` + 32-byte ASCII POSIX TZ string |

## 8. Status notification (decoding)

Received on `…1911`: `[0x80 | 0x82][16 encrypted bytes][up to 3 clear tail bytes]`.
Decrypt the 16 bytes with the session key; prepend them to the tail → 19-byte block `D`:

```
D[0:2]   mesh address (LE)
D[2]     zone (dual-light; 0xFF otherwise)
D[3:5]   group/aux short (0 on most lamps)
D[7:11]  last 4 MAC bytes reversed (→ A4:C1:xx:xx:xx:xx)
D[11]    (reserved)
D[12:18] state block (6 bytes):
         [0] flags: bit0 = on/off, bit1, bit2, bit4 (mode bits: candle/sequence)
         [1] brightness, native 2–254 (percent = (v-2)/252*100)
         [2:4] mireds, LE (percent = (mired-153)/301*100)
         [4] hue 0–254   (degrees = v*360/254)
         [5] saturation 0–254
D[17]    extra byte (firmware-dependent)
```

Older 17-byte notifications (`da/c`) carry a 5-byte state block at `D[12:17]`
(`[flags][brightness][temp byte][hue][sat]`). Parse `D[12:18]` when the frame is 20 bytes
total (the Connect-Z case).

`on/off` is **bit 0** of the flags byte (`flags & 1`) — the whole byte is not a boolean.

## 9. Discovery / advertisement format

Connect-Z lamps advertise with manufacturer data (company ID `0x013C` little-endian →
first bytes `3C 01`, i.e. AwoX) containing, among others: model id bytes, mesh address
(`u16 LE` at manufacturer-data offset 11–12), MAC tail, firmware version and the **live
state** (the bulbs broadcast their state unencrypted — useful for polling without
connecting). The scan-record payload section parsed by the app starts at offset 27 of the
raw record (`hg.e.getScanRecordPayload`), the mesh address is `LE16 @ +15..17` of that
section for `A4:C1` devices. For a fixed-installation controller it is enough to hardcode
the MAC + mesh address captured once with nRF Connect.

## 10. Practical notes for an embedded implementation

* Keep **one GATT connection per mesh**; commands to other lamps of the same mesh are
  relayed by the gateway lamp when addressed to *their* mesh address (that's what the
  `dst` field is for — the connection is to one lamp, frames target any address in the
  mesh, group `0x8xxx`/`0xFFFF` for broadcast).
* Re-authenticate on every reconnect (session keys die with the link).
* After a command, wait for the status notification (or ≥120 ms) before the next write.
* If credentials fail with `0x0E`, the app resets the stored password to `1234` and
  retries — a good resilience trick to copy.
* The lamp also answers reads of `…1914` with the auth response on some firmware; handle
  `0x0D/0x0E` from both notification and read-result paths.

## 11. Class map (evidence)

| APK class | Role |
|---|---|
| `g9.j` (`ZigbeeMeshController`) | The Connect-Z-over-BLE driver: connect, auth, frame TX/RX |
| `g9.c` | Command registry + frame builders (`f`, `b`, CRC8) |
| `i9.z` / `i9.u` / `i9.v` | power_state (`0x0006`) / brightness (`0x0008`) / candle |
| `i9.x` | colour & white temperature (`0x0300`) |
| `i9.a0`, `i9.f`, `i9.s`, `i9.t` | scenes, status query, time, time-with-timezone |
| `i9.b/e/r`, `i9.c/d/f/g/h/i/j/k/l/m/n/o/q/w` | schedules, PIR, power-cut, groups, provision |
| `j9.a/c/d/e` (`j9.b` = cluster `0xFF52`) | dual-light (two-zone) commands |
| `f9.e.g` | auth packet builder (`0x0c`) |
| `h9.a/b/e` | password strategies (secure SHA256 vs stored/default `1234`) |
| `n7.k/l`, `da.b/c/d/e` | status block decoding |
| `f9.f`, `f9.e.h` | the **legacy** Telink driver (`0x60 0x01` opcodes) — *not* for Connect-Z |
| `n7.a/f`, `n7.h/i/j/l` | advertisement parsing (discovery) |
