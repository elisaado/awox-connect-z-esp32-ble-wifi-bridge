# Host-side protocol tests

`test_protocol.cpp` exercises the frame builders and crypto wrapper from
`../src/awox_protocol.cpp` on the host (AES verified against a NIST
known-answer vector via a stub of the ESP32 `esp_aes` API):

```
nix develop -c bash -c '
  cd firmware/test
  g++ -std=c++17 -I../src -Iesp_stub test_protocol.cpp aes_ref.cpp \
      ../src/awox_protocol.cpp -o test_protocol && ./test_protocol
  rm -f test_protocol'
```

Not compiled into the firmware; the `esp_stub/` header only exists for the
host build.
