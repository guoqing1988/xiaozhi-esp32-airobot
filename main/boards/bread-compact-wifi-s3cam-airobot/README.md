# Bread Compact Wi-Fi S3Cam AI Robot (面包板)

本板由 `bread-compact-wifi-s3cam` 克隆而来，作为 AI 机器人 DIY 基础版本。

- 主控：**FREENOVE ESP32-S3 WROOM**（板载 TF 卡槽 + OV2640 摄像头 + RGB LED）。
- 音频：数字麦克风 **INMP441** + 数字功放 **MAX98357A** + 喇叭。
- 显示：SPI LCD（ST7789 240x240）。
- 网络：Wi-Fi。

> ⚠️ 本板为 DIY 方案，**引脚与官方 ESP32-S3-CAM 面包板教程不同**，接线请以 [01 硬件与接线](docs/01-hardware.md) 为准。

## 文档索引

本板文档已按功能拆分到 `docs/` 目录，本 README 只做导航。

| # | 文档 | 内容 |
|---|------|------|
| 01 | [硬件与接线](docs/01-hardware.md) | 硬件清单、开发板资源、GPIO 分配、不可用引脚、完整接线表、与官方教程差异 |
| 02 | [环境准备、编译与烧录](docs/02-build-and-flash.md) | ESP-IDF v6.0.2、构建脚本 / idf.py、打包合并固件、**assets 主题包刷写**、无 TF 卡变体 |
| 03 | [Web 控制页](docs/03-web-control.md) | `http://<设备IP>/` 功能总览 |
| 04 | [TF 卡本地音乐](docs/04-tfcard-music.md) | 歌曲准备、LRC 歌词、转码、网页上传、传感器提示音 |
| 05 | [摄像头、拍照与相册](docs/05-camera.md) | 画面翻转、MJPEG 实时视频流、`ALLOW_JPEG_INPUT` 配置、网页拍照、照片相册排查 |
| 06 | [网络状态与 ESP-NOW](docs/06-espnow-and-network.md) | IP/SSID/信号查询、ESP-NOW 居家设备、**事件优先级（P0 安全抢占播报）**、演示剧本与排错 |
| 07 | [AI 闹钟与钉钉报警](docs/07-alarm-and-dingtalk.md) | 闹钟类型、网页管理、持久化、钉钉 Webhook 推送 |
| 08 | [待机大时钟与时钟字体](docs/08-clock-and-fonts.md) | 时钟主题与开关、LVGL 字体生成与更换流程 |
| 09 | [Arduino 下位机（Mecanum 机器人）](docs/09-arduino-lower-mcu.md) | 硬件接线、串口指令、巡线、PS2 手柄、编译烧录、执行模型 |
| 10 | [踩坑记录](docs/10-pitfalls.md) | 28 条已定位问题的现象 / 根因 / 修复（改代码前建议先扫一遍） |
| 11 | [与上游合并提示](docs/11-upstream-merge.md) | 共享文件改动面、合并上游代码时的注意事项 |
| 12 | [ESP-NOW 事件驱动设计思路](docs/ESP-NOW节点独立感知、主控统一调度、钉钉异步通知%20的设计思路.md) | 节点独立感知 / 主控统一调度 / 钉钉异步通知的方向性设计（含与当前实现的差异说明） |

### Arduino 侧文档（下位机 / ESP-NOW 节点）

| 文档 | 内容 |
|------|------|
| [arduino/MecanumRobot/README.md](arduino/MecanumRobot/README.md) | 麦克纳姆轮下位机完整手册：依赖库、编译烧录、串口指令、巡线、PS2 手柄、网页按需诊断、排错 |
| [arduino/EspNowNode/README.md](arduino/EspNowNode/README.md) | ESP-NOW 居家节点完整手册：节点逻辑、协议、能力表、节点 1~4 接线（**含节点 4 模拟按钮 + 蜂鸣器**）、编译烧录、串口日志、排错 |
| [arduino/EspNowCar/README.md](arduino/EspNowCar/README.md) | ESP-NOW 小车底座（ESP8266 + L298N + 头部云台舵机）手册：接线、协议（明文 `@n5 plain`）、能力表、安全看门狗、编译烧录、排错 |
| [arduino/MecanumRobot/wiring_esp32s3_uno.svg](arduino/MecanumRobot/wiring_esp32s3_uno.svg) | ESP32 ↔ Arduino UNO 完整接线图（电池 / 供电 / 分压电阻 / 信号） |
| [node1](arduino/EspNowNode/wiring-node1.png) · [node2](arduino/EspNowNode/wiring-node2.png) · [node3](arduino/EspNowNode/wiring-node3.png) · [node4](arduino/EspNowNode/wiring-node4.png)（PNG）<br>[node1](arduino/EspNowNode/wiring-node1.svg) · [node2](arduino/EspNowNode/wiring-node2.svg) · [node3](arduino/EspNowNode/wiring-node3.svg) · [node4](arduino/EspNowNode/wiring-node4.svg)（SVG） | ESP-NOW 节点 1~4 接线图（PNG 便于手机/微信查看，SVG 便于放大打印） |

## 开发底线（新增功能必须遵守）

- **不得额外占用内部 RAM**，不得让聊天/拍照上传/视频流/音频/Arduino 通信这些既有功能变慢。
- 落地：任务栈放 PSRAM（`xTaskCreateWithCaps` / `esp_pthread` 栈 caps）；资源按需创建、空闲自毁；旁路功能（如钉钉推送）单并发 + 失败退避 + 主链路忙时只入队不发送。
- 验收：改动前后对比 `heap_caps_get_free_size(MALLOC_CAP_INTERNAL)`，并在提交说明里报差值。

## 快速开始

```bash
# 1) 编译（推荐走构建脚本，会按 config.json 生成 sdkconfig）
python scripts/build.py bread-compact-wifi-s3cam-airobot --name bread-compact-wifi-s3cam-airobot

# 2) 烧录 + 看日志
idf.py -p <PORT> flash monitor

# 3) （可选）刷 assets 主题包，只写 0x800000，不动固件；日常迭代请用 app-flash，避免覆盖主题包
esptool.exe --chip esp32s3 -p COM4 -b 460800 write-flash --flash-mode dio --flash-freq 80m --flash-size 16MB \
  0x800000 main\boards\bread-compact-wifi-s3cam-airobot\bin\assets-240-280.bin
```

> 第 3 步的地址/参数说明、`idf.py flash` 与主题包的覆盖关系、用 menuconfig 把主题包接进 `idf.py flash`，
> 均见 [02 编译与烧录 → 刷写 assets 主题包](docs/02-build-and-flash.md)。

> ⚠️ 本板相机**直出 JPEG**，必须启用 `CONFIG_XIAOZHI_CAMERA_ALLOW_JPEG_INPUT=y`，
> 否则拍照会报 `image_to_jpeg: unsupported format: 0x4745504a`。
> 配置方法与验证命令见 [05 摄像头 → 该开关怎么配](docs/05-camera.md)；
> 修改 `config.json` 后为什么 `idf.py build` 不生效见 [10 踩坑记录](docs/10-pitfalls.md)。
>
> 本板文档中的相对路径（如 `arduino/`、`bin/`、`web/`、`scripts/`）均相对本板目录
> `main/boards/bread-compact-wifi-s3cam-airobot/`。

## 常见问题速查

| 现象 | 去看 |
|------|------|
| 接线不确定 / 引脚冲突 | [01 硬件与接线](docs/01-hardware.md) |
| 编译报错、换板子、换屏幕、打包 bin | [02 环境准备、编译与烧录](docs/02-build-and-flash.md) |
| 拍照失败 / 实时视频出不了画 / 照片红蓝互换 | [05 摄像头、拍照与相册](docs/05-camera.md)、[踩坑 16~23](docs/10-pitfalls.md) |
| 改了 `config.json` 但配置没生效 | [10 踩坑记录](docs/10-pitfalls.md) |
| TF 卡歌曲卡顿、唤醒失灵 | [04 TF 卡本地音乐](docs/04-tfcard-music.md) |
| Arduino 上传失败 / AI 一直摇头 / web 遥控失效 | [10 踩坑记录](docs/10-pitfalls.md)、[arduino/MecanumRobot/README.md](arduino/MecanumRobot/README.md) |
| ESP-NOW 节点接不上 / 不播报 | [06 网络状态与 ESP-NOW](docs/06-espnow-and-network.md)、[arduino/EspNowNode/README.md](arduino/EspNowNode/README.md) |
| 告警页面读不到配置 / 开钉钉后聊天连不上、拍照上传超时 | [07 钉钉报警](docs/07-alarm-and-dingtalk.md)、[踩坑 24](docs/10-pitfalls.md) |
| 一触发播报就 PANIC 重启（PSRAM 栈任务写 NVS） | [踩坑 26](docs/10-pitfalls.md) |
| 节点天天「扫描中」、播报时有时无 | [踩坑 27](docs/10-pitfalls.md)、[06 ESP-NOW](docs/06-espnow-and-network.md) |
| 没触发却一直播燃气泄漏 / 温湿度正常却报高温 | [踩坑 28](docs/10-pitfalls.md) |
| 与官方上游代码合并 | [11 与上游合并提示](docs/11-upstream-merge.md) |
| 底座切换无效 / ESP-NOW 小车没反应 / 网页选小车离线 | [06 ESP-NOW](docs/06-espnow-and-network.md)、[arduino/EspNowCar/README.md](arduino/EspNowCar/README.md) |
