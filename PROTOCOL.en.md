# Protocol Specification (`dive-yue-hid`)

Overview of the BLE services, HID reports, AdvLink commands, absolute touch, `utype`, and `advp_pair` relay provided by the Side Yue board firmware (`dive-yue-hid`). Japanese original: [PROTOCOL.md](PROTOCOL.md).

---

## 1. BLE GATT services

### 1.1 BLE HID service (`0x1812`)

Report Protocol only (HID 1.11). Five reports (Report IDs 1–5) are published in one Report Map (`0x2A4B`).

| Report ID | Kind | Usage Page / Usage | Payload length | Purpose |
|---|---|---|---|---|
| `1` | Mouse (Input) | Generic Desktop (`0x01`) / Mouse (`0x02`) | 5 B (buttons, dx, dy, wheel, pan) | AssistiveTouch relative pointer |
| `2` | Keyboard (Input / Output) | Generic Desktop (`0x01`) / Keyboard (`0x06`) | Input 8 B / Output 1 B (LED) | ASCII input and shortcut keys |
| `3` | Consumer Control (Input) | Consumer (`0x0C`) / Consumer Control (`0x01`) | 2 B (16-bit usage, `0x0000..0x03FF`) | AC Home (`0x0223`), media play/pause/next/previous, volume/mute, brightness, `eject` (`0x00B8`) |
| `4` | Touch Screen Digitizer (Input) | Digitizer (`0x0D`) / Touch Screen (`0x04`) | 7 B (tip/pad, contactId, x:u16, y:u16, contactCount) | Absolute-coordinate touch (`0..10000`) |
| `5` | Unicode Keyboard (Input) | Unicode (`0x10`) inside Generic Desktop (`0x01`) Keyboard | 2 B (UTF-16 code unit, release with `0x0000`) | Direct input of Japanese, emoji, and similar (`utype`) |

### 1.2 AdvLink command service (`6E400001-A9E8-4B1B-9C39-6D6F8A3C0000`)

| Characteristic UUID | Name | Properties | Description |
|---|---|---|---|
| `6E400001-A9E8-4B1B-9C39-6D6F8A3C0001` | `cmd` | Write / Write No Rsp (encryption required) | Command line from app to board (max 510 bytes) |
| `6E400001-A9E8-4B1B-9C39-6D6F8A3C0002` | `reply` | Notify | Reply lines from board to app, plus `advp_pair` JSON notifications |
| `6E400001-A9E8-4B1B-9C39-6D6F8A3C0003` | `status` | Read (encryption required) / Notify | Board status JSON (guaranteed under 180 bytes) |
| `6E400001-A9E8-4B1B-9C39-6D6F8A3C0005` | `net` | Read / Write (encryption required) | Read triggers pairing (fixed `{"mode":"muse"}`) |

#### `status` JSON format

A read from an unenrolled device returns `{}`. An enrolled device returns the following JSON (max 176 bytes).

```json
{"fw":"0.1.0","proto":2,"board":"xiao-esp32s3","up":123456,"hid":"ok","muse":"app","job":"","ble":{"mtu":512}}
```

- `hid`: `"ok"` (HID reports subscribed) or `"off"`
- `board`: board / chip ID (for example `xiao-esp32s3`, `esp32s3`)
- `muse`: always `"app"` (Muse runs on the iPhone app)
- `ble.mtu`: current ATT MTU
- `bat` (optional): battery level (`0..100` %). Omitted when no ADC is configured, when USB-powered, or when inserting it would exceed the 180-byte status limit.
- `ota` (optional): OTA update state (`"rx"` / `"verifying"` / `"done"` / `"err"`). Omitted while idle or when inserting it would exceed the 180-byte status limit (backward-compatible).

### 1.3 BLE Battery service (`0x180F`, optional)

Exposes the standard GATT Battery Service. Values and notifications are emitted only on boards where `advp_battery_percent()` returns `0..100`.

| Characteristic UUID | Name | Properties | Description |
|---|---|---|---|
| `0x2A19` | Battery Level | Read (encryption required) / Notify | `0..100` (1-byte uint8). Notified on change or every 60 s. On boards without battery sensing (`-1`), Read returns an error and no notifications are sent |

### 1.4 Pairing-relay setup service (`advp_pair`)

Used when relaying the Community Pairing v5 setup service (advertised and accepted only while an `advp_pair` session is active).

- Service UUID: `7fdd3d1c-38ea-46cf-8b46-314ecf5f240c`
- `rx` (Write): `4d593029-28a2-4a6e-a1f0-3c2d5e8f9b01`
- `tx` (Notify / Read): `d75dc4ca-7b2b-4e9c-8f0a-1d2e3f4a5b6c`
- Advertised local name: `MG-dive`

---

## 2. AdvLink text commands

### Framing

- App → board (`cmd`): `<id> <verb> [args]` (`<id>` is 1–11 characters with no spaces)
- Board → app (`reply`): `<id> ok [value]` or `<id> err <reason>`
- Send one command at a time and wait for the reply before the next. The board keeps the last 8 replies, which can be fetched again with `result <id>`.

### Command list

| Command | Action | Notes |
|---|---|---|
| `ping` | Connectivity check | `ok` |
| `pace` | Returns the pacing generation | `ok 3` |
| `battery` / `bat` | Returns the battery level percentage | `ok <0..100>` or `ok -1` (unavailable / USB-powered) |
| `result <id>` | Fetch one of the last 8 replies again | For checking after a timeout |
| `enroll.open [SEC]` | Open a new iPhone enrollment window | `SEC` is `1..120` (default `60`). Enrolled devices only |
| `reset` | Release all buttons, keys, and touch; clear Y-gain remainder | Recommended before and after other commands |
| `home [down]` | Move the pointer to the top-left corner (`down`: bottom-left) | Anchor to a screen edge |
| `move DX DY [SPEED]` | Relative pointer move | `DX, DY` up to `±4000`. Limited to `≤7` units/report and 10 ms spacing to avoid iOS acceleration; Y is scaled by `0.92` with remainder carry |
| `click` | Left click (held 60 ms) | Reply: `ok click <reports>` (`d=<n>` appended on `NOTIFY_TX` failure) |
| `press` / `release` | Left button down / up | Auto-release after 5 seconds of silence if still held |
| `press_for MS` | Hold for the given milliseconds (`1..60000`) then release | — |
| `flick DX DY [SPEED]` | Drag / flick | `DX, DY` up to `±4000`. No Y scaling, to keep speed |
| `scroll WHEEL [PAN]` | Scroll (clamped to `-127..127`) | Sends Mouse Report Wheel (`0x38`) / AC Pan (`0x0238`) |
| `key <combo>` | Key input (for example `escape`, `enter`, `cmd+h`, `cmd+tab`, `cmd+space`, `cmd+f`, `cmd+l`, `ac_home`, `eject`) | Case-insensitive. With modifiers: modifier 20 ms first, main key held 50 ms, main key released 20 ms, then modifier released. Consumer names are held 40 ms. Reply: `ok key <reports>` (`d=<n>` on failure) |
| `consumer <name\|0xHEX>` | Send Consumer Control (`ac_home`, `play_pause`, `next_track`, `prev_track`, `stop`, `vol_up`, `vol_down`, `mute`, `bright_up`, `bright_down`, `eject`, `ac_back`, `ac_search`, or `0x0001..0x03FF`) | Held 40 ms then released. Reply: `ok consumer <reports>` (`d=<n>` on failure) |
| `type <ASCII>` | Type an ASCII string with a US keyboard layout | Send limit 4000 ms. Reply: `ok <typed>` (`d=<n>` on failure) |
| `touch X Y [HOLD_MS]` | Absolute-coordinate tap | `X, Y` are `0..10000`. `HOLD_MS` is `10..5000` (default `100` ms; at 40 ms or more, Tip=1 is resent mid-hold). Reply: `ok touch <reports> <hold_ms>` (`d=<n>` on failure) |
| `touchdown X Y` / `touchmove X Y` / `touchup` | Individual absolute-touch control | For composing drags and long presses. Reply: `ok touch <reports>` |
| `touchswipe X1 Y1 X2 Y2 [MS]` | Absolute-coordinate swipe (about 13 ms spacing, 4–40 interpolated steps, default 260 ms / 20 steps) | `MS` is `40..5000` (default `260` ms). Reply: `ok swipe <reports> <ms>` (`d=<n>` on failure) |
| `utype <hex>` | Unicode direct input as UTF-16LE hex | See section 4 |

### Input completion ACKs and backward compatibility

Input commands append optional metrics after `<id> ok` (older apps ignore extra tokens after `ok`):
- `<reports>`: number of HID reports accepted by the BLE stack
- `d=<n>`: count of failed HID `BLE_GAP_EVENT_NOTIFY_TX` events during the command (for burst drop detection)
- `r=<n>` (`utype`): buffer-pressure retries
- `<elapsed>ms` (`utype`): elapsed send time in milliseconds

### Faster BLE reconnection

After boot or disconnect, the board advertises at a fast **20–30 ms** interval for **60 seconds**, then transitions to a **100–152.5 ms** power-saving interval. Reconnection latency is logged in milliseconds upon reconnect.

---

## 3. Absolute touch (Report ID 4) prerequisites

1. **iOS Accessibility settings (required)**:
   - **Settings > Accessibility > Zoom = On**
   - **Zoom magnification = 1x**
   - If Zoom is off, iOS ignores BLE HID Digitizer reports (Usage Page `0x0D`).
2. **Refresh the pairing cache (required)**:
   - iOS caches the HID Report Map at pairing. After updating from firmware that did not include Report IDs 4/5, Forget This Device in iPhone Bluetooth settings, then pair again.
3. **Coordinate system**:
   - `X` and `Y` are integers in `0..10000` (normalized for portrait; values outside the range are clamped).
4. **Hold time and UISwitch**:
   - Default hold for `touch X Y` is `100 ms`. At 40 ms or more, `Tip Switch = 1` is resent at the midpoint so BLE connection-interval phase does not drop the contact.

---

## 4. `utype` protocol (Report ID 5 / HID Unicode)

Types Japanese, symbols, emoji, and newlines into the focused field without going through the IME or clipboard.

### Format

```text
<id> utype <hex>
Example: 7 utype 533093306b3061306f30   # 「こんにちは」
```

- `<hex>` is a **hex string of UTF-16LE bytes** (no `0x` or spaces, case-insensitive, 4 hex characters = 1 code unit, low byte first. Example: `U+3042` 「あ」 → `4230`).
- **1–120 code units per command** (4–480 hex characters). Split longer text into chunks of 120 code units or fewer, and **do not split in the middle of a surrogate pair** (high `D800..DBFF` + low `DC00..DFFF`).
- **Forbidden code units**: `U+0000`, `U+FEFF` (BOM), `U+007F`, C0 controls other than `Tab(0x09)/LF(0x0A)/CR(0x0D)`, and unpaired surrogates. Use `key` for delete, arrows, and shortcuts.
- The whole argument is validated before any send, so invalid input types nothing.
- Pacing is about 8 ms per code unit (a release is inserted when the same unit repeats), so allow at least 5 seconds of reply timeout for a 120-code-unit chunk.

### Replies

| Reply | Meaning |
|---|---|
| `<id> ok <n> <ms>ms [d=<drop> r=<retry>]` | All `<n>` code units were sent and released (`d`/`r` appended only when drops or retries occurred; backward-compatible with older apps) |
| `<id> err usage: utype <hex utf16le>` | Missing argument or extra token |
| `<id> err utype invalid hex` | Not grouped in 4 characters, or not hex |
| `<id> err utype too long (max 120 code units)` | More than 120 code units |
| `<id> err utype invalid code unit` | Forbidden code unit or invalid surrogate |
| `<id> err Bluetooth HID not paired` | HID not connected or not subscribed |
| `<id> err unicode not subscribed` | Report ID 5 not subscribed (re-pair required) |
| `<id> err utyped <k> of <n>: report failed` | Send failed mid-way (the first `<k>` units were already sent. Check the screen before a simple retry to avoid duplicates) |

---

## 5. `advp_pair` relay protocol (AdvLink JSON)

A stateful protocol that relays binary chunks between an enrolled iPhone (AdvLink connection) and the pairing peer (`PAIR_SVC_UUID` connection).

### Frame format on AdvLink

The enrolled iPhone writes raw JSON (`{...}`) or numbered AdvLink JSON (`<id> {...}`) to the `cmd` characteristic. The board notifies JSON on the `reply` characteristic.

#### App → board (`cmd`)

```json
{"pair":"start"}
{"pair":"stop"}
{"pair":"tx","d":"<RFC4648 base64>"}
```

- `start`: Start the pairing relay (300-second timeout). Begins advertising `MG-dive` and `PAIR_SVC_UUID`.
- `stop`: Stop the relay, disconnect the relay connection, and zero the buffers.
- `tx`: Raw bytes to Notify to the peer (`PAIR_TX_UUID`) (max 512 bytes; also kept as `last_tx` for Read replies).

#### Board → app (`reply`)

```json
{"pair":"state","s":"advertising|connected|subscribed|disconnected"}
{"pair":"rx","d":"<RFC4648 base64>"}
{"pair":"rx","d":"<RFC4648 base64>","c":1}
```

- `state`: Relay session state change.
- `rx`: Raw bytes written by the peer to `PAIR_RX_UUID` (up to 509 bytes at ATT MTU 512), split into **60 bytes or fewer (about 106 bytes of JSON)** to fit the effective AdvLink MTU. Later chunks include `"c":1` (continuation).
- Relay buffers (TX/RX queues, temporary JSON buffer, `last_tx`) are zeroed with `advp_pair_zero()` after use and on stop.

---

## 6. BLE OTA update protocol (AdvLink chunk transfer)

Runs entirely over the existing AdvLink characteristics (`cmd` / `reply` / `status`), leaving the GATT table and HID Report Map unchanged for full backward compatibility with existing apps and iOS pairings.

### Partition layout (4 MB flash)

`nvs` (bonds and enrolled phones) remains **frozen at `0x200000` / `0x10000`** so updates preserve all pairings.

| Name | Type | Offset | Size | Notes |
|---|---|---|---|---|
| `otadata` | data / ota | `0x9000` | `0x2000` | Boot slot selection state |
| `ota_0` | app / ota_0 | `0x10000` | `0x1F0000` | Exact same offset and size as legacy `factory` |
| `nvs` | data / nvs | `0x200000` | `0x10000` | Unchanged (preserves pairings) |
| `ota_1` | app / ota_1 | `0x210000` | `0x1F0000` | Alternating OTA slot |

### Commands (`cmd` characteristic)

| Command | Action | Reply (with `<id>`) |
|---|---|---|
| `ota begin <size> <sha256_hex> <sig_hex>` | Start OTA (`size`: bytes, `sha256_hex`: 64 hex chars, `sig_hex`: ECDSA P-256 raw `r\|\|s` 128 hex chars) | `ok begin <size>` / `err ota <reason>` |
| `ota chunk <offset> <base64>` | Write a sequential chunk at `offset` (max 270 B raw / 360 B base64) | `ok chunk <received>` / `err ota <reason>` |
| `ota finish` | Confirm full size, verify SHA-256 and ECDSA P-256 signature, call `esp_ota_set_boot_partition`, and reboot after 500 ms | `ok done` / `err ota <reason>` |
| `ota abort` | Abort an active OTA session and return to idle | `ok aborted` |
| `ota status` | Query current OTA state | `ok <idle\|rx\|verifying\|done\|err> <received>/<size> <pct>%` |

### Event notifications (`reply` characteristic)

Emitted as unsolicited event lines matching the app build94 receiver format (no `<id>` prefix):

- `ota progress <pct>`: `0..100` (emitted at `0`, every 5%, and `100`)
- `ota done`: verification passed and boot slot switched (reboot follows)
- `ota err <reason>`: failure notification (`unsigned`, `key_unconfigured`, `bad_size`, `bad_hash`, `bad_sig_format`, `seq_mismatch`, `bad_chunk`, `incomplete`, `hash_mismatch`, `bad_sig`, `write_failed`, `end_failed`, `busy`, `not_started`)

### Signature verification, rollback, and key handling

- **Reject unsigned or tampered images**: missing/`none` signatures fail with `unsigned`, SHA-256 mismatches fail with `hash_mismatch`, and invalid ECDSA P-256 signatures fail with `bad_sig`, aborting the OTA handle via `esp_ota_abort()`.
- **Public key placeholder (fail-closed)**: no private key is ever committed to the public repository. `MUSEDIVE_OTA_PUBKEY` in `main/musedive_ota.c` is an all-zero placeholder; OTA updates fail closed with `key_unconfigured` until replaced with the distribution ECDSA P-256 public key.
- **Automatic rollback**: `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y` is enabled. After successful boot initialization, `esp_ota_mark_app_valid_cancel_rollback()` confirms the image; otherwise the bootloader rolls back to the previous slot.

---

## 7. Trust, enrollment, and security model

- **Enrollment limit**: Up to 4 iPhones stored in NVS (namespace `advp`). A fifth replaces the oldest enrollment.
- **First owner**: After flashing, the first iPhone that bonds and subscribes is enrolled automatically.
- **Enrollment window**: For a second or later device, hold BOOT 3–10 seconds (60 seconds), use USB console `>enroll [1..120]`, or send `enroll.open [1..120]` from an enrolled iPhone (one device per opening).
- **Rejecting unenrolled devices**: An unenrolled device that bonds while the window is closed is immediately unbonded and disconnected. Unenrolled connections are disconnected after 30 seconds except when enrollment is possible.
