# AI Camera Firmware

ESP32-CAM firmware for Sunfounder Controller — communicates via Serial/WebSocket and streams MJPEG video.

## Project Overview

- **Target**: ESP32-CAM (OV3660 / OV2640 camera sensor)
- **Build System**: PlatformIO with Arduino framework (`platformio.ini`)
- **Version**: 1.5.5 (`src/main.cpp`, `#define VERSION`)

## Development Workflow

```
Dev:  x.y.z.a1 → .a2 → ...   (alpha suffix, each modify+upload)
Release: x.y+1.z              (strip .aN, close debug, bump version)
```

## Architecture

```
Serial / WS  ──►  main.cpp (loop)
                   ├── wsServerCameraHandler() → cameraInit() → camera.cpp (HW init + frame task on core 1)
                   ├── serialReceivedHandler() → SET+/WS+/WSB+ commands
                   ├── settingsLoop()          → WebServer (port 80) handleClient
                   └── ledStatusHandler()

Port 80   → settings.cpp   (WebServer: settings UI, OTA /update, /restart, etc.)
Port 9000 → camera_server.cpp (MJPEG stream + capture endpoints)
Port 8765 → ws_server.cpp  (WebSocket for Sunfounder Controller APP)
```

## Key Files

| File | Role |
|------|------|
| `src/main.cpp` | Entry point, command routing (SET+, WS+, WSB+) |
| `src/camera.cpp` | Camera HW init (`esp_camera_init`), creates frame-grab task on core 1 (stack 1KB) |
| `src/camera_server.cpp` | HTTP MJPEG stream (port 9000), capture endpoint |
| `src/settings.cpp` | WebServer (port 80): config UI, WiFi scan, **OTA update** (`/update` POST) |
| `src/ws_server.cpp` | WebSocket server (port 8765) for APP, multi-client (max 5) |
| `src/wifi_helper.cpp` | WiFi AP+STA management |
| `src/led_status.cpp` | Status LED patterns (two-layer: connection state + error blink codes) |
| `include/pins.h` | Pin definitions for ESP32-CAM / ESP32-S3-CAM |
| `include/defaults.h` | Default settings, frame size (96x96), fb_count (2) |

## OTA Update Flow

1. Client POSTs firmware binary to `http://<ip>/update`
2. `handleUpdate()` suspends camera task (`camera_stop()`), then writes via `Update` library
3. Error handling via flags — response sent from `handleUpdateReturn()` (avoids HTTP protocol errors)
4. On success, user calls `/restart` to boot into new firmware

## Camera Task

- `task_process_handler` runs on **core 1** with **1KB stack**
- Continuously calls `esp_camera_fb_get()` and `xQueueSend()` to the HTTP stream queue
- `camera_stop()` suspends the task via `vTaskSuspend()` before OTA to prevent flash write conflicts

## Build

```bash
pio run -e esp32cam
```

Verified 2026-10-10: builds in ~10 s, RAM 18.1%, Flash 57.0% (1120561 / 1966080 bytes).

## Serial Protocol

Commands over Serial (115200 baud):
- `SET+KEY=VALUE` — set configuration
- `WS+{json}` — forward to WebSocket as text
- `WSB+{binary}` — forward to WebSocket as binary

## LED status (since 1.5.5)

Two layers:

1. **Connection state** — `ledSetState()`: `LED_OFF` / `LED_ON` / `LED_SLOW_BLINK` (disconnected) / `LED_FAST_BLINK`.
2. **Error codes** — `ledSetError()` / `ledClearError()`, a bitmask that overrides the state layer while any bit is set, and is shown as blink counts separated by a 1 s pause:

| Error flag | Blinks | Meaning |
|---|---|---|
| `LED_ERR_CAMERA_NOT_FOUND` | 3 | `esp_camera_init()` failed |
| `LED_ERR_FRAME_CAPTURE` | 5 | `esp_camera_fb_get()` returned NULL 10 times in a row |

Old macros (`LED_STATUS_DISCONNECTED()` / `CONNECTED()` / `ERROR()`) are kept as wrappers.

## 已知问题（1.5.5 代码审查，2026-10-10，尚未修）

审查对象：`v1.5.4..HEAD` 的 diff（`camera.cpp/h`、`led_status.cpp/h`、`main.cpp`）。
编译验证通过（`pio run -e esp32cam`），下列是**静态审查发现、需上机复现确认**的问题。

### 🔴 1. `cameraInit()` 重试时队列泄漏（`src/main.cpp`）

```cpp
void cameraInit() {
  static uint32_t last_attempt = 0;
  if (millis() - last_attempt < 5000) return;   // 5 秒冷却，失败后会不断重试
  last_attempt = millis();
  xQueueHttpFrame = xQueueCreate(2, 2 * sizeof(camera_fb_t *));   // ← 每次重试都新建
  ...
  if (err != ESP_OK) { LED_STATUS_CODE(LED_ERR_CAMERA_NOT_FOUND); return; }  // ← 旧队列没删
```

摄像头初始化一直失败时（排线没插好 / 模组坏，现场常见），**每 5 秒漏一个 FreeRTOS 队列**且永不回收，挂久了会耗尽堆。

修法（二选一）：

```cpp
if (!xQueueHttpFrame) xQueueHttpFrame = xQueueCreate(2, 2 * sizeof(camera_fb_t *));
// 或
if (xQueueHttpFrame) { vQueueDelete(xQueueHttpFrame); xQueueHttpFrame = NULL; }
```

### 🔴 2. 取帧错误永久锁死，LED 回不到正常显示

```cpp
// src/camera.cpp —— 只置位，从不清零
if (consecutive_null >= FRAME_ERROR_THRESHOLD) camera_frame_error = true;
```
```cpp
// src/main.cpp:134 —— 每个 loop（约 6ms）都重申一次
if (camera_frame_error) LED_STATUS_CODE(LED_ERR_FRAME_CAPTURE);
```

一次连续取帧失败后 `camera_frame_error` 永远为 true，全仓库没有调用过
`LED_CLEAR_CODE(LED_ERR_FRAME_CAPTURE)` → LED **一直闪 5 下**，即使摄像头已恢复，
「未连接慢闪 / 已连接常亮」也再不会显示。

修法：取到帧时一起清掉——

```cpp
if (frame) { consecutive_null = 0; camera_frame_error = false; ... }
// main.cpp: else 分支补 LED_CLEAR_CODE(LED_ERR_FRAME_CAPTURE);
```

### 🟡 3. `register_camera()` 少一次 `esp_camera_deinit()`（`src/camera.cpp`）

`esp_camera_init()` 成功但 `sensor == NULL` 时直接 `return ESP_ERR_CAMERA_NOT_DETECTED;`，
没有 deinit → 驱动继续占着，下次重试再 init 会失败。建议 return 前 `esp_camera_deinit();`。

### 🟡 4. 未启动时调试日志每个 loop 都打（`src/main.cpp:127-130`）

`if (!isCameraStarted)` 分支里的 4 条 `log_i` 每轮 loop（约 6ms）都会执行一次。
出货固件 `CORE_DEBUG_LEVEL=0` 下 `log_i` 是空操作，**不影响客户**；但调试时会把串口刷爆。
建议挪到冷却判断之后，或只在状态变化时打一次。

### ⚪ 5. `nextErrorFlag()` 先自增再判断（`src/led_status.cpp`）

第一个被显示的错码不是 bit0，多个错误同时存在时轮播顺序会跳一位。功能可接受。

## 发布注意

- **`CHANGELOG.md` 缺 1.5.5 记录**（内容停在 1.3.0），发版前需补。
- **`platformio.ini` 的 platform 未锁死**：`platform = espressif32@~6.0.0` 允许 6.x 内小版本漂移。
  2026-07-10 发布的 factory/ota 包是 1126336 字节，2026-10-10 重编同一份源码得到 1120561 字节，
  **无法逐字节复现**。建议锁成具体版本（如 `= 6.12.0`），保证重编 / 校验 / 复现一致。
- 发布产物由 `python tools/build.py` 生成到 `firmware/`：`-factory.bin`（`merge_bin` 整包，
  0x1000 bootloader / 0x8000 partitions / 0xe000 boot_app0 / 0x10000 app，dio + 4MB）、
  `-ota.bin`（OTA 用）、`.zip`（含 `install_ESP32.bat` / `.sh` 与 esptool）。
  烧写命令见 `install_ESP32.bat`：`erase_flash` 后
  `write_flash -z --flash_mode dio --flash_freq 80m --flash_size 4MB 0x0000 <factory.bin>`。
- 网页烧录入口：https://sunfounder.github.io/web-flasher/tools/esp32-cam/ （web-flasher 仓库，
  用 esptool-js，921600 烧录，烧完自动开串口看日志）。
