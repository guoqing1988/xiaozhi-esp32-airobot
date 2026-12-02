# 05 摄像头、拍照与相册

> 返回本板文档索引：[README](../README.md)

## 摄像头画面翻转（AI 控制 + 本地持久化）
- 说「画面翻转 / 镜像 / 上下翻转」→ `self.camera.set_flip`（mode: `0`=正常, `1`=左右镜像, `2`=上下翻转, `3`=旋转180）。
- 设置写入 NVS（`camera/flip`），**断电重启自动恢复该设置**。
- 实现：板级 `ApplyCameraFlip()` 开机应用 + `Esp32Camera::SetHMirror/SetVFlip`（官方 sensor 寄存器接口）。

## 网页实时视频流（MJPEG，勾选才推）

「🎮 机器人控制」面板**摇杆上方**勾选 **📹 实时视频** → 摇杆上方出现实时画面，右上角角标显示**实测帧率与分辨率**（如 `12.3fps 640×480`）；取消勾选立即停流。

> **只有真有人看时才推流**：抓帧写在 `/stream` 的 HTTP handler 循环里，**没有浏览器连着就完全不抓帧**（不占 CPU、不占射频）。
> 另外，切到别的 Tab 会主动断开画面（设备随即停止抓帧），但保留勾选，切回来自动重连。

- **技术选型（官方标准做法，不自造协议）**：
  - 设备侧用 MJPEG：`multipart/x-mixed-replace` + `httpd_resp_send_chunk`，照 `espressif/esp32-camera` README 的 `jpg_stream_httpd_handler` 与 `espressif/esp-iot-solution` 的 `video_stream_server` 示例实现（见 `local_video_stream.cc`）。
  - 前端**零解码代码**：`<img src="http://<设备IP>:81/stream">` 浏览器原生就能显示 MJPEG。
  - 独立 httpd（**端口 81**）：`/stream` 是长循环 handler，挂在主 httpd（80，跑着 WS 控制/日志/上传）上会把那条任务占死。
- **相机全程单一 JPEG 模式（本功能的关键设计，2026-09 重构）**：

  | 状态 | 相机像素格式 | LCD 预览 | 说明 |
  |---|---|---|---|
  | 全程（开机 init 一次） | `PIXFORMAT_JPEG` | ✅ | 摄像头模组**自带 JPEG 编码**：推流**零编码零拷贝**（`fb->buf` 直接发）、拍照直通上传、LCD 预览现场解码 |

  - **为什么不按需切换（旧设计的坑，真机实测）**：两种格式各自的 DMA 都要一整块**连续内部 SRAM** ——
    VGA RGB565 要 **30720** 字节，JPEG 只要 **16384**（且与分辨率无关）；
    而本板实测最大连续块只有约 **12800**，且**开过一次视频后再也不回升**。
    于是只要 deinit/Reinit 过一次，两个模式就都 init 不回来：网页拍照 500 + 视频也开不起来，**只能重启**。
    所以改成**开机按 JPEG 初始化一次，之后不再动相机**（真机日志与完整推理见踩坑 22）。
  - 相机配置只写一处：板级 `MakeCameraConfig()`。初始化用**最大档 SVGA**（帧缓冲 `fb_size = 宽×高/5`
    按初始化时的分辨率算，按最大档给后续切换才够）、质量按拍照档 12 起。
  - **推流/停流只写 sensor 寄存器**（各两次 I2C 写、零内存分配、不重启相机）：
    `ApplyVideoSensorParams()`（用户设的分辨率 + JPEG 质量）/ `ApplyPhotoSensorParams()`
    （VGA + 质量 12，即不推流时拍照的画面与以前一致）→ 所以 `video_stop` **不可能失败**。
  - **LCD 预览没丢（用户明确要求保留）**：拍照时把 JPEG 帧用 `esp_jpeg` 的 ROM 解码器解成 RGB565（1/2 缩放）
    挂给 LVGL，见 `Esp32Camera` 文件头的 `DecodeJpegPreview()`；解码只在拍照路径做（httpd/MCP 任务），
    输出留在 PSRAM、草稿纸用静态 `work[3100]`（**不占内部堆**）。
  - JPEG 直通**不自己造**：靠上游 `image_to_jpeg.cpp` 自带的直通分支（需开 `CONFIG_XIAOZHI_CAMERA_ALLOW_JPEG_INPUT`，
    回调形状与软件编码完全一致）—— 这样 `esp32_camera.cc` 里 `Explain()`/`EncodeCurrentFrameToJpeg()`
    都能保持上游原样（合并官方代码时冲突面最小）。**怎么开见下**。
  - **拍照后必须归还驱动帧（`fb_count=1` 的硬约束，2026-09 真机踩坑）**：`Capture()` 借走的是驱动**唯一**
    那块帧缓冲，用完要由 `ReleaseCurrentFrame()` 显式还回去（AI 拍照在 `Explain()` 出口自动还、
    网页拍照在编码后还）。攥着不放 → cam_hal 没空闲缓冲可采集 → 视频流每 ~4 秒刷一次
    `cam_hal: Failed to get frame: timeout` + `LocalVideo: fb_get failed`，**只能重启**。
    现象、根因与验证判据见踩坑 23。

### ▶ `CONFIG_XIAOZHI_CAMERA_ALLOW_JPEG_INPUT` 怎么配（本板必须开）

**它是什么**：上游开关（`main/Kconfig.projbuild` → `Xiaozhi Assistant` → `Camera Configuration` →
`Allow JPEG Input`，**默认 n**，上游是给 USB 摄像头用的）：开启后 `image_to_jpeg_cb()` 遇到
`V4L2_PIX_FMT_JPEG` 就直接把这一整帧按回调投出去（`cb(0,整张)` + `cb(1,哨兵)`），不再送进软件编码器。
本板相机直出 JPEG，就靠它把 JPEG 帧原样送到上传链路。

**推荐做法：写在 `config.json`（已加好），用构建脚本生成 sdkconfig**

两个变体的 `sdkconfig_append` 里都有这一行；**不要手改 `sdkconfig`**（它是生成物、不入库、clean 就没了）：

```jsonc
// main/boards/bread-compact-wifi-s3cam-airobot/config.json
"sdkconfig_append": [
    ...,
    "CONFIG_XIAOZHI_CAMERA_ALLOW_JPEG_INPUT=y",
    ...
]
```

```sh
# ⚠️ 改完 config.json 必须走构建脚本：idf.py build 根本不读 config.json（见踩坑「改 config.json 后 idf.py build 不生效」）
source ~/esp/v6.0.2/esp-idf/export.sh
python3 scripts/build.py bread-compact-wifi-s3cam-airobot --name bread-compact-wifi-s3cam-airobot
#  无 TF 卡变体：  --name bread-compact-wifi-s3cam-airobot-no-tfcard

# 验证：sdkconfig 与生成头里都应该是 y / 1
grep CONFIG_XIAOZHI_CAMERA_ALLOW_JPEG_INPUT sdkconfig          # → CONFIG_XIAOZHI_CAMERA_ALLOW_JPEG_INPUT=y
grep XIAOZHI_CAMERA_ALLOW_JPEG_INPUT build/config/sdkconfig.h  # → #define CONFIG_XIAOZHI_CAMERA_ALLOW_JPEG_INPUT 1
```

生成一次后，日常照旧 `idf.py build` 即可（该项已在 `sdkconfig` 里，不会丢）。

**⚠ 构建脚本跑不起来时（Windows 实测：`OSError: [WinError 193]`）**

`scripts/build.py` 内部直接用 `subprocess.run(["idf.py", ...])` 调 idf.py，Windows 下 `idf.py` 是无扩展名脚本，会抛 `WinError 193 不是有效的 Win32 应用程序` —— 于是 `config.json` 永远同步不进 `sdkconfig`，拍照就会报 `unsupported format: 0x4745504a`。此时两条可用做法：

```bat
:: 做法 A（最省事）：直接补进 sdkconfig（生成物、不入库），再编译
:: 把 sdkconfig 里这一行的 n 改成 y（没有这行就自己加一行）
CONFIG_XIAOZHI_CAMERA_ALLOW_JPEG_INPUT=y
idf.py build
```

```bat
:: 做法 B（正规）：走 build.py 同样的 SDKCONFIG_DEFAULTS，但必须先把旧 sdkconfig 移走
:: 否则旧值 n 优先，defaults 里的 y 不会生效
move sdkconfig sdkconfig.bak
idf.py -DIDF_TARGET=esp32s3 "-DSDKCONFIG_DEFAULTS=sdkconfig.defaults;build/xiaozhi-build.sdkconfig.defaults" -DBOARD_NAME=bread-compact-wifi-s3cam-airobot reconfigure
idf.py build
```

> 做法 B 里 `build/xiaozhi-build.sdkconfig.defaults` 是 `build.py` 失败前已经生成好的配置片段（含
> `CONFIG_XIAOZHI_CAMERA_ALLOW_JPEG_INPUT=y`）。该文件不存在时，就在工程根目录重新跑一次
> `python scripts/build.py bread-compact-wifi-s3cam-airobot --name bread-compact-wifi-s3cam-airobot`，
> 它会先写片段再在 `idf.py` 调用处失败 —— 片段留下了，按做法 B 继续即可。
> 无论哪种做法，**编译后必须验证下面两条**（宏没进 `build/config/sdkconfig.h` 就是没生效）：

```sh
grep CONFIG_XIAOZHI_CAMERA_ALLOW_JPEG_INPUT sdkconfig          # → CONFIG_XIAOZHI_CAMERA_ALLOW_JPEG_INPUT=y
grep XIAOZHI_CAMERA_ALLOW_JPEG_INPUT build/config/sdkconfig.h  # → #define CONFIG_XIAOZHI_CAMERA_ALLOW_JPEG_INPUT 1
```

**手动方式（备查）**：`idf.py menuconfig` → **Xiaozhi Assistant → Camera Configuration → [*] Allow JPEG Input**。
⚠️ 别与 `XIAOZHI_ENABLE_ROTATE_CAMERA_IMAGE` 同时开（上游 help 明确说明二者不兼容；本板该项为 `n`）；
`XIAOZHI_ENABLE_HARDWARE_JPEG_DECODER` 虽然 `depends on` 它，但只在 P4 可用，S3 上不会被自动打开。

**没开（或 sdkconfig 陈旧）会怎样**：JPEG 帧被当成“原始像素”送进软件编码器 →
日志 `image_to_jpeg: unsupported format: 0x4745504a`（小端就是 `'JPEG'`）+ `EncodeCurrentFrameToJpeg: JPEG encode failed`
→ **网页拍照 500、AI 拍照失败**；而**推流仍旧正常**（推流直接发 `fb->buf`，不经编码器）——
所以“视频好好的、拍照却 500”时要第一个查这里。
- **帧率/分辨率角标**：浏览器对 MJPEG `<img>` 不暴露逐帧事件、拿不到帧率 → 由**设备侧统计**（滚动 1 秒窗口）经**已有 WebSocket** 每秒推一次 `{"video":1,"fps":…,"w":…,"h":…}`，前端更新角标；停止时推 `{"video":0}` 收回角标。
- **帧率 20fps + 低延时三件套（FPV 遥控用途）**：这条功能的实际用途是**网页遥控机器人走位**（第一视角），
  **延时优先**；实测场景里开视频时不会同时做家里的 ESP-NOW 控制，所以不必为节点控制留空口。为此做了：
  1. 帧率上限 20fps（`local_video_stream.cc` 的 `s_target_fps`，默认 20，网页「⚙️ 视频设置」可改）。实际还受 OV2640 出帧能力限制（VGA JPEG 约 15~20fps），看画面角标即可。
  2. **禁用 Nagle**（`TCP_NODELAY`）：否则内核要攒够一个 MSS 才发，每帧白等几十毫秒；摇杆小包也不再被视频大帧拖在发送缓冲里。
  3. 取帧用 `CAMERA_GRAB_LATEST`，且**落后了不补帧**——宁可丢一帧，也不让队列堆积把延时越拖越长（遥控最忌延迟持续增长）。
- **与 ESP-NOW 节点控制的关系**：两者共用同一个 2.4G 射频，开视频时节点指令会被大帧排队拖慢。
  若确实要同时用（一边看视频一边管家里的节点），把帧率调低（如 12fps）给节点控制让出空口。
- **网页直接改参数（不用重烧固件）**：视频画面**左上角 ⚙️** 打开设置弹窗，改完即时生效：

  | 设置项 | 可选值 | 生效方式 |
  |---|---|---|
  | 分辨率 | 320×240 / 640×480 / 800×600 | **立即生效**（sensor 换分辨率，不重启相机）|

  > 四项参数都是**原地生效、画面不断流**，前端也不需要重连画面：MJPEG 流里每帧都是独立 JPEG（自带尺寸），
  > 浏览器是逐帧解码替换显示的。
  | 帧率上限 | 5 / 10 / 15 / 20 / 25 fps | **立即生效**（下一帧）|
  | 质量（JPEG）| 清晰 / 默认 / 标准 / 省流 | **立即生效**（只写 sensor 寄存器，不重启相机）|
  | 左右镜像 / 上下翻转 | 勾选 | **立即生效** |

  - 参数存**设备 NVS**（`video` 命名空间；镜像复用 `camera/flip`）：改一次永久有效，断电重启仍生效。
  - **为什么四项都能动态改**（依据驱动源码）：
    - 帧率：只是推流的软件节流（每帧算间隔），纯软件。
    - 镜像/翻转：`ov2640.c` 的 `set_hmirror`/`set_vflip` 只写 sensor 寄存器。
    - 画质：`ov2640.c:334` 的 `set_quality` 只写一行寄存器 `QS`，不碰缓冲。
    - 分辨率：**JPEG 模式下 DMA 缓冲固定 16KB**（`esp32s3/ll_cam.c` 的 `dma_half_buffer_cnt = 16` × 1024，与分辨率无关），
      帧缓冲 `fb_size = 宽×高/5` 按**初始化时**的分辨率算（`cam_hal.c:588`）。
      所以初始化就按**最大档 SVGA**（94KB PSRAM），之后用 sensor 的 `set_framesize`
      在 QVGA~SVGA 之间随便切，**不用重启相机**（只写 I2C 寄存器，下一帧生效）。
    - 反例（踩过的坑）：若按**当前**分辨率初始化再往大改，会触发 `cam_hal` 的 `FB-OVF`
      并 `ll_cam_stop()` 把相机停摆，所以必须按最大档初始化。
    - 代价：帧缓冲固定 94KB PSRAM（SVGA 档；旧实现只在推流时段才这么大，现在全程占用）。
      **内部 RAM 反而更省**：单一 JPEG 模式的 DMA 恒为 16KB（旧实现待机时是 RGB565 的 30KB）。
  - **镜像/翻转与 AI 工具 `self.camera.set_flip` 共用同一份 NVS**（位含义：bit0=左右镜像 bit1=上下翻转），
    所以网页改的、AI 改的、开机读回的是同一个值，不会两套配置打架。
  - 想再降延时：弹窗里把分辨率降到 320×240、或质量调「省流」（单帧越小传输越快，延时越低）。
- **没连设备也能用**：
  - 勾选「实时视频」**立刻出现视频框**（不等设备回应）；连不上时框里显示「接口不可用：未连接设备…」，
    不会出现“勾不上 / 空白 / 浏览器破图图标”。
  - ⚙️ 设置弹窗**离线也能打开**：用浏览器 localStorage 缓存上次保存的值回显（从未保存过则显示设备默认值
    640×480 / 20fps / 默认质量 / 不翻转）；设备连上后以设备为准。离线时点「应用」会提示“设置已暂存，
    连上设备后再点一次”。
- **同时只服务一个观众**：本板 `fb_count=1`（帧池只有一块），第二个连接直接返回 `503`。
- **关页面自动停流**：WS 客户端归零（关页面/断网）时板级自动 `VideoStreamStop()`。
  **这只是为了不白白抓帧**（省 CPU 与空口）—— 相机不用切模式，所以拖不拖流都不影响拍照。
- **接口**：WS action `{"action":"video_start"}` / `{"action":"video_stop"}`；流地址 `GET http://<设备IP>:81/stream`。
- **排查**：
  - 勾选后画面不出来 → 浏览器直接打开 `http://<设备IP>:81/stream` 试：能出图说明是前端问题；不出图看网页日志（级别开到「信息」）里 `LocalVideo` 的报错。
  - 拍照时日志出现 `Esp32Camera: JPEG preview decode failed` → JPEG 帧没解成预览图。
    **照片本身仍正常**（网页能看到、AI 也能识别），只是 LCD 上没那一张；先看上一行 `Captured frame: …` 的 `len` 是否正常。
  - **LCD 预览颜色反了（红蓝互换）** → `DecodeJpegPreview()` 里的 `swap_color_bytes`（0/1）与 LVGL 期望的字节序不一致，改成另一个试。
  - 日志 **每 ~4 秒成对**刷 `cam_hal: Failed to get frame: timeout` + `LocalVideo: fb_get failed`，
    且「停流→重开」也救不回来 → 不是网络/编码问题，而是驱动侧**已经没有可用帧**（本板 `fb_count=1`，
    那块帧被拍照链路借走后没归还，相机就此停摆，只能重启）—— 见踩坑 23（已由 `ReleaseCurrentFrame()` 修复）。

### ⚠️ PSRAM DMA 模式（`CONFIG_CAMERA_PSRAM_DMA`）：**实测不可用，不要开**

**背景（为什么曾想开它）**：相机 DMA 缓冲必须在**内部 SRAM** —— 实测 **RGB565 要 30720 字节、JPEG 只要 16384 字节**
（且与分辨率无关，推导见踩坑 22）；而本板内部 SRAM 空载只剩 20~25KB，旧实现“开视频切 JPEG、停流切回 RGB565”
在 deinit 之后就拿不到那块连续内存（真机日志：`cam_dma_config: DMA buffer 30720 Byte malloc failed,
the current largest free block:12800 Byte`）→ 相机停在不可用状态 → **拍照 / AI 拍照全部 500**（详见踩坑 22）。

> 2026-09 起本板改为**单一 JPEG 模式**（开机 init 一次，之后不再 deinit/Reinit），上述“切模式导致分配失败”的路径已不存在。
> 本节保留是因为它记录了一个**踩过的坑**：为省内存去开 PSRAM DMA，结果视频流完全不能用 —— “机理上说得通”不等于实测可行。
8MB PSRAM 表面上看帮不上忙：IDF 里 PSRAM 区域**不带 `MALLOC_CAP_DMA`**（`memory_layout.c`），
而 esp32-camera 的 DMA 缓冲写死用 `MALLOC_CAP_DMA` 分配（`cam_hal.c:522`）——
驱动另提供了一个“PSRAM 直采”模式来绕过它（`CONFIG_CAMERA_PSRAM_DMA`，组件 Kconfig 默认 `n`）。

**实测结论（2026-09，本板 OV2640 + IDF v6.0.2）：开启后实时视频完全不能用；关流后拍照仍然 500。已回退。**
该项默认 `n` 是有原因的：**不要开**。（`CAMERA_PSRAM_DMA_ENABLED = CONFIG_CAMERA_PSRAM_DMA`，
`cam_hal.c:58-64` —— 开了就真的会走 psram_mode，不是没生效。）

**它为什么在这里坏（源码层面的机理，供后人参考）**：
- 开了之后 JPEG 模式的 DMA 链从 **16 × 1024 字节**变成 **`recv_size / 1024` 个节点**
  （SVGA 时 `800×600/5 = 96000` → **93 个描述符**，`esp32s3/ll_cam.c` 的 `ll_cam_dma_sizes`），
  而且全部**直接链到 PSRAM 帧缓冲**（`cam_hal.c:510-516`），改由 GDMA 直接写 PSRAM。
- 对齐依赖 `ll_cam_get_dma_align()`：`16 << GDMA.channel[].in.conf1.in_ext_mem_bk_size`
  （`esp32s3/ll_cam.c:455`）—— 访问外部存储的 burst 配置没按预期生效时，
  PSRAM 侧的对齐 / cache 一致性就会出问题（本板 `CONFIG_ESP32S3_DATA_CACHE_LINE_64B=y`）。
- 即：**“让 DMA 直接写 PSRAM”这条路在本板 + 本 IDF 版本下没走通**，不是配置写错。

**如何回退**（若已开）：

```
idf.py menuconfig → Component config → Camera configuration
  → [ ] Enable PSRAM DMA mode by default      # 取消勾选
idf.py build
```

回退后确认 `sdkconfig` 里是 `# CONFIG_CAMERA_PSRAM_DMA is not set`。

> ⚠️ 不要为了“记住这个设置”把它写进 `config.json` / `sdkconfig.defaults`：
> 它是**已验证会坏**的模式，写进持久入口等于把坑固化给以后的自己和别人。
> （它原本只存在本地 `sdkconfig` 里，而 `sdkconfig` 是构建生成物、不入库，所以回退后不会残留。）

**如果以后真要再试它**（需先接 USB 串口看 `cam_hal` / `ll_cam` 的报错）：
先只验证“开视频能不能出画面”，不要在同一轮里同时验证拍照；日记里重点看 `fb_get failed`、
`FB-OVF`、`cam_dma_config`、以及 “PSRAM DMA mode enabled” 这行后面跟的第一个错误。

## 网页拍照（按钮 + 页面显示照片）

「📷 照片」Tab 点 **📷 拍照** → 照片直接显示在按钮下方（同一张也会出现在 LCD 上，因为复用了带预览的抓帧路径）。
显示区右侧的 **🧹 清空** 只清页面上的这一张（隐藏显示区 + 去掉 `<img>` 的 src）——
**设备 PSRAM 里的 JPEG 和卡上的照片都不动**，删卡上照片用相册的「🗑 清空本相册」（两者很容易接错，已在单测里钉住）。

有 TF 卡时这张照片还会**存到卡上**（图片下方会显示「已存卡：`20260917_153002.jpg`（3/100）」），
并在当次相册选的是「网页拍照」时**自动刷新下方网格**（否则刚拍的这张要手动点「🔄 刷新」才出现）；
历史照片在同一个 Tab 的网格里翻看——见下方「照片相册」。

> 2026-09 之前拍照按钮/显示区在「🎮 机器人控制」面板，现已搬到「📷 照片」Tab：拍出来的照片本就存在这个 Tab 的相册里，
> 控件留在机器人面板会让人拍完还得切 Tab 才看得到。

- **接口**：`POST /photo/take` 触发抓帧+编码；`GET /photo.jpg` 取最近一次 JPEG。
- **实现**：`LocalPhotoCapture()`（`local_photo.cc`）→ `Esp32Camera::Capture()` 抓帧 →
  `EncodeCurrentFrameToJpeg()` 把这一帧写进 **PSRAM 常驻缓冲**（128KB 配额，VGA JPEG 通常 30~60KB）→ 页面用
  `<img src="/photo.jpg?t=时间戳">` 拉取显示。全程**不占用内部 SRAM**（相机的 JPEG 与输出缓冲都在 PSRAM）。
  本板相机直出 JPEG，所以这一步是**直通透传**（靠 `CONFIG_XIAOZHI_CAMERA_ALLOW_JPEG_INPUT`，不再跑软件编码器）。
- **为什么不多开一块帧缓冲**：`cam_hal` 每帧需要一整块连续 **DMA 内部 RAM**（本板 JPEG 模式为 16384 字节，
  旧 RGB565 模式为 30720），`fb_count` 从 1 改成 2 会多占这么多内部 SRAM——本板本来就只有几十 KB、
  实测最大连续块只有 ~12800，不能这么花。因此改为**复用已捕获的那一帧**做输出
  （为此在 `Esp32Camera` 上新增了纯增量方法 `EncodeCurrentFrameToJpeg()`，不改任何现有函数，
  其它用同一份 `esp32_camera.cc` 的板子行为不变）。
- **LCD 预览**：`Capture()` 里对 JPEG 帧解码（`DecodeJpegPreview()`，1/2 缩放）挂给 LVGL，
  所以拍照时 LCD 上会出现这张图（用户明确要求保留这个行为）。
- **与 AI 拍照的关系**：两条路复用同一个 camera 驱动，设备侧已加**带超时的互斥**（300ms）。同一时刻点按钮又喊 AI 拍照，可能有一次失败（按钮弹「拍照失败」/AI 回报网络问题），**不会重启**，重试即可。
- **排查**：
  - 点了按钮没反应 → 看网页系统日志（级别调到「信息」）有没有 `Esp32Camera: Captured frame`；没有则是 httpd/互斥超时。
  - **颜色不对（红蓝互换）** → 两条链路分开查：
    - **照片（网页/AI 看到的）** 颜色反：直通上传不做任何颜色变换，所以只能是**sensor 侧**的
      `SetHMirror/SetVFlip` 或 ISP 配置不对；RGB565 时代的“编码源用错 `encode_buf_`”已不适用于本板。
    - **LCD 预览**颜色反：`DecodeJpegPreview()` 里的 `swap_color_bytes`（0/1）与 LVGL 期望的字节序不一致，换另一个值试一试（不影响照片）。
  - 照片是上一张 → 浏览器缓存：`/photo.jpg` 已带 `Cache-Control: no-store`，前端也加了时间戳；若仍出现请检查代理缓存。

## 照片相册（TF 卡留档 + 网页查看）

> 仅 TF 卡功能开启时生效（与本地音乐/上传页同开关 `CONFIG_XIAOZHI_AIROBOT_ENABLE_TF_CARD`）。

有 TF 卡时，拍的照片会**存到卡上**，并在网页新增的「📷 照片」Tab 里翻看。

- **目录分工**：网页按钮拍的 → `/sdcard/photos/`；AI 语音拍的 → `/sdcard/photos_ai/`。分开存，便于分别管理和清理。
- **保留量**：每目录最多 **100** 张（VGA JPEG 约 30~60KB，100 张 ≈ 5MB），**写卡成功后**超出部分自动删除最旧的——所以卡不会被照片塞满。
- **文件名**：时间已同步（联网 NTP 后）→ `20260917_153002.jpg`（一眼看出拍摄时间）；刚开机还没同步时 → `P_0001.jpg`（扫目录取最大编号+1），避免同一秒的照片互相覆盖。
- **AI 拍照存卡开关**：默认**开**。网页「📷 照片」里的「AI 拍照也存卡」勾选框，或对 AI 说「关掉 AI 拍照存卡」→ `self.camera.ai_save`（`on`: 1=开, 0=关）。设置写入 NVS（`photo/ai_save`），断电保留。
- **接口**（也可直接用 curl / 小程序）：
  - `GET /photos?kind=web|ai` → `{"ok":true,"kind":"web","ai_save":1,"count":37,"limit":100,"items":[{"name":…,"size":…,"mtime":…}]}`
  - `GET /photos/file?kind=web&name=20260917_153002.jpg` → 单张 JPEG（`no-store`）
  - `POST /photos` → `{"action":"delete","kind":"web","name":"…"}` / `{"action":"clear","kind":"web"}` / `{"action":"ai_save","on":1}` / `{"action":"status"}`
- **页面行为**：网格 **12 张/批**，滚到底自动加载下一批（另有「加载更多」按钮兼底）；点图放大（再点关闭）；每张右上角 `×` 删除；顶部可切「网页/AI」相册、显示 `n/100 张 · 占用`、清空本相册（二次确认）。
- **不插卡时**：拍照照旧（只存 PSRAM，页面显示当次那张），状态提示「仅显示（未插卡或写卡失败）」；相册 Tab 里没有照片。
- **实现**：板级 `photo_store.h/.cc`（目录、命名、写、列、删、滚动清理、开关）+ `http_upload_server.cc` 的 `/photos` 路由；AI 拍照留档靠共享 `Esp32Camera` 新增的**纯增量**观察者 `SetJpegObserver()`（默认空回调 → 其它共用 `esp32_camera.cc` 的板子行为不变），在拿到完整 JPEG 的回调里**当场同步写卡**。

### 排查（照片相关）

- **提示「仅显示（未插卡或写卡失败）」** → 卡没挂载或写入失败：先用「🎵 歌曲管理」确认能列出卡上文件（同一个挂载点）；卡满/只读也会这样。
- **相册里看不到刚拍的 AI 照片** → 先确认「AI 拍照也存卡」是勾上的；对 AI 说「打开 AI 拍照存卡」可恢复默认。
- **照片颜色反了** → 编码源问题，见「网页拍照」排查（RGB565 字节序在 `Capture()` 里就已处理好，编码时**不要**再换一次）。
- **张数超过 100** → 正常不会；若出现，是清理失败（如卡只读），删掉几张或检查卡。
- **一让 AI 拍照就重启** → 接串口看 backtrace，这是两种完全不同的死法（「共网拍照正常、
  只有 AI 拍照崩」是它们共同的症状：AI 拍照多了「上传给大模型解释」这条 HTTP 路径）：
  - `vApplicationStackOverflowHook` / `A stack overflow in task pthread` → 编码线程栈溢出，见踩坑 18；
  - `xQueueSemaphoreTake` / `OnTcpDisconnected` → ml307 `HttpClient` 析构竞态，见踩坑 19。
- **拍完照后实时视频再也出不了画**（照片本身正常）→ 驱动帧用完没归还，相机停摆：日志每 ~4 秒成对刷
  `cam_hal: Failed to get frame: timeout` + `LocalVideo: fb_get failed`，且「停流→重开」也无效，只能重启。
  见踩坑 23（已在 `ReleaseCurrentFrame()` 修复）。
