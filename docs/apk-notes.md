# Where things are in the APK

Decompiled with `jadx --show-bad-code -d apk/jadx-out apk/awox.apk` and
`apktool d -f -o apk/apktool-out apk/awox.apk` (see `flake.nix` devshell).

APK: `com.awox.homecontrol` v1.14.11 (antisplit), 48.5 MB, 2 dex files, ~7900 classes.

## Key files

* `apk/jadx-out/sources/g9/j.java` — **ZigbeeMeshController**, the Connect-Z over BLE driver
  (auth handshake `q()`, response parsing `e()`, command write `T()`, frame encryption `H()`).
* `apk/jadx-out/sources/g9/c.java` — command registry + frame builders + CRC8.
* `apk/jadx-out/sources/i9/*.java` — one class per command (see table in protocol.md §11).
* `apk/jadx-out/sources/j9/*.java` — dual-light commands, cluster `0xFF52`.
* `apk/jadx-out/sources/f9/e.java` — legacy Telink protocol helpers (auth packet `g()`,
  legacy 20-byte header `h()`), GATT UUIDs.
* `apk/jadx-out/sources/f9/f.java` — legacy Telink driver (`0x60 0x01` framing, status
  opcode `0xDB`); this is the "BLE mesh" driver that does NOT work on Connect-Z.
* `apk/jadx-out/sources/h9/*.java` — password strategies; `h9.a` derives the SHA-256-based
  secure password, `h9.e` reads `zigbee_mesh_password` from prefs, default `"1234"`.
* `apk/jadx-out/sources/com/awox/core/util/MeshCredentialsUtils.java` — preference keys
  (`zigbee_mesh_name`, `zigbee_mesh_password`, `zigbee_long_term_key`, …).
* `apk/jadx-out/sources/com/awox/core/crypto/TelinkNative.java` — JNI wrapper;
  `lib/arm64-v8a/libCryptoUtil-lib.so` implements
  `aes_att_encryption(key, value) = reverse(AES128-ECB(reverse(key), reverse(value)))`
  (verified by disassembling the .so; AES-128 S-box present, single-block ECB, full 16-byte
  reversals on key, input and output).
* `apk/jadx-out/sources/n7/k.java`, `n7/l.java`, `da/b.java`, `da/c.java`, `da/d.java`,
  `da/e.java` — status block decoding.
* `apk/jadx-out/sources/n7/a.java`, `n7/f.java`, `n7/h..l` — advertisement parsing.

Note: the task description mentioned `h9.i` as the location of the Connect-Z commands; in
this build the obfuscation mapping differs slightly — the equivalent registry lives in
`g9.c` + `i9.*`/`j9.*` (the `h9` package holds only the credential strategy classes).
