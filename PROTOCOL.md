# Protocol Specification (`dive-yue-hid`)

Side Yue 基板ファームウェア（`dive-yue-hid`）が提供する BLE サービス、HID レポート、AdvLink コマンド、絶対タッチ、`utype`、`advp_pair` 中継の仕様概要です。

---

## 1. BLE GATT サービス構成

### 1.1 BLE HID サービス（`0x1812`）

Report Protocol のみ対応（HID 1.11）。以下の 5 つのレポート（Report ID 1〜5）を 1 つの Report Map（`0x2A4B`）で公開します。

| Report ID | 種別 | Usage Page / Usage | ペイロード長 | 用途 |
|---|---|---|---|---|
| `1` | Mouse（Input） | Generic Desktop (`0x01`) / Mouse (`0x02`) | 5 B（buttons, dx, dy, wheel, pan） | AssistiveTouch 相対ポインタ操作 |
| `2` | Keyboard（Input / Output） | Generic Desktop (`0x01`) / Keyboard (`0x06`) | Input 8 B / Output 1 B（LED） | ASCII 入力・ショートカットキー |
| `3` | Consumer Control（Input） | Consumer (`0x0C`) / Consumer Control (`0x01`) | 2 B（16-bit usage, `0x0000..0x03FF`） | AC Home (`0x0223`)、メディア再生/一時停止/曲送り/戻し、音量/ミュート、輝度、`eject` (`0x00B8`) |
| `4` | Touch Screen Digitizer（Input） | Digitizer (`0x0D`) / Touch Screen (`0x04`) | 7 B（tip/pad, contactId, x:u16, y:u16, contactCount） | 絶対座標タッチ（`0..10000`） |
| `5` | Unicode Keyboard（Input） | Generic Desktop (`0x01`) Keyboard 内に Unicode (`0x10`) | 2 B（UTF-16 code unit, `0x0000` でリリース） | 日本語・絵文字等の直接入力（`utype`） |

### 1.2 AdvLink コマンドサービス（`6E400001-A9E8-4B1B-9C39-6D6F8A3C0000`）

| Characteristic UUID | 名称 | 属性 | 説明 |
|---|---|---|---|
| `6E400001-A9E8-4B1B-9C39-6D6F8A3C0001` | `cmd` | Write / Write No Rsp（暗号必須） | アプリ → 基板のコマンド行（最大 510 バイト） |
| `6E400001-A9E8-4B1B-9C39-6D6F8A3C0002` | `reply` | Notify | 基板 → アプリの応答行および `advp_pair` JSON 通知 |
| `6E400001-A9E8-4B1B-9C39-6D6F8A3C0003` | `status` | Read（暗号必須）/ Notify | 基板状態 JSON（180 バイト未満保証） |
| `6E400001-A9E8-4B1B-9C39-6D6F8A3C0005` | `net` | Read / Write（暗号必須） | 読み取りでペアリングトリガ（固定 `{"mode":"muse"}`） |

#### `status` JSON 形式

未登録端末の読み取りには `{}` を返します。登録済み端末には以下の JSON（最大 176 バイト）を返します。

```json
{"fw":"0.1.0","proto":2,"board":"xiao-esp32s3","up":123456,"hid":"ok","muse":"app","job":"","ble":{"mtu":512}}
```

- `hid`: `"ok"`（HID レポート購読済み）または `"off"`
- `board`: ボード / チップ ID（例: `xiao-esp32s3`, `esp32s3`）
- `muse`: 常に `"app"`（Muse は iPhone アプリ側で動作）
- `ble.mtu`: 現在の ATT MTU

### 1.3 ペアリング中継用セットアップサービス（`advp_pair`）

Community Pairing v5 セットアップサービスを中継する際に使用します（`advp_pair` セッション有効時のみ広告・受理）。

- Service UUID: `7fdd3d1c-38ea-46cf-8b46-314ecf5f240c`
- `rx`（Write）: `4d593029-28a2-4a6e-a1f0-3c2d5e8f9b01`
- `tx`（Notify / Read）: `d75dc4ca-7b2b-4e9c-8f0a-1d2e3f4a5b6c`
- 広告ローカル名: `MG-dive`

---

## 2. AdvLink テキストコマンド仕様

### フレーミング

- アプリ → 基板（`cmd`）: `<id> <verb> [args]`（`<id>` は空白を含まない 1〜11 文字）
- 基板 → アプリ（`reply`）: `<id> ok [値]` または `<id> err <理由>`
- 1 コマンドずつ送信し、応答を待ってから次を送ります。直近 8 件の応答は基板内に保持され、`result <id>` で再取得可能です。

### コマンド一覧

| コマンド | 動作 | 備考 |
|---|---|---|
| `ping` | 疎通確認 | `ok` |
| `pace` | ペーシング世代を返す | `ok 3` |
| `result <id>` | 直近 8 件の応答を再取得 | タイムアウト時の確認用 |
| `enroll.open [SEC]` | 新規 iPhone 登録窓を開く | `SEC` は `1..120`（省略時 `60`）。登録済み端末のみ有効 |
| `reset` | 全ボタン・キー・タッチを解放、Y ゲイン端数をクリア | 実行前後で送信推奨 |
| `home [down]` | ポインタを左上（`down` 指定時は左下）隅へ移動 | 画面端へのアンカー用 |
| `move DX DY [SPEED]` | 相対ポインタ移動 | `DX, DY` は `±4000` まで。iOS 加速度抑制のため `≤7` 単位/レポート・10 ms 間隔に制限し、Y 方向は `0.92` 倍（端数繰り越し）で補正 |
| `click` | 左クリック（60 ms 保持） | — |
| `press` / `release` | 左ボタン押下 / 解放 | 未解放のまま 5 秒無通信で自動解放 |
| `press_for MS` | 指定ミリ秒（`1..60000`）押下して自動解放 | — |
| `flick DX DY [SPEED]` | ドラッグ・フリック | `DX, DY` は `±4000` まで。速度維持のため Y スケーリングなし |
| `scroll WHEEL [PAN]` | スクロール（`-127..127` にクランプ） | Mouse Report の Wheel (`0x38`) / AC Pan (`0x0238`) 送信 |
| `key <combo>` | キー入力（例: `escape`, `enter`, `cmd+h`, `cmd+tab`, `cmd+space`, `cmd+f`, `cmd+l`, `ac_home`, `eject`） | 大小文字不問。修飾付きは修飾先行20 ms→主キー50 ms保持→主キー解放20 ms→修飾解放。Consumer 名は 40 ms 保持 |
| `consumer <name\|0xHEX>` | Consumer Control 送信（`ac_home`, `play_pause`, `next_track`, `prev_track`, `stop`, `vol_up`, `vol_down`, `mute`, `bright_up`, `bright_down`, `eject`, `ac_back`, `ac_search`, または `0x0001..0x03FF`） | 40 ms 保持して解放 |
| `type <ASCII>` | ASCII 文字列を US 配列キーボードで入力 | 送信上限 4000 ms |
| `touch X Y [HOLD_MS]` | 絶対座標タップ | `X, Y` は `0..10000`、`HOLD_MS` は `10..5000`（既定 `100` ms、40 ms 以上は中間で Tip=1 再送） |
| `touchdown X Y` / `touchmove X Y` / `touchup` | 絶対座標タッチの個別制御 | ドラッグや長押し合成用 |
| `touchswipe X1 Y1 X2 Y2 [MS]` | 絶対座標スワイプ（約 13 ms 間隔、4〜40 ステップ補間、既定 260 ms で 20 ステップ） | `MS` は `40..5000`（既定 `260` ms） |
| `utype <hex>` | UTF-16LE hex による Unicode 直接入力 | 詳細は第 4 節 |

---

## 3. 絶対タッチ（Report ID 4）の前提条件

1. **iOS のアクセシビリティ設定（必須）**:
   - **設定 > アクセシビリティ > ズーム = オン**
   - **ズーム倍率 = 1x（等倍）**
   - ズームがオフの場合、iOS は BLE HID Digitizer（Usage Page `0x0D`）のレポートを無視します。
2. **ペアリングキャッシュの更新（必須）**:
   - iOS はペアリング時の HID Report Map をキャッシュします。Report ID 4/5 を含まない旧ファームから更新した場合は、iPhone の Bluetooth 設定で「このデバイスの登録を解除」してから再ペアリングしてください。
3. **座標系**:
   - `X`, `Y` ともに `0..10000` の整数（縦向きポートレート基準で正規化。範囲外はクランプ）。
4. **保持時間と UISwitch 対策**:
   - `touch X Y` の既定保持時間は `100 ms` で、40 ms 以上の場合は中間地点で `Tip Switch = 1` を再送し、BLE 接続間隔の位相によるドロップを防ぎます。

---

## 4. `utype` プロトコル（Report ID 5 / HID Unicode）

IME やクリップボードを経由せず、フォーカス中の入力欄へ日本語・記号・絵文字・改行を直接入力します。

### 書式

```text
<id> utype <hex>
例: 7 utype 533093306b3061306f30   # 「こんにちは」
```

- `<hex>` は **UTF-16LE バイト列の 16 進文字列**（`0x`・空白なし、大小文字不問、4 hex 文字 = 1 コード単位、下位バイト先頭。例: `U+3042`「あ」→ `4230`）。
- **1 コマンドあたり 1〜120 コード単位**（4〜480 hex 文字）。長文は 120 コード単位以下に分割し、**サロゲートペア（上位 `D800..DBFF` + 下位 `DC00..DFFF`）の途中で分割しない**こと。
- **禁止コード単位**: `U+0000`、`U+FEFF`（BOM）、`U+007F`、`Tab(0x09)/LF(0x0A)/CR(0x0D)` 以外の C0 制御文字、対になっていないサロゲート。削除・矢印・ショートカットは `key` を使用します。
- 引数全体を事前検証してから送信を開始するため、不正入力時は 1 文字も打たれません。
- ペーシングは 1 コード単位あたり約 8 ms（同一単位の連続時はリリースを挟む）のため、120 コード単位のチャンクでは応答タイムアウトを最低 5 秒以上確保してください。

### 応答

| 応答 | 意味 |
|---|---|
| `<id> ok <n>` | `<n>` コード単位をすべて送信・解放完了 |
| `<id> err usage: utype <hex utf16le>` | 引数不足または余分なトークン |
| `<id> err utype invalid hex` | 4 文字単位でない、または非 16 進文字 |
| `<id> err utype too long (max 120 code units)` | 120 コード単位超過 |
| `<id> err utype invalid code unit` | 禁止コード単位または不正サロゲート |
| `<id> err Bluetooth HID not paired` | HID 未接続・未購読 |
| `<id> err unicode not subscribed` | Report ID 5 未購読（再ペアリングが必要） |
| `<id> err utyped <k> of <n>: report failed` | 途中で送信失敗（先頭 `<k>` 単位は送信済み。重複防止のため単純再送前に画面を確認すること） |

---

## 5. `advp_pair` 中継プロトコル（AdvLink JSON）

登録済み iPhone（AdvLink 接続）と、ペアリング対象側（`PAIR_SVC_UUID` 接続）の間でバイナリチャンクを中継するステートフルプロトコルです。

### AdvLink 上のフレーム形式

登録済み iPhone は `cmd` Characteristic へ生の JSON（`{...}`）または AdvLink 番号付き JSON（`<id> {...}`）を書き込みます。基板は `reply` Characteristic へ JSON を通知します。

#### アプリ → 基板（`cmd`）

```json
{"pair":"start"}
{"pair":"stop"}
{"pair":"tx","d":"<RFC4648 base64>"}
```

- `start`: ペアリング中継を開始（タイムアウト 300 秒）。`MG-dive` と `PAIR_SVC_UUID` の広告を開始します。
- `stop`: 中継を停止し、中継接続を切断してバッファをゼロクリアします。
- `tx`: 相手側（`PAIR_TX_UUID`）へ Notify 送信する生バイト列（最大 512 バイト、`last_tx` として Read 応答にも保持）。

#### 基板 → アプリ（`reply`）

```json
{"pair":"state","s":"advertising|connected|subscribed|disconnected"}
{"pair":"rx","d":"<RFC4648 base64>"}
{"pair":"rx","d":"<RFC4648 base64>","c":1}
```

- `state`: 中継セッションの状態遷移通知。
- `rx`: 相手側が `PAIR_RX_UUID` へ書き込んだ生バイト列（ATT MTU 512 で最大 509 バイト受信可能）を、AdvLink の実効 MTU に収まる **60 バイト以下（JSON 約 106 バイト以下）** に分割して通知します。後続チャンクがある場合は `"c":1`（continuation）が付きます。
- 中継バッファ（TX/RX キュー、一時 JSON バッファ、`last_tx`）は使用後および停止時に `advp_pair_zero()` でゼロクリアされます。

---

## 6. 信頼・登録・セキュリティモデル

- **登録上限**: 最大 4 台の iPhone を NVS（namespace `advp`）に保存。5 台目は最も古い登録と入れ替え。
- **初回所有者**: フラッシュ後、最初にボンディング・購読した iPhone が自動登録されます。
- **登録窓（Enrolment Window）**: 2 台目以降は BOOT 3〜10 秒長押し（60 秒）、USB コンソール `>enroll [1..120]`、または登録済み iPhone からの `enroll.open [1..120]` で開きます（1 回の開放で 1 台のみ）。
- **未登録端末の排除**: 登録窓が閉じている間にボンディングした未登録端末は即座にボンド削除＋切断。未登録接続は登録可能時を除き 30 秒で切断されます。
