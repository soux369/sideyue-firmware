# Third-Party Notices & License Provenance

本リポジトリに含まれる既存由来コード・ビルド時にリンクされる第三者ソフトウェアのライセンス一覧、および自作部分のライセンス案です。

---

## 1. 自作部分のライセンス案（提案）

本ファームウェアは Apache-2.0 の `MuseDive HID` および `ESP-IDF` / `Meta Muse Gadget SDK` を直接の基盤としています。自作追加部分（絶対タッチコマンド、`advp_unicode.*`、`advp_pair.*`、`advp_move_gain.h`、および対応する `host-tests/`）のライセンスとして以下を提案します。

1. **推奨案: Apache License 2.0 で統一**
   - 理由: 基盤である MuseDive HID、ESP-IDF、Meta Muse Gadget SDK、NimBLE と完全に整合し、リポジトリ全体の `LICENSE` / `NOTICE` / `LICENSES/` の管理が単一で明快になります（特許ライセンス条項も含まれます）。
   - 現時点の `LICENSE` および `NOTICE` はこの推奨案（Apache-2.0）で仮整備しています。
2. **代替案: 独立した純粋 C11 モジュールのみ MIT（または Apache-2.0 / MIT デュアル）**
   - 対象: `components/advp_core/advp_unicode.*`、`advp_pair.*`、`include/advp_move_gain.h`
   - 理由: 他プロジェクト（MIT / BSD 系）への単体再利用をしやすくしたい場合に有効です。結合ファームウェア全体は引き続き Apache-2.0 となります。

### 公開前ライセンス確認メモ（HID Digitizer / Unicode 記述子）

- Report ID 4（Touch Screen Digitizer, Usage Page `0x0D`）および Report ID 5（Unicode, Usage Page `0x10`）の HID レポート記述子レイアウトは、USB-IF HID Usage Tables の標準仕様に基づき、C / NimBLE 上で独自に再実装したものです。
- iOS における「アクセシビリティ > ズーム 1x + HID Touch Screen Digitizer」や「HID Unicode 送信」の挙動確認にあたっては、公開コミュニティ実装（`IceScreenTouch` [MIT]、`ios-hid-multitouch` / `ios-hid-unicode` [GPL-3.0-or-later]）の知見を参照していますが、GPL-3.0 コードのコピーは行っていません。
- Apache-2.0 と GPL-3.0 は一方向互換（Apache-2.0 → GPL-3.0 は可、逆は不可）のため、**公開およびバイナリ再配布の前に、Report Map の該当バイト列が標準 HID 記述子構造のみで構成され GPL 由来表現を含まないことを最終確認**してください。

---

## 2. リポジトリ内の由来コード

### MuseDive for iPhone — `Firmware/musedive-hid`（Apache-2.0）
- Copyright 2026 notef
- 対象: `main/`、`components/advp_core/`（`advp_ble.c`, `advp_cmd.c`, `advp_enroll.*`, `advp_gatt.c`, `advp_status.*`, `advp_trust.c`）、`boards/`、`sdkconfig.defaults*`、`partitions_hid_4mb.csv`、`build.sh`、`host-tests/`、`LICENSES/`
- ライセンス本文: [LICENSE](LICENSE) / [LICENSES/Apache-2.0.txt](LICENSES/Apache-2.0.txt)

### Muse Gadget SDK（Meta Platforms, Inc.、Apache-2.0）
- <https://github.com/facebookincubator/muse-gadget-sdk>（commit `6a1630e`）
- Copyright (c) Meta Platforms, Inc. and affiliates.
- 対象（上流 MuseDive 経由で設計・構造を参考）:
  - `components/advp_core/advp_ble.c`, `advp_gatt.c`（GATT/HID サービス構成: `mg_hogp.c` に倣う）
  - `components/advp_core/advp_trust.c`（ボンド満杯時の扱い: `mg_hogp.c` に倣う）
  - `main/musedive_host.c`（`BLE_GAP_EVENT_REPEAT_PAIRING`: `mg_hogp.c` に倣う）
  - `main/musedive_console.c`（`>word` / `@word` 行形式と USB-Serial-JTAG 初期化: `sdk_token_console.c` に倣う）
- ライセンス本文: [LICENSES/Apache-2.0.txt](LICENSES/Apache-2.0.txt)

### TinyUSB（hathach、MIT License）
- <https://github.com/hathach/tinyusb>（tag `0.21.0`）
- 対象: `components/advp_core/advp_gatt.c` の Report ID 1〜3（Mouse / Keyboard / Consumer Control）レポート記述子構成
- ライセンス本文: [LICENSES/TinyUSB-MIT.txt](LICENSES/TinyUSB-MIT.txt)

### ESP32 iPhone Agent（Henry Yuan、MIT License）
- <https://github.com/onehumanbeing/esp32-iphone-agent>（commit `5e47d3b`）
- Copyright (c) 2026 Henry Yuan — Based on ESP32 iPhone Agent by Henry Yuan.
- 対象: AdvLink コマンドプロトコル互換仕様（ファームウェア本体へのコード複製なし。`NOTICE` との整合のためライセンス本文を同梱）
- ライセンス本文: [LICENSES/esp32-iphone-agent-MIT.txt](LICENSES/esp32-iphone-agent-MIT.txt)

---

## 3. ビルド時にリンクされる第三者部品（ESP-IDF v6.0.3）

ビルド済みファームウェア（`.bin`）を配布する際は、`LICENSES/` フォルダ一式を必ず同梱してください。詳細は [LICENSES/README.md](LICENSES/README.md) を参照してください。

| コンポーネント | ライセンス | 同梱ファイル |
|---|---|---|
| ESP-IDF v6.0.3（システム・ドライバ・NVS・ブートローダー等）および Espressif BT/PHY バイナリライブラリ | Apache-2.0 | `LICENSES/Apache-2.0.txt` |
| Apache Mynewt NimBLE | Apache-2.0 + NOTICE + バンドル BSD-3-Clause | `LICENSES/NimBLE-LICENSE.txt`, `NimBLE-NOTICE.txt`, `NimBLE-BSD-3-Clause.txt` |
| TinyCrypt / micro-ecc | BSD-3-Clause / BSD-2-Clause | `LICENSES/TinyCrypt-BSD-3-Clause.txt` |
| FreeRTOS Kernel | MIT | `LICENSES/FreeRTOS-MIT.txt` |
| TLSF（ヒープアロケータ） | BSD-3-Clause | `LICENSES/TLSF-BSD-3-Clause.txt` |
| Mbed TLS / TF-PSA-Crypto | Apache-2.0（Apache-2.0 OR GPL-2.0-or-later から Apache-2.0 選択） | `LICENSES/Apache-2.0.txt` |
| picolibc | BSD 等 | `LICENSES/picolibc-COPYING.txt` |
| Xtensa HAL（ESP32 / ESP32-S3） | MIT | `LICENSES/Xtensa-HAL-MIT.txt` |
| GCC ランタイム（`libgcc` / `libstdc++`） | GPL-3.0 with GCC Runtime Library Exception | — |

### イメージに含まれないもの（`build.sh` で自動検証）

Muse Gadget SDK ランタイム・Jollybot アバター・sanoTTS / Open JTalk・`esp_new_jpeg`・Wi-Fi / lwIP / カメラドライバは一切リンクされません。混入した場合は `build.sh` がエラー終了します。
