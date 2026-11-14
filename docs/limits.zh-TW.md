[English](limits.md) · **繁體中文**

# 限制與待辦

回到首頁：[README.zh-TW.md](../README.zh-TW.md)。

## `platformio.ini` 裡保留的建置變體

| 環境 | 用途 |
|---|---|
| `cyd` | 第一次走 USB 燒錄，upload_speed 460800 |
| `cyd_ota` | 之後每次燒錄，走 ArduinoOTA，主機 `nldeskcyd.local` |
| `cyd_ili_ota` | 舊的 `ILI9341_2_DRIVER`（加 `TFT_INVERSION_ON`），只留著對照 |
| `cyd_spi40_ota` | SPI 40 MHz（2026-09-27 00:50 以前的時脈），用在 EMI A/B 測試 |

分割表 `min_spiffs.csv` 提供兩個 1.9 MB app 槽，所以可以 OTA。`cyd` 和
`cyd_ota` 都吃 `[driver_st]` 的 ST7789 旗標。

## 面板風險

SPI 跑 80 MHz，超過 ST7789 的 62.5 MHz 寫入規格，整屏推送時間因此減半
（34 → 19 ms）。哪天面板出現雪花或滾動條紋，就退回 40000000（ESP32 只能出
80 MHz / n）；`env:cyd_spi40_ota` 就是那個 40 MHz 版本。詳見
[sky.zh-TW.md](sky.zh-TW.md)。
