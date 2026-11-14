**English** · [繁體中文](limits.zh-TW.md)

# Limits and open items

Back to the main page: [README.md](../README.md).

## Build variants kept in `platformio.ini`

| Environment | Purpose |
|---|---|
| `cyd` | First flash over USB, upload_speed 460800 |
| `cyd_ota` | Every flash after that, via ArduinoOTA on `nldeskcyd.local` |
| `cyd_ili_ota` | The old `ILI9341_2_DRIVER` (+ `TFT_INVERSION_ON`), kept for comparison only |
| `cyd_spi40_ota` | SPI at 40 MHz (the pre-2026-09-27 00:50 clock), for EMI A/B tests |

Partition table `min_spiffs.csv` gives two 1.9 MB app slots, so OTA is
possible. `cyd` and `cyd_ota` use the ST7789 driver flags from
`[driver_st]`.

## Panel risk

SPI runs at 80 MHz, above the ST7789's 62.5 MHz write spec, which halves a
full-screen push (34 -> 19 ms). If the panel ever shows snow or rolling lines,
go back to 40000000 (ESP32 can only do 80 MHz / n); `env:cyd_spi40_ota` is that
40 MHz build. See [sky.md](sky.md).
