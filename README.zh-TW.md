[English](README.md) · **繁體中文**

# NLDeskCYD

套房用的桌面儀表板，跑在 ESP32-2432S028「Cheap Yellow Display」（320x240
電阻式觸控）。姊妹專案是 PCDeskCYD。

## 一覽

| | |
|---|---|
| 問題 | 套房裡看得到的地方太少，室內環境、燈光、用電、羅勒和室外天氣都待在 Home Assistant 裡。 |
| 做了什麼 | 一台 CYD 桌面螢幕，把這些實體分成幾頁顯示，並送兩個指令回 Home Assistant。 |
| 結果 | 天空實測 30 fps 下每幀約 8 ms，其中 SPI 不到 1 ms（2026-09-27）；首頁整屏重繪在 80 MHz SPI 下約 130 ms。程式碼裡另記每幀 15 ms。 |
| 技術 | ESP32-2432S028、Arduino framework（platformio.ini）、LVGL 9.5、TFT_eSPI、MQTT 上的 PubSubClient、ArduinoOTA |
| 狀態 | 程式庫裡沒寫。 |

## 運作方式

```
[Home Assistant on nl-pi]
  mqtt_statestream ──> cyd/nl/<domain>/<object_id>/state   (retained)
  cyd-hist.timer   ──> cyd/nl/hist/<key>                   (retained, 5 min)
  automation cyd_nl_weather_publish ──> cyd/nl/weather     (retained, 10 min)
                                    ──> cyd/nl/forecast    (retained, 10 min)
  automation cyd_nl_command        <── cyd/nl/cmd/lightbar
  automation cyd_nl_basil_command  <── cyd/nl/cmd/basil
                     ▲ MQTT (mosquitto <broker>:1883, user "cyd")
[CYD] core 0: WiFi + PubSubClient + ArduinoOTA + SNTP  (src/net.cpp)
      core 1: LVGL 9.5 UI                              (src/ui*.cpp)
```

CYD 透過 MQTT 連 nl-pi（mosquitto，port 1883，使用者 "cyd"）。這份副本把
區網位址拿掉了，舊版 README 裡有。

裝置上不放 Home Assistant token；只有 HA `configuration.yaml` 中
`mqtt_statestream` 列出的實體會送出 HA。圖表歷史資料來自 nl-pi 上的
`/opt/cyd-hist/cyd_hist.py`，以唯讀方式讀 recorder 的統計資料表。

## 開發經過

症狀：這塊 USB-C 板子是 **ST7789**（關閉反相、BGR）。姊妹專案
[PCDeskCYD](https://github.com/Hydr0neFN/PCDeskCYD) 用的
`ILI9341_2_DRIVER` 可以把面板填滿，但寫入的 gamma 表不對，所有深色都會偏藍。
面板的 SPI 在 2026-09-27 00:50 以前停在 40 MHz。

修法：改用 ST7789 驅動，接著量面板速度，再依量到的數字改動畫節拍。細節在
[docs/sky.zh-TW.md](docs/sky.zh-TW.md)。

沒變的地方：同樣的 board bring-up，觸控走自己的 VSPI 匯流排。UI 和傳輸方式
則不同。

## 頁面

| 頁面   | 開啟方式             | 內容 |
|--------|----------------------|------|
| 首頁   | —                    | 動態天氣天空、時間／日期、室外天氣或警示膠囊、4 張卡片 |
| 室內   | 室內卡片             | 24 小時溫度／濕度／CO2 圖表（分頁切換）、氣壓 |
| 掛燈   | 掛燈卡片             | 開／關、15 階亮度與色溫、預設 |
| 用電   | 用電卡片             | 24 小時全屋 vs PC 瓦數、7 天 kWh 長條圖 |
| 羅勒   | 羅勒卡片             | 48 小時土壤／水箱圖表、植物燈、按兩次確認的澆水／清除異常 |
| 螢幕校色 | 長按時鐘           | 調色盤色票＋螢幕反相切換（設定會儲存） |
| 逐時預報 | 長按室外天氣       | 未來 12 小時：時間、天氣、溫度、雨量（HA `weather.get_forecasts` → retained `cyd/nl/forecast`） |

## 天空與背光

詳細內容：[docs/sky.zh-TW.md](docs/sky.zh-TW.md)。

首頁背景是動態天空，天氣條件分組和漸層表跟使用者投影機的喚醒頁同一套：白天／
黃昏／夜晚漸層、飄動的雲、雨、雪、霧帶，加上很淡的閃電。太陽和月亮沿真實軌跡
走，在裝置端計算。

白天背光跟著前方光敏電阻（LDR）調整。白天閒置（30 秒沒碰）時，首頁換成亮度
只剩一半的閒置畫面。00:30-07:30 關燈。

## 建置與執行

```
cp include/secrets.h.example include/secrets.h   # fill in
cp secrets.ini.example secrets.ini               # same OTA password
pio run -e cyd -t upload --upload-port COMx      # first flash (hold BOOT if auto-reset fails)
pio run -e cyd_ota -t upload                     # every flash after that
```

Arduino-ESP32 core 2.0.x（platform espressif32 7.x）：LEDC 用 channel API。

## 字型

CJK 標籤用 Noto Sans TC 子集（一般與粗體），字元取自 `src/*.cpp` 裡實際出現
的字。改過任何 CJK 文字後跑 `python tools/gen_fonts.py`（需要 node 與
fontTools）。

## 程式庫結構

| 路徑 | 內容 |
|---|---|
| `src/` | 韌體：`main.cpp`、`net.cpp`（MQTT、OTA、SNTP）、`ui*.cpp`（頁面、天空）、Noto TC 字型子集 |
| `include/` | `config.h`（broker 與 topic）、`lv_conf.h` |
| `tools/` | `gen_fonts.py` |
| `platformio.ini` | `cyd`、`cyd_ota` 環境，以及 A/B 用的建置變體 |
| `LICENSE` | MIT |

## 限制與待辦

細節：[docs/limits.zh-TW.md](docs/limits.zh-TW.md)。面板以 80 MHz SPI 跑，
超過 ST7789 的寫入規格：哪天畫面出現雪花或滾動條紋，就退回 40000000
（`env:cyd_spi40_ota`），這也是做 EMI A/B 測試用的時脈。建置變體 `cyd_ili_ota` 和 `cyd_spi40_ota` 都列在
[docs/limits.zh-TW.md](docs/limits.zh-TW.md)。

## 授權

MIT License，見 [LICENSE](LICENSE)。
