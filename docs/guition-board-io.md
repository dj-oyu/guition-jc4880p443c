# GUITION JC4880P443C_I_W 基板 I/O v0.01

`list_devices({})` は `/dev/guition` のコネクターを返す。`list_devices({"path":"/dev/guition/jp1"})` は JP1 の物理端子 1～26 を順に返す。Agent と外部の `guition-tools` は共通のツール登録を使う。Lua からは `probe.devices()` または `probe.devices("/dev/guition/jp1")` で同じ項目を配列として取得できる。

## コネクター

| 回路図参照 | カタログのパス | 用途 | 基板仕様書 p. 5 の番号 |
| --- | --- | --- | --- |
| JP1 | `/dev/guition/jp1` | 2×13、2.54 mm 拡張ヘッダー | 6 |
| USB2 | `/dev/guition/usb2` | Full-Speed USB-C | 4 |
| USB3 | `/dev/guition/usb3` | High-Speed USB-C | 5 |
| CN1 | `/dev/guition/cn1` | スピーカー | 2 |
| CN2 | `/dev/guition/cn2` | 電源入力と P4 UART0 | 7 |
| CN3 | `/dev/guition/cn3` | 共有 I²C | 11 |
| CN4 | `/dev/guition/cn4` | バッテリー | 3 |
| FPC1 | `/dev/guition/fpc1` | DSI ディスプレイ、バックライト、タッチ | |
| FPC2 | `/dev/guition/fpc2` | CSI カメラ | 8 |
| J1 | `/dev/guition/j1` | TF/microSD スロット | |
| J4 | `/dev/guition/j4` | RS-485 | 10 |
| J5 | `/dev/guition/j5` | RS-485 回路のロジック側 UART | 9 |

参照名と端子のネット名は基板回路図、コネクターの位置は基板仕様書に従う。IC 資料には ESP32-P4 とカメラセンサー OV02C10 の仕様がある。コネクターの実装状態と配線は対象の基板で確認する。CN3 の極数は基板仕様書と回路図の表記が異なるため、カタログでは省略した。 [基板回路図](../official-assets/5-Schematic/JC4880P443_V1.0.pdf) · [基板仕様書](../official-assets/2-Specification/JC4880P443C_I_W%20Specifications-EN-V1.0.pdf#page=5) · [IC 資料](../official-assets/4-Driver_IC_Data_Sheet)

## デジタル入力

JP1 の各項目に物理端子番号 `pin`、回路図のネット名 `signal`、種別 `role` が入る。P4 に対応する端子には `gpio`、電源と GND には公称の `millivolts` が入る。回路図上の別名は `function` で確認できる。GPIO の許容電圧や、外部基板の接続状況はこの一覧の対象外。

| JP1 物理端子 | 回路図の信号 | 既存プローブ名 | 読み取りパス |
| --- | --- | --- | --- |
| 7 | GPIO52（MDIO） | `probe0` | `/dev/guition/jp1/07/value` |
| 9 | GPIO51（PHY_RSTN） | `probe1` | `/dev/guition/jp1/09/value` |

`access: "read"` の 2 端子だけをデジタル入力としてサンプリングできる。他の項目は `access: "metadata"`。Lua は `io.open` の時点で一度サンプリングし、ファイルに `0\n` または `1\n` を返す。再サンプリングには開き直す。既存の `gpio_read` と Lua の `probe.read` でも同じ 2 端子を読める。 [JP1 回路図](../official-assets/5-Schematic/4_USB%26IO.png) · [P4 信号対応図](../official-assets/5-Schematic/3_ESP32-P4.png)

```lua
-- JP1 pin 7 に入力信号が接続されている場合
local pin = probe.devices("/dev/guition/jp1")[7]
local f <close> = assert(io.open(pin.value_path, "r"))
print(tonumber(f:read("*l")))
print(esp.gpio_get_level(pin.gpio))
```

`esp.gpio_get_level(gpio)` は P4 の GPIO 番号を受け取り、呼び出すたびに `0` または `1` を返す。例えば JP1 の物理 7 番は `esp.gpio_get_level(52)`。公開対象外の番号では Lua エラーになる。

`io.open` はワークスペース相対パスのファイル（最大 8 KiB）と一覧にある `value_path` を `r` または `rb` で開く。ハンドルは `read()`、`read("*l")`、`read("*L")`、`read("*a")`、`read(バイト数)`、`close()`、`<close>` を使える。SFTP の公開範囲はワークスペース。外部からの基板一覧と入力サンプリングにはそれぞれ `list_devices` と `gpio_read` を呼ぶ。
