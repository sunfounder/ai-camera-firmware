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

## O3403V10-B1 board (branch `feat/o3403v10-s3-cam`)

The production S3 board replaces the old development board. Differences that
matter to the firmware:

| Item | Old S3 board | O3403V10-B1 |
| :-- | :-- | :-- |
| Camera pins | see git history | XCLK 4, SIO 5/6, RST 7, PWDN 15, VSYNC 17, HREF 16, PCLK 42, D0-D7 38/40/41/39/10/9/8/18 |
| Status LED / flash | 2 / none | IO2 / IO1 |
| USB | UART bridge | USB-C on the native USB (IO19/IO20) |
| Console | UART0 | USB CDC (`-DARDUINO_USB_CDC_ON_BOOT=1`) |

### Streaming profile on this board

The on-board sensor is a raw GC2145: it has no JPEG engine, so every frame is
encoded in software by `esp_new_jpeg`. VGA YUV422 is 614 KB per frame and the
encoder keeps up with only ~5 fps, so the board:

1. captures **UXGA (1600x1200)**, the sensor's full window - the GC2145 driver
   windows down for every smaller size (VGA keeps only a centred 1280x960
   window, i.e. 80% of the field of view);
2. rescales YUV422 in software to 640x480 (`camera_server_set_output_size`) -
   the field of view is untouched, only the pixel count drops;
3. encodes at quality 50 (`camera_server_set_jpeg_quality`).

Two 3.8 MB frame buffers live in the 8 MB PSRAM; the occasional
`cam_hal: EV-EOF-OVF` line is the DMA losing a frame when the encoder holds
both buffers.

Both settings are exposed as small setters in `camera_server.h`, so the profile
can be tuned without touching the encoder itself.

### One code base, two environments

`pio run -e esp32cam` still builds the classic ESP32-CAM firmware and
`pio run -e s3cam` builds the S3 one. Board differences live behind
`ESP32_S3_CAM` (`pins.h`, camera init in `main.cpp`, JPEG quality/downscale)
and the `s3cam` build flags; the classic build keeps its sensor-JPEG path
untouched.