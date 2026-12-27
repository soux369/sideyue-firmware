# Side Yue Board Firmware (`dive-yue-hid`)

ESP32 board firmware that lets Side Yue (Dive Yue) operate an iPhone over Bluetooth LE.

- **BLE HID (Mouse / Keyboard / Consumer Control / Single-Contact Touch Digitizer / Unicode)**
- **AdvLink command service** (text commands plus JSON pairing relay `advp_pair`)
- **No Wi-Fi, camera, TTS, or Muse SDK runtime** (does not store auth tokens, passwords, or private keys. `build.sh` inspects the link map and detects forbidden components)

> **Disclaimer: unofficial project**
> This firmware is an independent unofficial project. It is **not an official app, firmware, or product of Apple Inc., Meta Platforms, Inc., Seeed Studio, Espressif Systems, or upstream projects such as MuseDive**. Use it at your own risk.

---

## Relationship to Side Yue

- Used together with the **Side Yue** iOS app. The app sends operation commands over BLE (absolute-coordinate touch, relative pointer motion, key input, Unicode direct input `utype`, pairing relay `advp_pair`). The board executes those as BLE HID input to the iPhone and as a GATT relay.
- This repository is the **board firmware only** (source, build settings, host unit tests, and license notices). It does not include the iOS app.
- The default BLE device name is `Dive Yue` (project name `dive-yue-hid`).

---

## Supported boards and chips

The reference board is **Seeed Studio XIAO ESP32S3** (including Sense / Plus). Always attach the antenna.

| Target | Chip | BOOT button | Status LED | Flash USB | Notes |
|---|---|---|---|---|---|
| **`xiao-esp32s3` (recommended reference board)** | ESP32-S3 | GPIO0 | GPIO21 (active low) | Built-in USB (`303a:1001`, no driver needed) | Overlay dedicated to Seeed Studio XIAO ESP32S3 (`boards/sdkconfig.board.xiao-esp32s3`) |
| `esp32s3` | ESP32-S3 | GPIO0 | None | Built-in USB (`303a:1001`) | Generic ESP32-S3 board |
| `esp32c3` | ESP32-C3 | GPIO9 | None | Often built-in USB | Watch antenna performance on small boards |
| `esp32c6` | ESP32-C6 | GPIO9 | None | Built-in USB | Largest image |
| `esp32` | ESP32 (original) | GPIO0 | None | USB-serial adapter (CP210x / CH340, etc.) | Bootloader at `0x1000` |

- ESP32-S2 / ESP32-P4 have no BLE and are not supported.
- All builds use **4 MB flash (DIO mode) and PSRAM off**, and boot on 4 / 8 / 16 MB modules (Octal Flash modules are out of scope).

---

## Build

Use **ESP-IDF v6.0.3** (for example the official `espressif/idf:v6.0.3` container).

```sh
# 1. Load the ESP-IDF environment
. "$IDF_PATH/export.sh"

# 2. Build the XIAO ESP32S3 image
./build.sh xiao-esp32s3

# (generic chips can also be built if needed)
./build.sh esp32s3
./build.sh all
```

Build output is written to `build-xiao-esp32s3/`.

- `dive-yue-hid.bin`: application image (`0x10000`)
- `dive-yue-hid-xiao-esp32s3-full.bin`: merged image (flash from `0x0`)
- `dive-yue-hid.map`: link map (`build.sh` automatically checks license / unused-feature guards)

> `build.sh` regenerates `sdkconfig` from `sdkconfig.defaults*` and `boards/` every time. Changes made with `idf.py menuconfig` are not kept, so put setting changes in the defaults / board files.

### Host unit tests

Pure C11 modules (enrollment, status JSON, `utype` UTF-16LE decoder, `advp_pair` relay, pointer Y-gain correction) can be checked on a host PC with a C compiler (ASan / UBSan enabled) and without ESP-IDF.

```sh
./host-tests/run.sh
```

---

## Flashing (XIAO ESP32S3)

Connect the board to a PC over USB-C and write the merged image to `0x0` with `esptool.py` (`pip install esptool`).

```sh
# Linux / macOS example (replace the serial port as needed)
esptool.py --chip esp32s3 --port /dev/ttyACM0 write_flash 0x0 \
  build-xiao-esp32s3/dive-yue-hid-xiao-esp32s3-full.bin

# Windows example (check COMx in Device Manager)
esptool.py --chip esp32s3 --port COM3 write_flash 0x0 ^
  build-xiao-esp32s3/dive-yue-hid-xiao-esp32s3-full.bin
```

If the board does not enter flashing mode, hold **BOOT**, then press RESET (or plug in USB) to enter download mode.

### Flash layout (fixed)

`partitions_hid_4mb.csv`:

| Region | Offset | Size |
|---|---|---|
| bootloader | `0x0` (`0x1000` on original ESP32) | — |
| partition table | `0x8000` | — |
| `factory` (application) | `0x10000` | `0x1F0000` |
| `nvs` (bonding and enrolled iPhone list) | `0x200000` | `0x10000` |

NVS sits after the application, so overwriting the merged image from `0x0` does not reach NVS and existing pairing is kept.

---

## iPhone setup and prerequisites

1. **Pairing**: After flashing, pair `Dive Yue` from iPhone Settings > Bluetooth. **The first iPhone that bonds and connects is enrolled as the owner** (up to 4 devices).
2. **AssistiveTouch (when using relative pointer control)**: Turn on Settings > Accessibility > Touch > AssistiveTouch.
3. **Zoom 1x (required for absolute touch `touch*`)**: Turn on Settings > Accessibility > Zoom and set the magnification to **1x**. iOS accepts BLE HID Touch Screen Digitizer input (Usage Page `0x0D`) as touch only while Zoom is on.
4. **Re-pair after a report-map change**: If you update from older firmware (such as stock MuseDive with Report IDs 1–3 only), iOS keeps a cached HID report map. In iPhone Bluetooth settings, choose **Forget This Device**, then pair again.

### Second device, full erase, and LED (`xiao-esp32s3`)

- **Add a second device**: Hold BOOT for **3–10 seconds** and release (60-second enrollment window), send `>enroll [seconds]` on the USB console, or send AdvLink `enroll.open [seconds]` from an already enrolled iPhone. Only one connection is active at a time, so turn Bluetooth off on the existing iPhone before pairing the new one.
- **Erase all enrollments**: Hold BOOT for **10–20 seconds** and release. All bonds and the enrollment list are erased, then the board reboots.
- **LED (GPIO21)**: slow blink = idle / solid = app connected / fast blink = enrollment window open.
- **USB serial console (115200 bps)**: `>version` (replies `@version ...`), `>enroll [seconds]` (replies `@enroll open <seconds>`).

---

## Protocol overview

See [PROTOCOL.en.md](PROTOCOL.en.md) for BLE HID reports (IDs 1–5), AdvLink commands, absolute-touch prerequisites, `utype` (UTF-16LE hex), and the `advp_pair` JSON relay protocol. The Japanese originals are [README.md](README.md) and [PROTOCOL.md](PROTOCOL.md).

---

## License and third-party notices

- This repository is licensed under **Apache License 2.0** ([LICENSE](LICENSE)).
- For upstream-derived parts (MuseDive HID / Meta Muse Gadget SDK / TinyUSB / ESP32 iPhone Agent / ESP-IDF components) and original parts, see [NOTICE](NOTICE), [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md), and [LICENSES/README.md](LICENSES/README.md).
- If you redistribute built binaries (`.bin`), always include the full `LICENSES/` directory.
