# washer_s3_ota — 3.5" ESP32-S3 (LCDWIKI ES3C35P) Firmware Guidelines

Firmware for **LCDWIKI ES3C35P** (3.5" ESP32-S3, 16MB QIO Flash, 8MB OPI PSRAM, 480×320 Landscape `ST77922` QSPI + Incell Capacitive Touch + `ES8311` I2S Audio).

- **GitHub Repo**: `https://github.com/kantana8/washer_s3_ota`
- **OTA Binary Target**: `DetergentVending_WebConsole/public/ota/firmware_35.bin` (`screen_model = '3.5'`)
- **Companion Agent Plugin (Full Skills & Rules)**: `https://github.com/kantana8/vending-agent-devkit`

## 1. Verified Hardware Pinout
- **Display (`ST77922` 480×320 Landscape via QSPI 4-line + DMA)**:
  - `CS=IO10`, `CLK=IO12`, `D0=IO11`, `D1=IO13`, `D2=IO14`, `D3=IO9`, `BL=IO41` (LEDC Ch 7)
  - Note: ST77922 requires 4-pixel X-alignment in portrait coordinates (`Application::rounder` & `flush` in `WasherUI.cpp`).
- **Shared I2C (`SDA=IO38`, `SCL=IO39`, 400kHz)**:
  - `ST77922` Incell Touch: I2C `0x55`, `RST=IO48`, `INT=IO47`
  - `ES8311` Audio Codec: I2C `0x18` / `0x19`
- **Onboard Audio (I2S0 24kHz 16-bit + `FM8002E` PA)**:
  - `PA_EN=IO1` (Active LOW: LOW=ON, HIGH=Mute), `MCLK=IO17`, `BCLK=IO18`, `WS=IO21`, `DOUT=IO15`, `DIN=IO16`
- **External Relay / Pulse Outputs (4-pin Expansion Header)**:
  - **`IO45`** (`RelayPin`): Primary Output (Washer / Vending / Upper Dryer #1)
  - **`IO46`** (`RelayPin2`): Secondary Output (Lower Dryer #2 — 100% dedicated digital output since audio uses ES8311 I2S)

## 2. Firmware Architecture & Rules
- **Dedicated Relay Task**: Pulses run in `relayTaskFunc` FreeRTOS queue (`80ms HIGH / 120ms LOW` default) without blocking LVGL.
- **RTC State & Replay Protection**: Keep active timers, dual-dryer countdowns, and recent `bill_id` ring buffer in `RTC_NOINIT_ATTR`.
- **4-Stage WiFi Compatibility Engine**: Preserve `LA` country channels 1–13, `WIFI_PS_NONE`, and 4-stage PMF/HT20/HT40 fallback in `WasherController.cpp`.
- **5-Stage Cloud OTA**: Publishes `starting`, `0%..100%`, `installing`, `success`, `failed:<reason>` to `tid/<tid>/ota/status`.

## 3. Build & Flash (PlatformIO)
```powershell
pio run -e washer_es3c35p
pio run -e washer_es3c35p -t upload
```
Build artifact path: `.pio/build/washer_es3c35p/firmware.bin` -> copy to `DetergentVending_WebConsole/public/ota/firmware_35.bin`.
