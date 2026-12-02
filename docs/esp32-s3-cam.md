# ESP32-S3 CAM support (branch `feat/o3403v10-s3-cam`)

Based on 1.5.5 (merged from `fix/ov3660-power-reset-timing`). The SunFounder
O3403V10-B1 board is validated (stream + SD + WiFi), the generic S3 dev board
still uses this same code path.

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

## O3403V10-B1 board (env `sfs3cam`)

SunFounder's production S3 camera board. Two S3 environments now exist:

| env | board |
| :-- | :-- |
| `esp32cam` | classic ESP32-CAM |
| `esp32-s3-cam` | generic S3 dev board used for the first bring-up |
| `sfs3cam` | O3403V10-B1 (SunFounder ESP32-S3 CAM) |

Board differences live in `pins.h` (`SFS3CAM` vs `ESP32_S3_CAM`) plus the
`sfs3cam` build flags: it is the only environment with
`-DARDUINO_USB_CDC_ON_BOOT=1`, because the board has no UART bridge and both
the console and flashing go through the native USB (IO19/IO20).

Pin map: XCLK 4, SIOD 5, SIOC 6, RESET 7, PWDN 15, VSYNC 17, HREF 16, PCLK 42,
D0-D7 38/40/41/39/10/9/8/18, status LED 2, flash LED 1.

### Stream pipeline (software JPEG, full field of view)

The on-board GC2145 has no JPEG engine, so frames are encoded in software:

1. capture **SVGA 800x600** - the driver subsamples the full 1600x1200 sensor
   window instead of windowing it, so the field of view stays complete;
2. rescale YUV422 to **320x240** in software (`camera_server_set_output_size`);
3. encode with `esp_new_jpeg` at quality 50, **synchronously** in the HTTP task
   (`task_enable = false`); the extra encoder task doubles the frame latency.

Measured on the board: **~26 fps, 57 ms per encode, ~5 KB per frame**.

Two pitfalls cost a lot of time and are worth keeping in mind:

- the HTTP server needs `config.stack_size = 16384`: the software encoder runs
  in the HTTP task and a 4 KB stack crashes the chip as soon as a client
  connects;
- capturing 800x600 and encoding it directly is too slow (~4 fps); the
  downscale step is what makes the stream smooth at 640x480 or 320x240.
