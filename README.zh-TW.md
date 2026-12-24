[English](README.md) · **繁體中文**

# NLDeskCYD

放在我套房書桌上的 320×240「Cheap Yellow Display」（ESP32-2432S028）。室內環境、掛燈、用電、羅勒盆栽和天氣都在上面，背景是動態天空，太陽和月亮畫在它們實際的方位。資料由 Home Assistant 經 MQTT 送來，它再回傳兩種指令。

| 頁面 | 怎麼開 | 內容 |
|---|---|---|
| 首頁 | | 動態天氣天空、時間日期、室外天氣或警示、4 張卡片 |
| 室內 | 點室內卡片 | 24 小時溫度、濕度或 CO2 曲線；氣壓 |
| 掛燈 | 點掛燈卡片 | 開關、亮度與色溫各 15 階、4 組預設 |
| 用電 | 點用電卡片 | 24 小時全屋與 PC 瓦數對照、7 天度數與電費；點某一天看明細 |
| 羅勒 | 點羅勒卡片 | 48 小時土壤與水箱曲線、植物燈、按兩下才生效的澆水與清除故障 |
| 逐時預報 | 長按室外天氣 | 未來 12 小時的天氣、溫度、雨量 |
| 校色 | 長按時鐘 | 色票，以及會記住設定的螢幕反相開關 |

## 天空與背光

白天、黃昏、夜晚各有漸層，再加上分層飄動的雲、雨、雪、霧和很淡的閃電。太陽和月亮的位置由板子上的簡易星曆算出，月亮會顯示當天的月相。漸層表和我投影機的喚醒頁用同一套。

30 秒沒碰，首頁就換成大時鐘，天空照樣在後面飄。背光跟著正面的光敏電阻調整；00:30 到 07:30 整個關掉，碰了才亮，而且第一下只負責喚醒。

<img src="docs/img/backlight.png" width="640" alt="背光 PWM 對光感測讀值的曲線：讀值 100 以下為 255，3500 時降到 64，4000 以上為 32；閒置畫面取一半">

## 資料從哪裡來

```mermaid
flowchart TD
    HA["Home Assistant"] -->|"實體狀態；天氣每 10 分鐘"| B[("mosquitto")]
    H["cyd_hist.py<br>不在這個 repo"] -->|"圖表歷史，每 5 分鐘"| B
    B -->|"retained 主題"| C["CYD"]
    C -->|"2 個指令：掛燈、羅勒"| B
    B --> HA
```

面板跑 LVGL 9.5，連 mosquitto 的 1883 埠。板子上沒有放 Home Assistant token，它只看得到 `mqtt_statestream` 和幾個自動化發布的東西。**Home Assistant 那一端不在這個 repo 裡**：statestream 清單、天氣和指令的自動化、發布圖表歷史的腳本都沒有。少了這些，各頁面只會是空的，所以這份韌體要改過才能用，燒進去不會直接動。

## 兩個值得記下來的 bug

**深色全部偏藍。** 這塊板子看起來就是常見的 ILI9341 模組，我的 [PCDeskCYD](https://github.com/Hydr0neFN/PCDeskCYD) 用的 `ILI9341_2_DRIVER` 也確實能填滿整片面板。可是上面的晶片是 ST7789。用錯驅動，gamma 表就照另一顆晶片的格式寫進去，藍和綠被拉高：接近黑色的地方變深藍，琥珀色變成淡薄荷綠。淺色主題看不出來。改用 ST7789 驅動、關閉反相、BGR 順序就正常了。

**畫面當掉卻看起來很正常。** 180 px 的月亮開了 `clip_corner`，LVGL 得用一塊 64 到 130 KB 的暫存圖層來畫，可是可用 heap 只有約 85 KB。配置失敗後掉進 assert 的無窮迴圈。畫面停在原地，網路那個 task 照常回報，OTA 更新卡在一半，只能手動重開。現在月亮陰影不做裁切，另外加了 loop watchdog，UI 卡住 5 秒就重開機。

## 速度

2026-09-27 在面板上量到：30 fps 時天空每幀約 8 ms，其中 SPI 佔不到 1 ms。雨的遠近、雲層和月相是量完之後才加的。能跑到 30 fps，靠的是把動畫排在每次刷新之前；讓兩顆核心分擔繪圖反而更慢。數字和量法在 [docs/sky.zh-TW.md](docs/sky.zh-TW.md)。

## 編譯與燒錄

```bash
cp include/secrets.h.example include/secrets.h   # WiFi, MQTT, location, OTA password
cp secrets.ini.example secrets.ini               # the same OTA password
pio run -e cyd -t upload                         # first flash, over USB
pio run -e cyd_ota -t upload                     # every flash after that
```

broker 位址、MQTT 主題、住家座標、夜間時段和電價都是 `include/config.h` 裡的常數。程式用的是 Arduino-ESP32 core 2.x 的 LEDC channel 寫法（`ledcSetup`、`ledcAttachPin`），core 3 已經拿掉了。`platformio.ini` 沒鎖平台版本，裝到較新的版本時請改成 `platform = espressif32@^7.0`。

中文標籤用的是 Noto Sans TC 子集，字元從 `src/*.cpp` 收集。改了標籤要跑 `python tools/gen_fonts.py`，需要 Node 和 fontTools，腳本裡的字型路徑是 Windows 的。

SPI 時脈是 80 MHz，超過 ST7789 的規格。畫面如果出現雪花或滾動條紋，改燒 40 MHz 版，見 [docs/limits.zh-TW.md](docs/limits.zh-TW.md)。

採用 MIT License，見 [LICENSE](LICENSE)。

Noto Sans TC 子集（`src/font_noto_*.c`）採用 SIL Open Font License 1.1，見 [licenses/OFL-NotoSansTC.txt](licenses/OFL-NotoSansTC.txt)。
