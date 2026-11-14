**English** · [繁體中文](README.zh-TW.md)

# NLDeskCYD

A desk dashboard for a one-room studio, on an ESP32-2432S028 "Cheap Yellow
Display" (320x240 resistive touch). The sibling project is PCDeskCYD.

## At a glance

| | |
|---|---|
| Problem | One-room studio: room climate, lighting, power, the basil plant and outdoor weather live in Home Assistant, away from the desk. |
| What I built | A CYD desk screen that shows those entities as pages and sends two commands back to Home Assistant. |
| Result | Sky measured at about 8 ms per frame at 30 fps, under 1 ms of it SPI (2026-09-27); full home-screen redraw ~130 ms at 80 MHz SPI. Re-measured in code: 15 ms per frame. |
| Stack | ESP32-2432S028, Arduino framework (platformio.ini), LVGL 9.5, TFT_eSPI, PubSubClient over MQTT, ArduinoOTA |
| Status | Not stated in the repo. |

## How it works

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

The CYD talks to nl-pi over MQTT (mosquitto, port 1883, user "cyd"). This
copy leaves out the LAN address; the old README had it. No Home Assistant token lives on the device; only the entities listed under
`mqtt_statestream` in HA's `configuration.yaml` leave HA. Chart history comes
from `/opt/cyd-hist/cyd_hist.py` on nl-pi, which reads the recorder's
statistics tables read-only.

## The engineering story

Symptom: this USB-C board is an **ST7789** (inversion off, BGR order). The
sibling project [PCDeskCYD](https://github.com/Hydr0neFN/PCDeskCYD) uses
`ILI9341_2_DRIVER`, which fills the panel but writes the wrong gamma tables,
and that turns every dark colour blue. The panel SPI clock was 40 MHz until
2026-09-27 00:50.

Fix: the ST7789 driver, then the measured panel timings and a change of
pacing. See [docs/sky.md](docs/sky.md).

What stayed the same: the board bring-up, with touch on its own VSPI bus.
The UI and the transport differ.

## Pages

| Page   | Opened by            | Content |
|--------|----------------------|---------|
| Home   | —                    | animated weather sky, time/date, outdoor weather or alert pill, 4 cards |
| Room   | room card            | 24 h temp / humidity / CO2 chart (tabs), pressure |
| Light  | light-bar card       | on/off, 15-step brightness and colour temp, presets |
| Power  | power card           | 24 h house vs PC W, 7-day kWh bars |
| Basil  | basil card           | 48 h soil / tank chart, plant light, two-tap water / clear fault |
| Colour check | long-press the clock | palette swatches + display inversion toggle (persisted) |
| Forecast | long-press the outdoor weather | next 12 hours: hour, condition, temperature, rain (HA `weather.get_forecasts` → retained `cyd/nl/forecast`) |

## Sky and backlight

Details: [docs/sky.md](docs/sky.md).

The home screen sits on an animated sky built from the same condition groups
and gradient table as the user's projector wake page: day / dusk / night
gradients, drifting clouds, rain, snow, fog bands and a faint lightning flash.
The sun and moon follow their real path, computed on the device.

By day the backlight follows the front light sensor (LDR). Idle by day (30 s
untouched) the home screen swaps to an idle layer at half that level. Dark
00:30-07:30.

## Build / run

```
cp include/secrets.h.example include/secrets.h   # fill in
cp secrets.ini.example secrets.ini               # same OTA password
pio run -e cyd -t upload --upload-port COMx      # first flash (hold BOOT if auto-reset fails)
pio run -e cyd_ota -t upload                     # every flash after that
```

Arduino-ESP32 core 2.0.x (platform espressif32 7.x): LEDC uses the channel API.

## Fonts

CJK labels use Noto Sans TC subsets (regular and bold) generated from the
characters actually in `src/*.cpp`. After changing any CJK text:
`python tools/gen_fonts.py` (needs node and fontTools).

## Repo layout

| Path | Contents |
|---|---|
| `src/` | Firmware: `main.cpp`, `net.cpp` (MQTT, OTA, SNTP), `ui*.cpp` (pages, sky), Noto TC font subsets |
| `include/` | `config.h` (broker and topics), `lv_conf.h` |
| `tools/` | `gen_fonts.py` |
| `platformio.ini` | Environments `cyd`, `cyd_ota`, and A/B build variants |
| `LICENSE` | MIT |

## Limits and open items

Details: [docs/limits.md](docs/limits.md). The panel runs at 80 MHz SPI, above
the ST7789 write spec: if it ever shows snow or rolling lines, go back to
40000000 (`env:cyd_spi40_ota`), the clock used for EMI A/B tests. Build variants `cyd_ili_ota`
and `cyd_spi40_ota` are listed in [docs/limits.md](docs/limits.md).

## License

MIT License. See [LICENSE](LICENSE).
