**English** · [繁體中文](sky.zh-TW.md)

# Sky background, display and speed

Back to the main page: [README.md](../README.md).

## Sky background

The home screen sits on an animated sky built from the same condition groups
and gradient table as my projector wake page: day / dusk / night
gradients, drifting clouds, rain, snow, fog bands and a faint lightning flash.
The sun and moon follow their real path, computed on the device with a
low-precision ephemeris for the home location (`HOME_LAT` / `HOME_LON` in
`include/secrets.h`, rounded to city level): azimuth maps east to west onto left to
right, altitude onto height with the horizon at the bottom edge, so a rising
body appears as a large half circle at the bottom-left and sets at the
bottom-right. They are drawn only for a clear or partly cloudy sky. The
animation runs at 30 fps in use, 4 fps in the dim glance mode and stops at
night.

## Display and speed

Measured on the panel (`cyd/nl/panel/perf`, 2026-09-27): about 8 ms per frame
at 30 fps, of which under 1 ms is SPI, so the bus was not the limit and DMA or
an 80 MHz SPI clock would have bought almost nothing per frame. The 80 MHz clock went
in later, for full-screen pushes. Spreading LVGL's software
renderer over both cores (`LV_OS_FREERTOS`, 2 draw units) made it slower on
these small dirty areas and cost 19 KB of heap, so it is off. What mattered
was pacing: the sky advances from an `lv_timer` just before each refresh,
motion is per second rather than per frame, and `LV_DEF_REFR_PERIOD` is 16 ms.
For A/B tests, publish `secs:fps` to `cyd/nl/panel/bench` to run the sky at
that rate (even at night, backlight untouched); `secs:fps:full` also redraws
the whole screen every frame. The 8 ms figure predates the rain depth, cloud layers and moon phase
(a comment in `include/secrets.h` still says ~15 ms). A full redraw of the home screen costs ~130 ms
at 80 MHz SPI (~19 ms of it SPI; 34 ms at 40 MHz).

The sky layers: rain streaks are as long as the distance they fall in ~60 ms
and faster (nearer) drops are brighter; three cloud layers drift at different
speeds and sizes for parallax; the moon shows its real phase, from the
sun-moon elongation, as a sky-coloured disc laid over the moon. It is not clipped to the moon: the first version was, and the temporary layer that needed did not fit in the heap, which froze the UI.

## Backlight and idle

Backlight: by day it follows the front light sensor (LDR), from full in
daylight down to a quarter in a dim room; the case's hole over the LDR is what
brings it into range. Idle by day (30 s untouched) the home screen swaps its
header and cards for an idle layer at half that level: a big clock,
the date, indoor temperature / humidity / CO2 and the outdoor weather, plus an
alert pill only while something needs attention; the sky keeps drifting at
12 fps behind a 50 % scrim. Dark 00:30-07:30; a touch then lights it at the room's level (dim with the
lights off). A touch on a dim screen only
wakes it.

## Panel driver

This USB-C board ("TPM408-2.8") is driven as an **ST7789** (inversion off, BGR
order). `ILI9341_2_DRIVER` fills the panel but writes ILI9341-format gamma
tables into the ST7789's E0/E1, which lifts blue/green on every dark colour
(invisible on a light theme, obvious on a dark one). Measured 2026-09-27 with the colour-check page: ST7789 +
inversion OFF + BGR order gives correct colours; geometry and touch mapping
unchanged. See `platformio.ini` (`[driver_st]`, `[driver_ili]`).

SPI runs at 80 MHz, above the ST7789's 62.5 MHz write spec but it halves a
full-screen push (34 -> 19 ms). If the panel ever shows snow or rolling lines,
go back to 40000000 (ESP32 can only do 80 MHz / n); `env:cyd_spi40_ota` is the
40 MHz (the pre-2026-09-27 00:50 clock) build for EMI A/B tests.
