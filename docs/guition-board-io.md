# GUITION JC4880P443C_I_W 基板 I/O

回路図から書き起こした端子の一覧。ファームウェアが使う端子は最後の表にまとめた。

## コネクター

| 回路図参照 | 用途 | 基板仕様書 p. 5 の番号 |
| --- | --- | --- |
| JP1 | 2×13、2.54 mm 拡張ヘッダー | 6 |
| USB2 | Full-Speed USB-C | 4 |
| USB3 | High-Speed USB-C | 5 |
| CN1 | スピーカー | 2 |
| CN2 | 電源入力と P4 UART0 | 7 |
| CN3 | 共有 I²C | 11 |
| CN4 | バッテリー | 3 |
| FPC1 | DSI ディスプレイ、バックライト、タッチ |  |
| FPC2 | CSI カメラ | 8 |
| J1 | TF/microSD スロット |  |
| J4 | RS-485 | 10 |
| J5 | RS-485 回路のロジック側 UART | 9 |

参照名と端子のネット名は基板回路図、コネクターの位置は基板仕様書に従う。コネクターの実装状態と配線は対象の基板で確認する。CN3 の極数は基板仕様書と回路図の表記が異なる。`official-assets/` は GUITION の配布物で、このリポジトリには含まれない。 [基板回路図](../official-assets/5-Schematic/JC4880P443_V1.0.pdf) · [基板仕様書](../official-assets/2-Specification/JC4880P443C_I_W%20Specifications-EN-V1.0.pdf#page=5) · [IC 資料](../official-assets/4-Driver_IC_Data_Sheet)

## JP1

| 端子 | 信号 | 備考 | 端子 | 信号 | 備考 |
| --- | --- | --- | --- | --- | --- |
| 1 | 3.3 V | | 2 | 5 V | |
| 3 | 3.3 V | | 4 | 5 V | |
| 5 | GND | | 6 | GND | |
| 7 | GPIO52 | MDIO | 8 | GPIO33 | |
| 9 | GPIO51 | PHY_RSTN | 10 | GPIO31 | MDC |
| 11 | GPIO50 | RMII_CLK | 12 | GPIO30 | RMII_RXD1。**StackChan から受信** |
| 13 | GPIO49 | RMII_TXEN | 14 | GPIO29 | RMII_RXD0。**StackChan へ送信** |
| 15 | GPIO35 | BOOTMODE / RMII_TXD1 | 16 | GND | **StackChan の GND** |
| 17 | GPIO34 | RMII_TXD0 | 18 | 3.3 V | |
| 19 | GPIO32 | | 20 | C6_U0RXD | C6 の UART0 RX |
| 21 | GPIO28 | RMII_RXDV | 22 | C6_U0TXD | C6 の UART0 TX |
| 23 | GPIO7 | 共有 I²C SDA | 24 | C6_IO9 | C6 の GPIO9 |
| 25 | GPIO8 | 共有 I²C SCL | 26 | C6_CHIP_PU | C6 のイネーブル |

共有 I²C にはコーデック、タッチ、カメラ、CN3 がつながる。 [JP1 回路図](../official-assets/5-Schematic/4_USB%26IO.png) · [P4 信号対応図](../official-assets/5-Schematic/3_ESP32-P4.png)

## ファームウェアが使う P4 の端子

| GPIO | 用途 | ソース |
| --- | --- | --- |
| 29 / 30 | StackChan との UART1 送信 / 受信（2 Mbit/s） | `p4_drawing.c` |
| 5 | LCD リセット | `p4_panel.c` |
| 23 | バックライト（PWM） | `p4_panel.c` |
| 7 / 8 | GT911 と ES8311 の I²C SDA / SCL | `p4_touch.c`、`p4_music.c` |
| 13 / 12 / 10 / 9 | ES8311 への I²S MCLK / BCLK / WS / データ | `p4_music.c` |
| 11 | スピーカーのアンプの電源（High で入る） | `p4_music.c` |
| 21 | GT911 の割り込み（スリープからの復帰） | `p4_standby.c` |
