**English** · [繁體中文](README.zh-TW.md)

# NLDeskCYD

A 320×240 "Cheap Yellow Display" (ESP32-2432S028) on the desk of my one-room studio. It shows the room climate, the light bar, power use, the basil plant and the weather, over an animated sky with the sun and moon where they really are. Home Assistant feeds it over MQTT, and it sends two kinds of command back.

| Page | Opened by | What is on it |
|---|---|---|
| Home | | animated weather sky, time and date, outdoor weather or an alert, 4 cards |
| Room | room card | 24 h of temperature, humidity or CO2; pressure |
| Light | light-bar card | on/off, 15 steps of brightness and colour temperature, 4 presets |
| Power | power card | 24 h house against PC in watts, 7 days of kWh and cost; tap a day for detail |
| Basil | basil card | 48 h of soil and tank, plant light, two-tap watering and fault clear |
| Forecast | long-press the outdoor weather | the next 12 hours: condition, temperature, rain |
| Colour check | long-press the clock | palette swatches and a display inversion switch that is remembered |

## The sky and the backlight

Gradients for day, dusk and night, drifting cloud layers, rain, snow, fog and a faint lightning flash. The sun and moon are placed by a small ephemeris that runs on the board, and the moon shows its real phase. The gradient table is the same one my projector's wake page uses.

After 30 s without a touch, the home page turns into a big clock over the same sky. The light sensor on the front sets the backlight; from 00:30 to 07:30 it stays off until touched, and that first touch only wakes it.

<img src="docs/img/backlight.png" width="640" alt="Backlight duty against light sensor reading: 255 up to a reading of 100, down to 64 at 3500 and 32 from 4000; the idle screen uses half">

## Where the data comes from

```mermaid
flowchart TD
    HA["Home Assistant"] -->|"states; weather every 10 min"| B[("mosquitto")]
    H["cyd_hist.py<br>not in this repo"] -->|"chart history, every 5 min"| B
    B -->|"retained topics"| C["CYD"]
    C -->|"2 commands: light bar, basil"| B
    B --> HA
```

The panel runs LVGL 9.5 and talks to mosquitto on port 1883. It holds no Home Assistant token. It only sees what `mqtt_statestream` and a few automations publish. **The Home Assistant side is not in this repo**: the statestream list, the automations for weather and commands, and the script that publishes chart history. Without them the pages stay empty, so this is a firmware to adapt rather than to flash and go.

## Two bugs worth remembering

**Every dark colour was blue.** The board looks like the usual ILI9341 kit, and the `ILI9341_2_DRIVER` that my [PCDeskCYD](https://github.com/Hydr0neFN/PCDeskCYD) uses does fill the whole panel. The chip is an ST7789. The wrong driver wrote its gamma tables in the other chip's format, which lifted blue and green: near-black showed as navy and amber as pale mint. A light theme hides it. The fix is the ST7789 driver with inversion off and BGR order.

**A frozen screen that looked fine.** A 180 px moon with `clip_corner` made LVGL render it through a temporary layer of 64 to 130 KB, with about 85 KB of heap free. The failed allocation hit an endless assert loop. The picture stayed on screen, the network task kept publishing, and OTA updates stalled halfway until a manual reset. The moon's shadow is now drawn unclipped, and a loop watchdog reboots the board if the UI stalls for 5 s.

## Speed

Measured on the panel on 2026-09-27, the sky took about 8 ms per frame at 30 fps, under 1 ms of it on the SPI bus. Rain depth, cloud layers and the moon phase came after that measurement. What made 30 fps reachable was pacing the animation right before each refresh; spreading the renderer over both cores made it slower. Numbers and method are in [docs/sky.md](docs/sky.md).

## Build and flash

```bash
cp include/secrets.h.example include/secrets.h   # WiFi, MQTT, location, OTA password
cp secrets.ini.example secrets.ini               # the same OTA password
pio run -e cyd -t upload                         # first flash, over USB
pio run -e cyd_ota -t upload                     # every flash after that
```

Broker address, topics, home coordinates, night hours and the electricity price are constants in `include/config.h`. The code uses the LEDC channel calls of Arduino-ESP32 core 2.x (`ledcSetup`, `ledcAttachPin`), which core 3 removed. `platformio.ini` does not pin a platform version, so set `platform = espressif32@^7.0` if yours is newer.

The Chinese labels use subsets of Noto Sans TC built from the characters in `src/*.cpp`. After changing a label, run `python tools/gen_fonts.py`. It needs Node and fontTools, and the font path in it is the Windows one.

The SPI clock is 80 MHz, above what the ST7789 is specified for. If the panel shows snow or rolling lines, use the 40 MHz build: see [docs/limits.md](docs/limits.md).

MIT License, see [LICENSE](LICENSE).

The Noto Sans TC subsets (`src/font_noto_*.c`) are under the SIL Open Font License 1.1, see [licenses/OFL-NotoSansTC.txt](licenses/OFL-NotoSansTC.txt).
