# TODO

## 1.5.5 发版前（必修）

- [ ] 修 `cameraInit()` 重试时 `xQueueHttpFrame` 队列泄漏 —— 详见 `AGENTS.md` §已知问题 1
- [ ] 修 `camera_frame_error` 只置位不清零，导致 LED 5 闪永久锁死 —— 详见 `AGENTS.md` §已知问题 2
- [ ] `register_camera()` 在 `sensor == NULL` 分支补 `esp_camera_deinit()` —— §已知问题 3
- [ ] 把未启动时那 4 条 `log_i` 收掉（调试才需要） —— §已知问题 4
- [ ] 补 `CHANGELOG.md` 的 1.5.5（以及缺的 1.4.x / 1.5.x）条目
- [ ] `platformio.ini` 的 platform 锁成具体版本（如 `= 6.12.0`），保证可复现编译

## 发版流程（1.5.5）

- [ ] `python tools/build.py` 生成 factory / ota / zip
- [ ] 打 tag `v1.5.5`（GitHub + Gitee 两边都推）
- [ ] 发 GitHub Release（factory / ota / zip 三个资产）
- [ ] 更新烧录页 `web-flasher/tools/esp32-cam/`：换 1.5.5 的 factory 包 + `firmwares.json`
- [ ] 火星车发布包里的 `ai-camera-firmware.v1.5.4-ota.bin` 考虑一起换成 1.5.5
- [ ] 教程「更新 ESP32 CAM 固件」里「版本 > 1.5.1 不用更新」的说明同步（若门槛变化）

## 上机验证清单（1.5.5）

- [ ] 正常启动：LED 慢闪（未连）→ 常亮（已连），相机出图
- [ ] 拔掉摄像头排线开机：应 3 闪；**并观察堆内存是否持续下降**（验证问题 1）
- [ ] 运行中制造取帧失败（遮住/断电镜头）：应 5 闪；**恢复后是否还在闪 5 下**（验证问题 2）
- [ ] OTA 升级到 1.5.5、网页烧录页烧 1.5.5，两条路径都跑通
