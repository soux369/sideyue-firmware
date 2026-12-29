# Side Yue Board Firmware (`dive-yue-hid`)

Side Yue（Dive Yue）から iPhone を Bluetooth LE 経由で操作するための ESP32 用基板ファームウェアです。

- **BLE HID（Mouse / Keyboard / Consumer Control / Single-Contact Touch Digitizer / Unicode）**
- **AdvLink コマンドサービス**（テキストコマンド＋JSONペアリング中継 `advp_pair`）
- **Wi-Fi・カメラ・TTS・Muse SDK ランタイム非搭載**（認証トークン・パスワード・秘密鍵を保持しません。`build.sh` のリンクマップ検査で禁止コンポーネントの混入を自動検知します）

> **免責・非公式プロジェクトである旨**
> 本ファームウェアは独立した非公式プロジェクトであり、**Apple Inc.、Meta Platforms, Inc.、Seeed Studio、Espressif Systems、および上流プロジェクト（MuseDive 等）の公式アプリ・公式ファームウェア・公式製品ではありません**。利用は自己責任で行ってください。

---

## Side Yue との関係

- **Side Yue**（iOS アプリ）と組み合わせて使用し、アプリ側から BLE 経由で送られる操作指示（絶対座標タッチ、相対ポインタ移動、キー入力、Unicode 直接入力 `utype`、ペアリング中継 `advp_pair`）を、iPhone に対する BLE HID 入力および GATT 中継として実行します。
- 本リポジトリは **基板ファームウェア単体**（ソースコード・ビルド設定・ホスト側単体テスト・ライセンス表記）を公開対象として切り出したものです。iOS アプリ本体は含みません。
- BLE デバイス名の既定値は `Dive Yue`（プロジェクト名 `dive-yue-hid`）です。

---

## 対応基板・対応チップ

基準基板は **Seeed Studio XIAO ESP32S3** です（Sense / Plus を含む）。アンテナを必ず接続して使用してください。

| ターゲット | チップ | BOOT ボタン | ステータス LED | 書き込み USB | 備考 |
|---|---|---|---|---|---|
| **`xiao-esp32s3`（推奨・基準基板）** | ESP32-S3 | GPIO0 | GPIO21（Active Low） | 内蔵 USB（`303a:1001`、ドライバ不要） | Seeed Studio XIAO ESP32S3 専用オーバーレイ（`boards/sdkconfig.board.xiao-esp32s3`） |
| `esp32s3` | ESP32-S3 | GPIO0 | なし | 内蔵 USB（`303a:1001`） | 汎用 ESP32-S3 基板 |
| `esp32c3` | ESP32-C3 | GPIO9 | なし | 多くは内蔵 USB | 小型ボードはアンテナ性能に注意 |
| `esp32c6` | ESP32-C6 | GPIO9 | なし | 内蔵 USB | イメージ最大 |
| `esp32` | ESP32（初代） | GPIO0 | なし | USB-シリアル変換（CP210x / CH340 等） | ブートローダー配置 `0x1000` |

- ESP32-S2 / ESP32-P4 は BLE 非搭載のため非対応です。
- すべて **4 MB フラッシュ（DIO モード）・PSRAM オフ** でビルドされ、4 / 8 / 16 MB モジュールで起動します（Octal Flash モジュールは対象外）。

---

## ビルド手順

**ESP-IDF v6.0.3** を使用します（公式コンテナ `espressif/idf:v6.0.3` 等）。

```sh
# 1. ESP-IDF 環境を読み込む
. "$IDF_PATH/export.sh"

# 2. XIAO ESP32S3 用イメージをビルド
./build.sh xiao-esp32s3

# （必要に応じて汎用チップもビルド可能）
./build.sh esp32s3
./build.sh all
```

ビルド出力は `build-xiao-esp32s3/` に生成されます。

- `dive-yue-hid.bin`: アプリ本体（`0x10000`）
- `dive-yue-hid-xiao-esp32s3-full.bin`: 結合イメージ（`0x0` から書き込み用）
- `dive-yue-hid.map`: リンクマップ（`build.sh` がライセンス／不要機能ガードを自動検証）

> `build.sh` は毎回 `sdkconfig.defaults*` と `boards/` から `sdkconfig` を再生成します。`idf.py menuconfig` の変更は保持されないため、設定変更は defaults / board ファイルへ記述してください。

### ホスト側単体テスト

C11 の純粋モジュール（登録管理・ステータス JSON・`utype` UTF-16LE デコーダ・`advp_pair` 中継・ポインタ Y ゲイン補正）は、ESP-IDF なしでホスト PC 上の C コンパイラ（ASan / UBSan 有効）で検証できます。

```sh
./host-tests/run.sh
```

---

## 書き込み手順（XIAO ESP32S3）

基板を USB-C で PC に接続し、`esptool.py`（`pip install esptool`）で結合イメージを `0x0` へ書き込みます。

```sh
# Linux / macOS の例（シリアルポートは環境に合わせて置き換え）
esptool.py --chip esp32s3 --port /dev/ttyACM0 write_flash 0x0 \
  build-xiao-esp32s3/dive-yue-hid-xiao-esp32s3-full.bin

# Windows の例（COMx はデバイスマネージャで確認）
esptool.py --chip esp32s3 --port COM3 write_flash 0x0 ^
  build-xiao-esp32s3/dive-yue-hid-xiao-esp32s3-full.bin
```

書き込みに入らない場合は、基板の **BOOT ボタンを押しながら RESET を押す（または USB を挿す）** ことでダウンロードモードに入ります。

### フラッシュ配置（固定）

`partitions_hid_4mb.csv`:

| 領域 | オフセット | サイズ |
|---|---|---|
| bootloader | `0x0`（初代 ESP32 は `0x1000`） | — |
| partition table | `0x8000` | — |
| `factory`（アプリ本体） | `0x10000` | `0x1F0000` |
| `nvs`（ボンディング・登録済み iPhone 一覧） | `0x200000` | `0x10000` |

NVS はアプリより後ろに配置されているため、`0x0` から結合イメージを上書きしても NVS に届かず、既存ペアリングは保持されます。

---

## iPhone 側の初期設定・前提条件

1. **ペアリング**: 書き込み後、iPhone の「設定 > Bluetooth」から `Dive Yue` とペアリングします。**最初にボンディングして接続した iPhone が所有者として登録**されます（最大 4 台）。
2. **AssistiveTouch（相対ポインタ操作を使う場合）**: 「設定 > アクセシビリティ > タッチ > AssistiveTouch」をオンにします。
3. **ズーム 1x（絶対タッチ `touch*` を使う場合・必須）**: 「設定 > アクセシビリティ > ズーム」をオンにし、倍率を **1x（等倍）** に設定します。iOS はズーム有効時のみ BLE HID Touch Screen Digitizer（Usage Page `0x0D`）の入力をタッチとして受け付けます。
4. **レポートマップ変更時の再ペアリング**: 旧版ファーム（MuseDive 標準版など Report ID 1〜3 のみ）から更新した場合、iOS がキャッシュしている HID レポートマップを更新するため、iPhone の Bluetooth 設定で「**このデバイスの登録を解除**」してから再ペアリングしてください。

### 2 台目の登録・全消去・LED（`xiao-esp32s3`）

- **2 台目の追加**: BOOT ボタンを **3〜10 秒** 押して離す（登録窓 60 秒）、USB コンソールで `>enroll [秒]`、または登録済み iPhone から AdvLink `enroll.open [秒]` を送信します。接続は同時に 1 台のみのため、既存 iPhone の Bluetooth を一時オフにしてから新しい iPhone をペアリングしてください。
- **全登録消去**: BOOT ボタンを **10〜20 秒** 押して離すと、全ボンディングと登録一覧を消去して再起動します。
- **LED（GPIO21）**: ゆっくり点滅 = 待機中 / 点灯 = アプリ接続中 / 速い点滅 = 登録窓オープン中。
- **USB シリアルコンソール（115200 bps）**: `>version`（`@version ...` を返答）、`>enroll [秒]`（`@enroll open <秒>` を返答）。

---

## プロトコル概要

BLE HID レポート（ID 1〜5）、AdvLink コマンド、絶対タッチの前提条件、`utype`（UTF-16LE hex）、`advp_pair` JSON 中継プロトコルの詳細は [PROTOCOL.md](PROTOCOL.md) を参照してください。

---

## ライセンスと第三者表記

- 本リポジトリのライセンスは **Apache License 2.0**（[LICENSE](LICENSE)）です。
- 上流由来（MuseDive HID / Meta Muse Gadget SDK / TinyUSB / ESP32 iPhone Agent / ESP-IDF 部品）と自作部分のライセンス整理・提案については [NOTICE](NOTICE)、[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)、および [LICENSES/README.md](LICENSES/README.md) を参照してください。
- ビルド済みバイナリ（`.bin`）を再配布する場合は、`LICENSES/` ディレクトリ一式を必ず同梱してください。

## リンク

- Side Yue公式サイト: https://sideyue.yuechan.moe/
- セットアップガイド（動画付き）: https://sideyue.yuechan.moe/guide.html
- App Store: https://apps.apple.com/jp/app/side-yue/id6850306166
- 基板ファームウェア: https://github.com/soux369/sideyue-firmware
- PCペアリングツール: https://github.com/soux369/sideyue-pair
- X記事「Side Yue セットアップガイド」: https://x.com/mono0261_app/status/2137904382335418616
