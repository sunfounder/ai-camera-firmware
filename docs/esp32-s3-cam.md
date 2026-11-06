# ESP32-S3 CAM support (branch `feat/s3-esp-new-jpeg`)

Status: **experimental, not released**. Based on 1.5.4 (`main` @ d8fc8d3); the
version string is intentionally left at 1.5.4 until the S3 side is validated.

## What this branch adds

- new PlatformIO environment `s3cam` for the ESP32-S3 CAM (16 MB flash, OPI PSRAM)
- raw-sensor support: capture `PIXFORMAT_YUV422` and encode frames with
  Espressif's `esp_new_jpeg` (prebuilt archives under `components/esp_new_jpeg/`)
- sensor probing: JPEG-capable sensors keep streaming JPEG straight from the
  sensor; a raw sensor such as the GC2145 is used on the S3 build and rejected
  with a clear error on the classic ESP32
- 20 MHz XCLK for the GC2145 (12 MHz was slow and produced a green cast)

## Hardware

| Board | Sensor | Path |
| :-- | :-- | :-- |
| classic ESP32-CAM | OV2640 / OV3660 / OV5640 | sensor JPEG, unchanged |
| classic ESP32-CAM | GC2145 or other raw | rejected at boot (see limitations) |
| ESP32-S3 CAM | GC2145 | YUV422 + `esp_new_jpeg` |

## Build and flash

```
pio run -e esp32cam                      # legacy ESP32-CAM build
pio run -e s3cam -t upload --upload-port COMx
```

The `s3cam` environment uses `esp32-s3-devkitc-1`, 16 MB flash, OPI PSRAM and
the `min_spiffs` partition table. `scripts/link_esp_new_jpeg.py` links the
prebuilt archive matching the current chip (`lib/esp32` or `lib/esp32s3`).

## How it works

- `src/main.cpp`: try `PIXFORMAT_JPEG` first. If that succeeds the sensor has a
  JPEG engine and nothing else changes. On failure the sensor id is read and, on
  the classic board, an error is reported and the MJPEG server is not started.
- `src/camera_server.cpp`: frames that are not JPEG are encoded with
  `esp_new_jpeg` (16-byte aligned, reused PSRAM input buffer). The classic build
  keeps esp32-camera's `frame2jpg` because the prebuilt classic archive panics.
- Streaming endpoint is unchanged: `http://<ip>:9000/mjpg`.
- The detected sensor is logged: `[CAM_I] sensor pid: 0x2145`.

## Measured on hardware

| Setup | Result |
| :-- | :-- |
| ESP32-S3 CAM + GC2145, VGA q60 | ~8 fps, ~32 KB/frame, 1.4–1.9 Mbps |
| classic ESP32-CAM + GC2145 | not usable (see limitations) |
| classic ESP32-CAM + OV3660 | unchanged sensor-JPEG path |

## Known limitations

- classic ESP32 + GC2145: software JPEG panics (`LoadStoreAlignment` on PSRAM
  frame buffers) with both `esp_new_jpeg` and `frame2jpg`; the build now reports
  `[CAM_E] unsupported camera sensor pid=0x2145` instead of crashing.
- S3 build is only validated for MJPEG: settings page, WebSocket, OTA and LED
  states are not verified on the S3 board yet.
- camera orientation (vflip/hmirror) on the S3 board still needs confirmation.
- `tools/build.py` (firmware packaging) only knows the `esp32cam` environment.

## Files touched

`platformio.ini`, `src/main.cpp`, `src/camera.cpp`, `src/camera_server.cpp`,
`include/camera.h`, `include/esp_jpeg_*.h`, `components/esp_new_jpeg/`,
`scripts/link_esp_new_jpeg.py`.
