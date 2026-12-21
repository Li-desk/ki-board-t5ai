# ki-board (TuyaOpen / T5AI-Core)

An AI smart keyboard firmware running on the **Ki-board v0.3 expansion board + T5AI-Core**.
Ported from the [TuyaOpen](https://github.com/tuya/TuyaOpen) `your_chat_bot` example,
it keeps the cloud-based AI voice chat and adds a home screen, weather, system info,
four built-in mini games, and external WS2812 LED strip support.

[中文文档](README.md)

## Features

- **AI chat**: Tuya cloud ASR / LLM / TTS, push-to-talk (HOLD) by default, with interrupt and mode switching.
- **Home screen**: 2×3 tile menu (AI Chat / Games / Weather / Language / Volume / System Info).
- **Weather**: Tuya cloud weather service — current conditions + temperature/humidity/AQI + city + 5-day forecast. No GPS or third-party API key needed.
- **Mini games**: Snake, Breakout, Spirit Shot, LED Match, with high scores saved locally.
- **LED effects**: 7 on-board WS2812 LEDs (K1–K6 + encoder ring), with a daisy-chained external strip.
- **System**: battery level, OTA upgrade, volume DP, triple-reboot pairing reset.

## Hardware

| Module | Description |
|---|---|
| MCU | T5AI-Core (BK7258) |
| Display | ST7789 SPI screen, 320×240 landscape |
| Keys | K1–K6 mechanical keys + EC11 rotary encoder (with push) |
| LED | 7 on-board WS2812, SPI1_MOSI (GPIO_4 / board label P4), external strip can be chained |
| Audio | Core-board microphone / speaker, cloud voice pipeline |

See `include/kb_board_io.h` for the pin map.

## Build

This repo contains only the custom application, not the TuyaOpen SDK. Place this directory under
`apps/tuya.ai/tuya_t5_kiboard/` in the SDK before building.

1. Create an AI voice product on the Tuya IoT platform and obtain its PID.
2. Set the PID:
   - `config/TUYA_T5AI_CORE.config` → `CONFIG_TUYA_PRODUCT_ID`
   - `app_default.config` → `CONFIG_TUYA_PRODUCT_ID`
   - `include/tuya_config.h` → `TUYA_PRODUCT_ID`

   Burn UUID / AUTHKEY via the serial `auth` command — do not commit them to source.
3. Build and flash:

```bash
cd <TuyaOpen SDK root>
. ./export.ps1          # or . ./export.sh
cd apps/tuya.ai/tuya_t5_kiboard
tos.py config choice -c TUYA_T5AI_CORE.config
tos.py build
tos.py flash            # T5AI-Core USB port
```

## Pairing

On first power-up the LED flashes yellow to indicate pairing mode. Add the device in the Tuya app —
both BLE and AP hotspot modes are supported. If pairing fails, reboot the device three times in a row
to reset it (or hold K1+K6 for 5 s in chat, or confirm reset twice on the About page).

## Controls

### Home screen
- K1 confirm, K2 up, K5 down, K4 left, K6 right; rotate the encoder to move, press to confirm.
- Weather page: K2/K5 or encoder to scroll, K3 to go back.
- Volume page: K2/K5 or encoder ±5, K3 to go back.
- Language page: K2/K5 or K4/K6 to select, K1 to confirm, K3 to go back.
- System Info page: K2/K5 to select, K1 to confirm (upgrade check / reset needs pressing twice), K3 to go back.

### Chat
- K5 push-to-talk (short tap = interrupt, long press = record, release = upload).
- K4 interrupt AI, K1 switch chat mode, K6 back to home, encoder scrolls history / press returns home.
- Hold K1+K6 for 5 s to reset pairing.

### Mini games
- Menu: K2/K5 select, K1 start, K3 pause/resume, K6 back to home.
- Snake: K2/K5/K4/K6 directions, K1 pause/restart.
- Breakout: K4/K6 move paddle, K1 launch/fire.
- Spirit Shot: K1 fire (hold for rapid fire), K4/K6 left/right, K2/K5 up/down.
- LED Match: K1 shoot, K2 green / K4 red / K5 blue, encoder to pick color.

## External LED strip

The external WS2812 strip is **daisy-chained after the 7 on-board LEDs** (same SPI1/P4 data line).
Set the pixel count in `include/kb_board_io.h` → `KB_STRIP_NUM` (default 150).
Currently only "LED Match" maps its 72-cell playfield onto the strip; the strip stays dark otherwise.

## Layout

```
src/            application source
include/        headers (pin map, hardware config)
config/         build config templates
tools/          font / icon generation helpers
app_default.config  default build config
Kconfig         feature switches
```

## License

Apache-2.0, same as TuyaOpen.
