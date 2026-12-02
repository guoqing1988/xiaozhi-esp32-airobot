# 11 与上游合并提示

> 返回本板文档索引：[README](../README.md)

## 与上游合并提示

作为独立命名的 board（`bread-compact-wifi-s3cam-airobot`），其目录与 `config.json` 的 `type`/`name` 均为唯一标识，不会与上游同名板冲突。合并上游代码时注意保留 `main/Kconfig.projbuild` 与 `main/CMakeLists.txt` 中本板的注册分支。
本板新增的 `local_photo.*`、`photo_store.*` 由 `main/CMakeLists.txt` 的 `file(GLOB boards/<BOARD_DIR>/*.cc)` 自动纳入，无需在核心 CMake 里登记。

### 共享文件的改动面（2026-09 重构后，刻意压到最小）

“相机全程单一 JPEG 模式”这个设计，落在共享文件 `main/boards/common/esp32_camera.cc` 上的改动只有两处：

| 位置 | 改了什么 | 为什么不用改更多 |
|---|---|---|
| 文件头的匿名 namespace | **新增** `DecodeJpegPreview()`（约 55 行，纯新增，本项目自有区）| 解码逻辑集中在这里，不往上游函数里塞 |
| `Capture()` | 上游那 2 行“JPEG 不解码、只打日志” → **1 行调用**；归还旧帧的 `if` 块（2 行）→ `ReleaseCurrentFrame()`（1 行）| 解上游冲突时只需手工解这几行 |
| `Explain()` | 函数开头**新增** 1 个归还驱动帧的 `FrameReleaser` 守卫（+4 行注释）| 守卫放在函数出口，不逐条改 `return`/`throw`；见踩坑 23 |

`EncodeCurrentFrameToJpeg()`（本项目自有方法）保持上游原样，
JPEG 直通改由上游开关 `CONFIG_XIAOZHI_CAMERA_ALLOW_JPEG_INPUT` 提供（见「网页实时视频流 → 怎么配」）。
同样，`Esp32Camera::Reinit()` 保留但本板不再调用（其它板可能用）。

板级文件（`compact_wifi_board_s3cam_airobot.cc`）里唯一需要上游留意的是它对 `Board`/`Display` 接口的依赖：
`DecodeJpegPreview()` 用了 `Board::GetInstance().GetDisplay()` + `LvglDisplay::SetPreviewImage()`，
上游若改这两个接口的签名，这里要跟着改（编译期就能发现）。
