# Firmware review — `firmware/` vs `docs/protocol.md`

Reviewed commit: `9787580` ("ESP32 firmware: Connect-Z BLE client with WiFi REST API"),
files `firmware.ino`, `include/config.h`, `src/awox_protocol.{h,cpp}`,
`src/awox_client.{h,cpp}`, `src/awox_state.{h,cpp}`, `src/http_server.{h,cpp}`,
plus `firmware/README.md` and the host test harness.

Verification actually performed during this review:

* `nix develop -c python3 scripts/protocol_check.py` — **all self-tests pass**; the
  Python reference implementation is byte-for-byte identical in structure to
  `awox::build_control_frame` / `build_query_frame` / `build_auth_packet`.
* `nix develop -c bash -c 'cd firmware/test && g++ -std=c++17 -I../src -Iesp_stub
  test_protocol.cpp aes_ref.cpp ../src/awox_protocol.cpp -o test_protocol &&
  ./test_protocol'` — **all protocol tests pass** (NIST AES vector + frame shapes).
* Cross-checked the external-library assumptions against upstream sources:
  NimBLE-Arduino 2.1.0 (`NimBLEClient::connect(address, deleteAttributes, async,
  exchangeMTU)`, `subscribe(notifications, cb, response)`, `onDisconnect(client, int)`,
  `m_config{}` ⇒ *no* auto-delete-on-disconnect, so no dangling `client_`), and
  arduino-esp32 / esp32-arduino-libs IDF-5.1 SDK (`mbedtls/port/include/aes/esp_aes.h`
  exists and `mbedtls/port/include` is on the core include path), so
  `#include "aes/esp_aes.h"` compiles on the current core. A full
  `arduino-cli compile` was **not** run (per instructions).

---

## Summary

The protocol implementation (`awox_protocol.cpp`) is a faithful, line-by-line match of
`docs/protocol.md`: CRC-8, the AES-128-ECB byte-reversal chain, the `0x0C` auth packet,
session-key derivation, both frame shapes, every command payload, the status-query and
time-sync queries, and the notification decryption/D-block layout are all correct, and are
corroborated by the reference script and the host tests. The threading architecture
(BLE worker task + mutex-protected state store + enqueue-only HTTP handlers) is sound.

The real problems are in the **write-timing bookkeeping** in `awox_client.cpp`: the
≥120 ms rule of §5 is violated deterministically right after authentication and around
the 60 s keep-alive poll, because `last_write_ms_` is only updated in `pumpQueue()` —
never in `sendFrame()`. Additionally, the documented post-command status query is dead
code (its condition can never be true), and the time-sync double-applies the UTC offset
when `TZ_OFFSET_SEC ≠ 0`.

**Issue counts: 1 critical, 2 major, 8 minor.**

---

## Verified-correct items

* **GATT layout** (`awox_client.cpp:29-32`): service `…1910`, notify `…1911`, write
  `…1912`, pairing `…1914` — exact UUIDs from spec §2. Writes use
  `writeValue(..., true)` = write-with-response (§2). Both `…1911` and `…1914` are
  subscribed *before* the auth write (§5 step 2) — `awox_client.cpp:193-198`.
* **CRC-8** (`awox_protocol.cpp:46-56`): init 0, per byte `crc ^= b`, 8×
  `crc = (crc&1) ? (crc>>1)^0x6C : crc>>1` — exactly §6.1.
* **AES-128-ECB byte-reversal chain** (`awox_protocol.cpp:58-98`): reverse both key and
  zero-padded value, encrypt/decrypt, reverse output; output written via a scratch
  buffer so in/out never alias `esp_aes_crypt_ecb`. Matches §4 and the
  `TelinkNative_aes_att_encryption` description.
* **Auth packet** (`awox_protocol.cpp:114-125`): `0x0C | session_random(8) |
  att_encrypt(session_random, xor(name,password))[0:8]`, 17 bytes — §5 step 3.
* **Session key** (`awox_protocol.cpp:127-136`): `att_encrypt(xor(name,pass),
  session_random || response_random)` — §5 step 5. `credential_mask` zero-pads to 16
  and XORs (§4), and its `strncpy(..., 15)` cannot overflow the 16-byte buffers.
* **Control frame** (`awox_protocol.cpp:138-163`): `[crc8][len][dst_hi][dst_lo][0x01]
  [cluster_lo][cluster_hi][payload…]`, `len = payload_len + 5`, CRC over the whole
  core, `dst` big-endian, cluster little-endian, flag `0x00` / `0x01` when
  `dst & 0xFF00 == 0x80` — §6.1 including the group-flag rule. The worked example of
  §6.3 (`06 34 12 01 06 00 01`) is reproduced exactly.
* **Query frame** (`awox_protocol.cpp:165-181`): `[crc8][len][opcode][payload…]`,
  flag `0x02`, `len = 1 + payload_len` — §6.2 / §7.1.
* **Command payloads** (`awox_client.cpp:275-323`), all matching §7 exactly:
  power `0x0006` `[0x01]/[0x00]`; brightness `0x0008`
  `[0x04][v][0x02][0x00][0x00][0x00][0x00]` with `v = 2 + round(p·252/100)`
  (`brightness_to_native`, `awox_protocol.h:124-128`); candle `0x0008`
  `[0x10][v][0x01]`; colour `0x0300` `[0x06][hue][sat][0x02][0x00]`;
  white temperature `0x0300` `[0x0A][mired_lo][mired_hi][0x02][0x00]`.
* **Status query** (`awox_protocol.cpp:183-188`): opcode `0x0A`, payload = mesh
  address LE — §7.1.
* **Time sync** (`awox_protocol.cpp:190-204`, `awox_client.cpp:339-348`): opcode
  `0x30`, `u32 seconds_since_2000 LE + i32 utc_offset LE`; AwoX epoch
  `946684800` = 2000-01-01Z is correct; skipped until `time()` reports a plausible
  post-NTP value.
* **Notification decryption** (`awox_protocol.cpp:206-219`): accepts `[0x80|0x82]
  [16 encrypted][clear tail]`, decrypts bytes `[1..17)` with the session key and
  appends the tail to form block D — §8. Frame types other than `0x80/0x82` and
  frames < 17 bytes are rejected.
* **D-block layout** (`awox_protocol.cpp:221-232`): `D[0:2]` mesh addr LE (checked
  against `MESH_ADDRESS`), state block read from `D[12:18]`: `flags`,
  `brightness` (native 2-254), `mireds` LE, `hue` 0-254, `saturation` 0-254 — §8.
  `handleStatusBlock` correctly uses `flags & 1` for on/off rather than the whole
  byte (`awox_client.cpp:365`), as §8 insists.
* **Percent conversions** (`awox_protocol.h:124-160`): all six converters implement
  the §7 formulas with correct rounding (e.g. `2 + (p*252+50)/100` = `2 +
  round(p·252/100)`); verified numerically by `test_protocol.cpp:125-127`.
* **Frame > 16 bytes** (`awox_protocol.cpp:29-42`): 16 encrypted bytes + plaintext
  tail, per §6.
* **Re-auth on reconnect with backoff** (`awox_client.cpp:111-150`): every
  `connectAndAuthenticate()` generates a fresh session random and re-derives the key
  (§10: "session keys die with the link"); backoff 1 s → 2 s → … → 30 s cap, reset to
  1 s on success; on `0x0E` (`auth_failed_`) it goes straight to the slow cadence
  instead of hammering the lamp.
* **Auth handshake error handling**: semaphore drained before each attempt
  (`awox_client.cpp:207`), 8 s timeout → disconnect → retry; `0x0D`/`0x0E` parsed
  from the `…1914` notification (`awox_client.cpp:394-407`).
* **Keep-alive**: no dedicated heartbeat; 60 s status poll doubles as keep-alive
  (`awox_client.cpp:137-141`) — matches §5 step 8 / README.
* **MTU**: `NimBLEDevice::setMTU(64)` + `connect(..., exchangeMTU=true)`
  (`awox_client.cpp:80, 169`) — best-effort MTU 64 after connect, §5 step 6. All
  frames used (17-20 bytes) fit MTU 23 anyway, so `time_with_timezone` (0x29) not
  being implemented is fine — the firmware uses the universally-supported `0x30`.
* **Threading**: single BLE worker task pinned to core 0 (`awox_client.cpp:87-91`);
  HTTP handlers never touch GATT, only `enqueue()` (mutex, 100 ms take timeout,
  16-deep cap, `awox_client.cpp:94-105`); the state store guards every access with
  its own mutex including the `get()` snapshot (`awox_state.cpp:17-24`), so the
  NimBLE host task (which runs `handleStatusBlock`) and the loopTask HTTP handlers
  never race on lamp state.
* **Buffer safety**: no stack buffers sized from wire data; `handleStatus` uses a
  fixed 512-byte `snprintf` buffer that comfortably fits its format string
  (`http_server.cpp:100-113`); `parse_state_block` bounds-checks before indexing;
  `credential_mask` and `build_auth_packet` write into fixed 16/17-byte outputs.
  `command_queue_` is capped, `erase(begin())` is O(16) worst case.
* **Reconnect lifecycle**: on connect failure the client is deleted and nulled
  (`awox_client.cpp:170-173`); on later-stage failures it is disconnected and reused
  with `deleteAttributes=true` (fresh discovery per connection). NimBLE-Arduino 2.x
  does *not* self-delete clients by default, so the retained `client_` is safe.
* **HTTP/JSON API shape** (`http_server.cpp`, README): routes, bodies, validation
  ranges (0-100 %, 0-360°, 153-454 mireds), `{"ok":true|false,"error":…}` on 200,
  `{"error":…}` on 400, 404 handler — all match `firmware/README.md` and the
  documented JSON field list of `GET /api/status`.
* **Build instructions** (`firmware/README.md`): FQBN, `huge_app` partition,
  `DebugLevel=info` and the `NimBLE-Arduino` library dependency are all consistent
  with the code. The claim that the default partition is too small is plausible
  (WiFi + NimBLE + logging), and huge_app sidesteps it.

---

## Critical issues

### C1 — The ≥120 ms write-spacing rule is violated deterministically; `last_write_ms_` is not maintained by `sendFrame()`

* **Where:** `firmware/src/awox_client.cpp:236-237` (`sendTimeSync(); sendStatusQuery();`
  back-to-back after auth), `awox_client.cpp:333-356` (`sendStatusQuery`/`sendFrame`
  never update `last_write_ms_`), `awox_client.cpp:246` (gap check reads the stale
  value).
* **What happens:** `last_write_ms_` is assigned in exactly one place — `pumpQueue()`
  after dequeuing a *command* (`awox_client.cpp:256`). Query writes are invisible to
  it. Consequently:
  1. On **every** connect, the auth success path issues the time-sync write and the
     status-query write with ~0 ms between them (`awox_client.cpp:236-237`), and the
     first queued command can follow within milliseconds too (its gap check at
     `:246` sees `last_write_ms_ == 0`).
  2. When the 60 s keep-alive poll fires (`:137-141`) while commands are queued, the
     poll write is not accounted for and the next command can be written < 120 ms
     after it.
  §5 states the app keeps **≥120 ms between two writes** — the whole premise of the
  protocol doc is that the lamp *silently drops* writes that arrive too fast. The
  post-auth burst and any command that races the poll are therefore exposed to
  silent loss, which also poisons the optimistic state in the store (see M1).
* **Suggested fix:** move the bookkeeping into the write path — at the top (or end)
  of `sendFrame()` set `last_write_ms_ = millis();`, and insert
  `vTaskDelay(pdMS_TO_TICKS(MIN_WRITE_GAP_MS));` between the post-auth time sync and
  status query (or make `sendStatusQuery()` itself wait until
  `millis() - last_write_ms_ >= MIN_WRITE_GAP_MS`). With that single change, the
  check in `pumpQueue()` becomes correct for all writers.

---

## Major issues

### M1 — The documented post-command status query is dead code; it can never fire

* **Where:** `firmware/src/awox_client.cpp:255-266`.
* **What happens:** `last_write_ms_ = millis();` is executed at `:256`, and the very
  next statement tests `millis() - last_write_ms_ >= MIN_WRITE_GAP_MS` (`:262`) —
  i.e. `now - now >= 120`, which is always false. The "explicit status query ≥120 ms
  after each command so `/api/status` converges even if the push is lost"
  (README.md:117-120 and the comment at `:258-260`) is therefore never sent. If a
  status push is lost, `/api/state` keeps stale (and possibly wrong, see M2) values
  for up to `STATUS_POLL_MS` = 60 s.
* **Suggested fix:** schedule the follow-up query instead of testing synchronously,
  e.g. remember `pending_query_at_ = millis() + MIN_WRITE_GAP_MS;` after a command
  and, in the service loop, `if (pending_query_at_ && millis() >= pending_query_at_)
  { sendStatusQuery(); pending_query_at_ = 0; }` (combined with the C1 fix).

### M2 — Time sync double-applies the UTC offset when `TZ_OFFSET_SEC ≠ 0`

* **Where:** `firmware/firmware.ino:42` (`configTime(TZ_OFFSET_SEC, 0, NTP_SERVER)`)
  and `firmware/src/awox_client.cpp:341-346`.
* **What happens:** with a non-zero `configTime` GMT offset, Arduino's `time()`
  returns *local* time. `sendTimeSync()` then computes
  `seconds = now - kEpoch2000` — which is now **UTC + TZ_OFFSET_SEC** — and *also*
  passes `TZ_OFFSET_SEC` as the lamp's `utc_offset` argument (the lamp applies it
  itself per §7.1). The lamp's clock ends up off by `TZ_OFFSET_SEC` (applied twice),
  which shifts any stored schedules. `config.h:54` explicitly invites the user to set
  this ("your UTC offset in seconds"), so it will bite in real installations; with
  the shipped default `0` the bug is latent.
* **Suggested fix:** make the seconds strictly UTC, e.g. call
  `configTime(0, 0, NTP_SERVER)` and keep `TZ_OFFSET_SEC` purely as the `utc_offset`
  argument to `build_time_query`, or compute
  `seconds = time(nullptr) - kEpoch2000 - TZ_OFFSET_SEC`. Also update
  `firmware.ino:42`'s comment, which currently implies the offset is applied twice
  legitimately.

---

## Minor issues

1. **Return value of the `…1914` subscribe is ignored** — `awox_client.cpp:198`
   (`ch_pair_->subscribe(true, ...)` without checking). If it fails, every
   authentication times out after 8 s and the client loops reconnecting forever with
   no logged root cause. Fix: check it like the `…1911` subscribe at `:193-197` and
   bail out with `log_e` on failure.
2. **`0x0D/0x0E` are only handled on the notify path** — `awox_client.cpp:394-407`.
   Spec §10 notes some firmware answers a *read* of `…1914` with the auth response
   ("handle 0x0D/0x0E from both notification and read-result paths"). Add an
   `onRead`/read-result handling (or at least a documented limitation), otherwise
   auth on such lamps always times out. Similarly, the §10-recommended fallback
   "on `0x0E`, reset the password to the default `1234` and retry" is only logged,
   never tried (`awox_client.cpp:117-123`) — acceptable as a deliberate deviation,
   but it should be listed in the README's behaviour notes.
3. **Cross-task race window on `auth_ok_` / `session_key_`** — the NimBLE host task
   sets `auth_ok_ = true` (`awox_client.cpp:399`) *before* the worker task has
   computed `session_key_` (`:228-229`, after the semaphore). A `…1911` notification
   arriving in that window is decrypted with a zeroed key (`:411-415`) — benign today
   (`parse_state_block` then rejects the garbage), but it is a genuine data race and
   would misbehave if the address check were ever relaxed. Fix: pass the key via a
   critical section, or set `auth_ok_ = true` in the worker *after*
   `compute_session_key()` and have the callback only deliver `response_random_`.
4. **Optimistic state is applied even when the command never reaches the lamp** —
   HTTP handlers mutate the store before knowing whether `enqueue()` succeeded
   (`http_server.cpp:123, 137, 156, 182, 197` — on `{"ok":false,"error":"queue
   full"}` the reported state is still flipped), and `sendCommand()` sets the state
   before the GATT write result is known (`awox_client.cpp:281, 290, 300-301,
   311-312, 321`), so a failed write leaves `/api/status` wrong for up to 60 s.
   Fix: only apply the optimistic update after `enqueue()` returns true, and have
   `sendCommand()` apply it after `sendFrame()` reports success (or revert on
   failure).
5. **Legacy 17-byte notifications are dropped entirely** — `parse_state_block`
   requires `block.size() >= 18` (`awox_protocol.cpp:223`), so the older
   `da/c`-style 17-byte notifications with a 5-byte state block at `D[12:17]` (§8)
   are rejected and such lamps never update `/api/status`. Fine for Connect-Z
   (20-byte frames), but a one-line fallback (`if (block.size() >= 17) { … parse
   flags/brightness at [12]/[13] … }`) would cover both generations.
6. **Fragile JSON extraction** — `jsonValue()` finds the *first* occurrence of
   `"key"` anywhere in the body (`http_server.cpp:33-47`), so a body like
   `{"msg":"turn \"on\"","on":true}` mis-parses; and `isspace(body[i])` /
   `isalnum(body[j])` are called with plain `char` (`:40-43`), which is UB for
   negative values on targets where `char` is signed (ESP32's `char` is unsigned, so
   it works there — but cast to `unsigned char` for hygiene). Fix: require the
   `"`-prefixed, `:`-followed match (skip matches where the preceding non-space char
   isn't `{` or `,`), and cast the ctype arguments.
7. **BLE worker stack is tight and unmonitored** — 6144 bytes for a task that does
   service discovery, `std::vector` building, AES key schedule and `log_i`
   formatting (`awox_client.cpp:87-91`). Probably OK, but there is no
   `uxTaskGetStackHighWaterMark` logging to notice erosion (e.g. after enabling
   `DebugLevel=debug`). Also, the adjacent comments ("loop/WiFi on core 1",
   `firmware.ino:62`, `awox_client.cpp:91`) are inaccurate — the WiFi/TCP tasks
   also run pinned to core 0 — harmless, but worth correcting. Fix: log the
   high-water mark periodically; fix the comments.
8. **Scenes and colour sequences from spec §7 are not implemented** — no `0x0005`
   scene on/off, no colour-sequence start/stop (`awox_client.h:19-26` only defines
   Power/Brightness/Colour/WhiteTemp/Candle/Refresh). If intentionally out of scope,
   say so in `firmware/README.md`; the `CmdType` enum makes adding them a ~15-line
   change following the `WhiteTemp` template (`awox_client.cpp:304-313`).

---

## Recommendations

1. **Pin the toolchain versions** in `firmware/README.md` (e.g.
   `arduino-cli core install esp32:esp32@3.x.x` and
   `arduino-cli lib install NimBLE-Arduino@2.1.x`). The code compiles against the
   current core 3.x / NimBLE-Arduino 2.x (verified: `mbedtls/port/include/aes/esp_aes.h`
   exists and is on the include path; the 4-arg `NimBLEClient::connect` matches 2.1.0),
   but on esp32 core 2.x (IDF 4.4) the AES include path has no `aes/` subdir, and
   NimBLE-Arduino 1.x has a different `connect()` signature — both would fail to
   build. A pin turns "works today" into "works reproducibly".
2. **Centralise write timing** as per C1 (one `last_write_ms_ = millis();` in
   `sendFrame()` + a small `waitWriteGap()` helper), which also fixes M1 for free.
3. **Expose write/auth failures in `/api/status`** (e.g. `last_error`,
   `write_failures`, `auth_failures` counters in `LampState`). Right now a lamp that
   silently drops writes or rejects credentials looks identical to a connected one
   between polls; the log-only handling (`awox_client.cpp:354-355`) is invisible to
   anything polling the API.
4. **Consider HTTP auth** — the REST API has no token (anyone on the LAN can control
   the lamp). Even a fixed bearer token from `config.h` checked in a small wrapper
   around the POST handlers would do.
5. **Extend the host tests to the decrypt direction** — `test_protocol.cpp:34`
   asserts `mode == 1` in the `esp_aes_crypt_ecb` stub, so `att_decrypt` and
   `decrypt_status_notification`/`parse_state_block` are only covered by the
   hand-built synthetic block (case 6), not round-tripped through a real
   encrypt→decrypt cycle. A round-trip test would have caught, e.g., a wrong tail
   offset in `decrypt_status_notification`.
6. **Optional protocol completeness** (only if needed): implement `time_with_timezone`
   (opcode `0x29`, §7.1) ahead of `0x30` with `0x30` as fallback, the `0x0E`
   → default-password fallback (§10), and the group-destination flag path is already
   correct but untested from the API — a `/api/scene` endpoint would be its first
   user.

---

## Verification notes

* `scripts/protocol_check.py` — run, **passes** (frame builders match the reference
  implementation byte-for-byte).
* `firmware/test` host tests — compiled and run in the devshell, **all pass**
  (NIST SP 800-38A AES vector + frame/auth/state-block shapes).
* Full `arduino-cli compile` intentionally not run; buildability was verified by
  static analysis of the API usage against NimBLE-Arduino 2.1.0 headers and the
  arduino-esp32 (IDF 5.1) SDK include tree as described in the Summary.
