# Vesta Binary Fixtures (v1)

Deterministic golden binary fixtures for WAL format v1, client wire protocol v1, and snapshot format v1.

- Spec anchors: `docs/spec.md#wal-format-v1`, `docs/spec.md#client-wire-protocol-v1`, `docs/spec.md#snapshot-and-recovery`.
- Generator: `tests/fixtures/gen.py` (Python stdlib `struct` + pure-Python table CRC32C).
- Verify byte equality: `python3 tests/fixtures/gen.py --check`

## Conventions

- **On-disk integers (WAL, Snapshot):** unsigned little-endian.
- **Wire integers (Client frames):** unsigned big-endian.
- **CRC32C:** Castagnoli reflected polynomial `0x82F63B78`, initial `0xFFFFFFFF`, final XOR `0xFFFFFFFF` (`crc32c(b"123456789") == 0xE3069283`), serialized as u32 little-endian.
- **JSON conventions:** compact UTF-8, u64 values as canonical decimal strings (`"0"`, `"1"`, ...), byte values as standard padded base64 (`"hello"` -> `"aGVsbG8="`), UUIDs and wire operation IDs as 32 lowercase hex digits.

---

## 1. `wal/seg_header_v1.bin` (48 bytes)

WAL segment header for store UUID `000102030405060708090a0b0c0d0e0f`, `first_seq = 1`, `epoch = 1`.

| Offset | Size | Field | Value |
|---:|---:|---|---|
| 0 | 8 | Magic | `VESTAWAL` (`56 45 53 54 41 57 41 4c`) |
| 8 | 2 | Format version | `1` (`01 00`) |
| 10 | 2 | Header length | `48` (`30 00`) |
| 12 | 16 | Store UUID | `00 01 02 03 04 05 06 07 08 09 0a 0b 0c 0d 0e 0f` |
| 28 | 8 | First sequence | `1` (`01 00 00 00 00 00 00 00`) |
| 36 | 8 | Segment epoch | `1` (`01 00 00 00 00 00 00 00`) |
| 44 | 4 | Header CRC32C (bytes 0..43) | `0xd2977f20` (`20 7f 97 d2`) |

```text
0000: 56 45 53 54 41 57 41 4c 01 00 30 00 00 01 02 03
0010: 04 05 06 07 08 09 0a 0b 0c 0d 0e 0f 01 00 00 00
0020: 00 00 00 00 01 00 00 00 00 00 00 00 20 7f 97 d2
```

---

## 2. `wal/record_create.bin` (254 bytes)

Standalone WAL record for `CREATE` of session `s1` in tenant `t1` (`seq = 1`, `epoch = 1`, `op_id = 0x11 * 16`).

- Wire JSON used for `req_sha256`:
  ```json
  {"op":"CREATE","session_id":"s1","expected_version":"0","operation_id":"11111111111111111111111111111111"}
  ```
- Verbatim record JSON payload (202 bytes):
  ```json
  {"k":"create","tenant":"t1","session":"s1","pre_version":"0","post_version":"1","updated_at":"1700000000000","changes":[],"req_sha256":"c496aafbd7171e550615c9b8ff80bc7992b5a739e6a759c8c71ea700b26baa3b"}
  ```

| Offset | Size | Field | Value |
|---:|---:|---|---|
| 0 | 4 | Magic | `VREC` (`56 52 45 43`) |
| 4 | 2 | Format version | `1` (`01 00`) |
| 6 | 2 | Kind | `1` session mutation (`01 00`) |
| 8 | 4 | Total size | `254` (`fe 00 00 00`, `52 + 202`) |
| 12 | 8 | Epoch | `1` (`01 00 00 00 00 00 00 00`) |
| 20 | 8 | Sequence | `1` (`01 00 00 00 00 00 00 00`) |
| 28 | 16 | Operation ID | `11` x 16 |
| 44 | 4 | Header CRC32C (bytes 0..43) | `0x388fbc40` (`40 bc 8f 38`) |
| 48 | 202 | Payload | UTF-8 JSON above |
| 250 | 4 | Trailing CRC32C (bytes 0..249) | `0xb63080fa` (`fa 80 30 b6`) |

```text
0000: 56 52 45 43 01 00 01 00 fe 00 00 00 01 00 00 00
0010: 00 00 00 00 01 00 00 00 00 00 00 00 11 11 11 11
0020: 11 11 11 11 11 11 11 11 11 11 11 11 40 bc 8f 38
0030: 7b 22 6b 22 3a 22 63 72 65 61 74 65 22 2c 22 74
0040: 65 6e 61 6e 74 22 3a 22 74 31 22 2c 22 73 65 73
0050: 73 69 6f 6e 22 3a 22 73 31 22 2c 22 70 72 65 5f
0060: 76 65 72 73 69 6f 6e 22 3a 22 30 22 2c 22 70 6f
0070: 73 74 5f 76 65 72 73 69 6f 6e 22 3a 22 31 22 2c
0080: 22 75 70 64 61 74 65 64 5f 61 74 22 3a 22 31 37
0090: 30 30 30 30 30 30 30 30 30 30 30 22 2c 22 63 68
00a0: 61 6e 67 65 73 22 3a 5b 5d 2c 22 72 65 71 5f 73
00b0: 68 61 32 35 36 22 3a 22 63 34 39 36 61 61 66 62
00c0: 64 37 31 37 31 65 35 35 30 36 31 35 63 39 62 38
00d0: 66 66 38 30 62 63 37 39 39 32 62 35 61 37 33 39
00e0: 65 36 61 37 35 39 63 38 63 37 31 65 61 37 30 30
00f0: 62 32 36 62 61 61 33 62 22 7d fa 80 30 b6
```

---

## 3. `wal/two_records.bin` (601 bytes)

Complete WAL segment (`1.wal`) containing:
- Bytes `0..47` (48 B): `wal/seg_header_v1.bin` (`first_seq = 1`, `epoch = 1`)
- Bytes `48..301` (254 B): `wal/record_create.bin` (`seq = 1`, `CREATE s1`)
- Bytes `302..600` (299 B): Record 2 (`seq = 2`, `epoch = 1`, `op_id = 0x22 * 16`, `COMMIT s1` setting `k1 = b"hello"`)

Record 2 details:
- `req_sha256` matches the exact JSON body of `frames/commit_req.bin`.
- Verbatim record 2 JSON payload (247 bytes):
  ```json
  {"k":"commit","tenant":"t1","session":"s1","pre_version":"1","post_version":"2","updated_at":"1700000001000","changes":[{"kind":"set","key":"k1","inline":"aGVsbG8="}],"req_sha256":"50af9efb1c2a25d401f97251bc2d15947df9f9f2591b8db0486ebdde14ac838c"}
  ```
- Record 2 total size: `299` (`2b 01 00 00`, `52 + 247`)
- Record 2 header CRC32C (record bytes 0..43): `0xcee3c542` (`42 c5 e3 ce`)
- Record 2 trailing CRC32C (record bytes 0..294): `0x5ff83294` (`94 32 f8 5f`)

```text
0000: 56 45 53 54 41 57 41 4c 01 00 30 00 00 01 02 03
0010: 04 05 06 07 08 09 0a 0b 0c 0d 0e 0f 01 00 00 00
0020: 00 00 00 00 01 00 00 00 00 00 00 00 20 7f 97 d2
0030: 56 52 45 43 01 00 01 00 fe 00 00 00 01 00 00 00
0040: 00 00 00 00 01 00 00 00 00 00 00 00 11 11 11 11
0050: 11 11 11 11 11 11 11 11 11 11 11 11 40 bc 8f 38
0060: 7b 22 6b 22 3a 22 63 72 65 61 74 65 22 2c 22 74
0070: 65 6e 61 6e 74 22 3a 22 74 31 22 2c 22 73 65 73
0080: 73 69 6f 6e 22 3a 22 73 31 22 2c 22 70 72 65 5f
0090: 76 65 72 73 69 6f 6e 22 3a 22 30 22 2c 22 70 6f
00a0: 73 74 5f 76 65 72 73 69 6f 6e 22 3a 22 31 22 2c
00b0: 22 75 70 64 61 74 65 64 5f 61 74 22 3a 22 31 37
00c0: 30 30 30 30 30 30 30 30 30 30 30 22 2c 22 63 68
00d0: 61 6e 67 65 73 22 3a 5b 5d 2c 22 72 65 71 5f 73
00e0: 68 61 32 35 36 22 3a 22 63 34 39 36 61 61 66 62
00f0: 64 37 31 37 31 65 35 35 30 36 31 35 63 39 62 38
0100: 66 66 38 30 62 63 37 39 39 32 62 35 61 37 33 39
0110: 65 36 61 37 35 39 63 38 63 37 31 65 61 37 30 30
0120: 62 32 36 62 61 61 33 62 22 7d fa 80 30 b6 56 52
0130: 45 43 01 00 01 00 2b 01 00 00 01 00 00 00 00 00
0140: 00 00 02 00 00 00 00 00 00 00 22 22 22 22 22 22
0150: 22 22 22 22 22 22 22 22 22 22 42 c5 e3 ce 7b 22
0160: 6b 22 3a 22 63 6f 6d 6d 69 74 22 2c 22 74 65 6e
0170: 61 6e 74 22 3a 22 74 31 22 2c 22 73 65 73 73 69
0180: 6f 6e 22 3a 22 73 31 22 2c 22 70 72 65 5f 76 65
0190: 72 73 69 6f 6e 22 3a 22 31 22 2c 22 70 6f 73 74
01a0: 5f 76 65 72 73 69 6f 6e 22 3a 22 32 22 2c 22 75
01b0: 70 64 61 74 65 64 5f 61 74 22 3a 22 31 37 30 30
01c0: 30 30 30 30 30 31 30 30 30 22 2c 22 63 68 61 6e
01d0: 67 65 73 22 3a 5b 7b 22 6b 69 6e 64 22 3a 22 73
01e0: 65 74 22 2c 22 6b 65 79 22 3a 22 6b 31 22 2c 22
01f0: 69 6e 6c 69 6e 65 22 3a 22 61 47 56 73 62 47 38
0200: 3d 22 7d 5d 2c 22 72 65 71 5f 73 68 61 32 35 36
0210: 22 3a 22 35 30 61 66 39 65 66 62 31 63 32 61 32
0220: 35 64 34 30 31 66 39 37 32 35 31 62 63 32 64 31
0230: 35 39 34 37 64 66 39 66 39 66 32 35 39 31 62 38
0240: 64 62 30 34 38 36 65 62 64 64 65 31 34 61 63 38
0250: 33 38 63 22 7d 94 32 f8 5f
```

---

## 4. `frames/auth_req.bin` (70 bytes)

Client wire v1 request frame (`kind = 1`, `request_id = 1`) for `AUTH`.

- Verbatim JSON body (56 bytes):
  ```json
  {"op":"AUTH","tenant_id":"t1","token":"secret-token-t1"}
  ```

| Offset | Size | Field | Value |
|---:|---:|---|---|
| 0 | 4 | Body length (u32 BE) | `56` (`00 00 00 38`) |
| 4 | 1 | Protocol version (u8) | `1` (`01`) |
| 5 | 1 | Kind (u8) | `1` request (`01`) |
| 6 | 8 | Request ID (u64 BE) | `1` (`00 00 00 00 00 00 00 01`) |
| 14 | 56 | Body | UTF-8 JSON above |

```text
0000: 00 00 00 38 01 01 00 00 00 00 00 00 00 01 7b 22
0010: 6f 70 22 3a 22 41 55 54 48 22 2c 22 74 65 6e 61
0020: 6e 74 5f 69 64 22 3a 22 74 31 22 2c 22 74 6f 6b
0030: 65 6e 22 3a 22 73 65 63 72 65 74 2d 74 6f 6b 65
0040: 6e 2d 74 31 22 7d
```

---

## 5. `frames/commit_req.bin` (177 bytes)

Client wire v1 request frame (`kind = 1`, `request_id = 2`) for `COMMIT` (`op_id = 0x22 * 16`, `set k1 = "hello"`).

- Verbatim JSON body (163 bytes):
  ```json
  {"op":"COMMIT","session_id":"s1","expected_version":"1","operation_id":"22222222222222222222222222222222","patches":[{"kind":"set","key":"k1","value":"aGVsbG8="}]}
  ```

| Offset | Size | Field | Value |
|---:|---:|---|---|
| 0 | 4 | Body length (u32 BE) | `163` (`00 00 00 a3`) |
| 4 | 1 | Protocol version (u8) | `1` (`01`) |
| 5 | 1 | Kind (u8) | `1` request (`01`) |
| 6 | 8 | Request ID (u64 BE) | `2` (`00 00 00 00 00 00 00 02`) |
| 14 | 163 | Body | UTF-8 JSON above |

```text
0000: 00 00 00 a3 01 01 00 00 00 00 00 00 00 02 7b 22
0010: 6f 70 22 3a 22 43 4f 4d 4d 49 54 22 2c 22 73 65
0020: 73 73 69 6f 6e 5f 69 64 22 3a 22 73 31 22 2c 22
0030: 65 78 70 65 63 74 65 64 5f 76 65 72 73 69 6f 6e
0040: 22 3a 22 31 22 2c 22 6f 70 65 72 61 74 69 6f 6e
0050: 5f 69 64 22 3a 22 32 32 32 32 32 32 32 32 32 32
0060: 32 32 32 32 32 32 32 32 32 32 32 32 32 32 32 32
0070: 32 32 32 32 32 32 22 2c 22 70 61 74 63 68 65 73
0080: 22 3a 5b 7b 22 6b 69 6e 64 22 3a 22 73 65 74 22
0090: 2c 22 6b 65 79 22 3a 22 6b 31 22 2c 22 76 61 6c
00a0: 75 65 22 3a 22 61 47 56 73 62 47 38 3d 22 7d 5d
00b0: 7d
```

---

## 6. `frames/err_version_conflict.bin` (115 bytes)

Client wire v1 response frame (`kind = 2`, `request_id = 2`) for `VERSION_CONFLICT` with `current_version = "2"`.

- Verbatim JSON body (101 bytes):
  ```json
  {"status":"VERSION_CONFLICT","current_version":"2","message":"expected version 1, current version 2"}
  ```

| Offset | Size | Field | Value |
|---:|---:|---|---|
| 0 | 4 | Body length (u32 BE) | `101` (`00 00 00 65`) |
| 4 | 1 | Protocol version (u8) | `1` (`01`) |
| 5 | 1 | Kind (u8) | `2` response (`02`) |
| 6 | 8 | Request ID (u64 BE) | `2` (`00 00 00 00 00 00 00 02`) |
| 14 | 101 | Body | UTF-8 JSON above |

```text
0000: 00 00 00 65 01 02 00 00 00 00 00 00 00 02 7b 22
0010: 73 74 61 74 75 73 22 3a 22 56 45 52 53 49 4f 4e
0020: 5f 43 4f 4e 46 4c 49 43 54 22 2c 22 63 75 72 72
0030: 65 6e 74 5f 76 65 72 73 69 6f 6e 22 3a 22 32 22
0040: 2c 22 6d 65 73 73 61 67 65 22 3a 22 65 78 70 65
0050: 63 74 65 64 20 76 65 72 73 69 6f 6e 20 31 2c 20
0060: 63 75 72 72 65 6e 74 20 76 65 72 73 69 6f 6e 20
0070: 32 22 7d
```

---

## 7. `snapshot/empty_v1.bin` (191 bytes)

Empty snapshot v1 at `cut_seq = 0`, `epoch = 1` for store UUID `000102030405060708090a0b0c0d0e0f`.

- Verbatim JSON body (169 bytes):
  ```json
  {"store_uuid":"000102030405060708090a0b0c0d0e0f","cut_seq":"0","epoch":"1","replay_settings":{"k":"8","retry_horizon":"1024"},"sessions":[],"tombstones":[],"retries":[]}
  ```

| Offset | Size | Field | Value |
|---:|---:|---|---|
| 0 | 8 | Magic | `VESTASNP` (`56 45 53 54 41 53 4e 50`) |
| 8 | 2 | Version (u16 LE) | `1` (`01 00`) |
| 10 | 8 | Body length (u64 LE) | `169` (`a9 00 00 00 00 00 00 00`) |
| 18 | 169 | Body | UTF-8 JSON above |
| 187 | 4 | Trailing CRC32C (bytes 0..186) | `0xae1cc267` (`67 c2 1c ae`) |

```text
0000: 56 45 53 54 41 53 4e 50 01 00 a9 00 00 00 00 00
0010: 00 00 7b 22 73 74 6f 72 65 5f 75 75 69 64 22 3a
0020: 22 30 30 30 31 30 32 30 33 30 34 30 35 30 36 30
0030: 37 30 38 30 39 30 61 30 62 30 63 30 64 30 65 30
0040: 66 22 2c 22 63 75 74 5f 73 65 71 22 3a 22 30 22
0050: 2c 22 65 70 6f 63 68 22 3a 22 31 22 2c 22 72 65
0060: 70 6c 61 79 5f 73 65 74 74 69 6e 67 73 22 3a 7b
0070: 22 6b 22 3a 22 38 22 2c 22 72 65 74 72 79 5f 68
0080: 6f 72 69 7a 6f 6e 22 3a 22 31 30 32 34 22 7d 2c
0090: 22 73 65 73 73 69 6f 6e 73 22 3a 5b 5d 2c 22 74
00a0: 6f 6d 62 73 74 6f 6e 65 73 22 3a 5b 5d 2c 22 72
00b0: 65 74 72 69 65 73 22 3a 5b 5d 7d 67 c2 1c ae
```
