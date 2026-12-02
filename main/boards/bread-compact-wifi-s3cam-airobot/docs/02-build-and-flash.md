# 02 环境准备、编译与烧录

> 返回本板文档索引：[README](../README.md) · 配置不生效的坑：[10 踩坑记录](10-pitfalls.md)

## 1. 环境（必须 ESP-IDF v6.0.2）

每次新开终端先激活：

```bat
:: Windows（本机已装；也可双击 D:\Espressif\idf6.bat）
set IDF_TOOLS_PATH=D:\Espressif && set IDF_PYTHON_ENV_PATH=D:\Espressif\python_env\idf6.0_py3.12_env && call D:\Espressif\frameworks\esp-idf-v6.0.2\export.bat
```

```bash
# macOS / Linux
source ~/esp/v6.0.2/esp-idf/export.sh
```

```bash
idf.py --version    # 必须输出 ESP-IDF v6.0.2；带 "-dirty" 只是仓库有改动，正常
```

> `IDF_PYTHON_ENV_PATH` 必须指向 v6 的 `idf6.0_py3.12_env`（与 v5.5 的 `idf5.5_py3.11_env` 隔离），写错会误用 v5.5 环境报依赖缺失。

## 2. 构建

### 2.1 推荐：`scripts/build.py`（自动套用 config.json）

```bash
python scripts/build.py bread-compact-wifi-s3cam-airobot --name bread-compact-wifi-s3cam-airobot
```

- `config.json` 的 `sdkconfig_append`（板子/LCD/开关）由脚本写入 sdkconfig，日常不用手配。
- 无 TF 卡变体：`--name bread-compact-wifi-s3cam-airobot-no-tfcard`。
- ⚠️ **Windows 实测本脚本会失败**：`OSError: [WinError 193] 不是有效的 Win32 应用程序`（内部 `subprocess.run(["idf.py", ...])`），且失败前已把 `sdkconfig` 改名为 `sdkconfig.old`。此时按下面 2.2 手工配置（细节见 [05 摄像头](05-camera.md)）。

### 2.2 只用 `idf.py`：这些项必须手动配

```bash
idf.py set-target esp32s3
idf.py menuconfig
```

| menuconfig 路径 | sdkconfig 键 | 默认 → 本板要求 | 漏配后果 |
|---|---|---|---|
| Xiaozhi Assistant → Board Type → *Bread Compact Wi-Fi + LCD + Camera AI Robot (面包板)* | `CONFIG_BOARD_TYPE_BREAD_COMPACT_WIFI_S3CAM_AIROBOT` | esp32s3 默认 `Bread Compact Wi-Fi` → **AI Robot 板** | 选错板子，引脚/外设全乱 |
| Xiaozhi Assistant → LCD Type → *ST7789 240x240* | `CONFIG_LCD_ST7789_240X240` | `ST7789_240X320` → **240X240** | 屏幕不亮 / 花屏 |
| Xiaozhi Assistant → Camera Configuration → *Allow JPEG Input* | `CONFIG_XIAOZHI_CAMERA_ALLOW_JPEG_INPUT` | `n` → **`y`** | **拍照必失败**：`unsupported format: 0x4745504a`（视频却正常）|
| TF Card Features → *Enable TF card features* | `CONFIG_XIAOZHI_AIROBOT_ENABLE_TF_CARD` | `y`（已是本板要求）| 无卡版仍去挂 SD 卡 |
| Component config → HTTP Server → *WebSocket server support* | `CONFIG_HTTPD_WS_SUPPORT` | `n` → **`y`** | **编译失败**（`httpd_ws_*` 未声明）|
| Component config → FAT Filesystem support → API character encoding → *API uses UTF-8 encoding* | `CONFIG_FATFS_API_ENCODING_UTF_8` | `ANSI/OEM` → **UTF-8** | TF 卡中文文件名乱码 |
| Component config → LVGL configuration → Font Usage → Enable built-in fonts → *Enable Montserrat 48* | `CONFIG_LV_FONT_MONTSERRAT_48` | `n` → **`y`** | UI 大字号字体缺失 |
| Component config → ESP PSRAM → *Try to allocate memories of WiFi and LWIP in SPIRAM firstly…* | `CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP` | `n` → **`y`** | 内部 RAM 吃紧，WiFi/拍照易失败 |
| Component config → LWIP → TCP → *Default send buffer size* / *Default receive window size* | `CONFIG_LWIP_TCP_SND_BUF_DEFAULT` / `CONFIG_LWIP_TCP_WND_DEFAULT` | `5760` / `5760` → **`2920` / `2920`** | 推流、上传卡顿 |

> “默认”指 clean 后 sdkconfig 重建时的 Kconfig 值；除 TF 卡开关外，**其余 8 项都要手改**（加粗部分）。

**验证（两处都要看到）**：

```bash
grep -E "BOARD_TYPE_BREAD_COMPACT_WIFI_S3CAM_AIROBOT|LCD_ST7789_240X240|HTTPD_WS_SUPPORT|XIAOZHI_CAMERA_ALLOW_JPEG_INPUT" sdkconfig
grep XIAOZHI_CAMERA_ALLOW_JPEG_INPUT build/config/sdkconfig.h    # → #define ... 1
```

> 摄像头镜像/翻转不用管：`build.py` 会额外写 `XIAOZHI_CAMERA_MIRROR_CONFIGURED=y` + HMIRROR/VFLIP=n；`idf.py` 方式保持默认即可（运行时可用 AI/网页改，见 05）。

### 2.3 日常迭代（最快）

```bash
idf.py build app-flash monitor              # Ctrl+] 退出 monitor
idf.py -p COM4 build app-flash monitor      # 多串口时显式指定端口
```

- `app-flash` 只写 app 分区（网页/字体等资源都编在 app 里），不动 bootloader、分区表、**assets 分区**（主题包保留）。
- 改了分区表、bootloader、或 console 相关 menuconfig → 必须 `idf.py build flash`。
- **monitor 里看不到 `ESP_LOGx`**：运行日志写内存环形缓冲，看网页「🐞 系统日志」Tab（原因见 [09](09-arduino-lower-mcu.md)）。

## 3. 日志

- 留编译日志：`idf.py build 2>&1 | tee build.log`
- 编译产物：`build/xiaozhi.bin`、`build/merged-binary.bin`
- 运行日志：见 2.3（网页日志 Tab）；串口只有上电早期 ROM/bootloader 输出

## 4. 打包合并固件（Flash Download Tool）

```powershell
python scripts\merge_bin.py
```

- 输出：`packages/<板名>[-no-tfcard]-merged-<日期>.bin`
- 内容：bootloader + 分区表 + ota_data + 资源 + app（与 `idf.py flash` 写入内容一致）
- 烧录：芯片选 **ESP32-S3** → Load 该 bin、起始地址 **`0x0`** → 选 COM → START
- 每次重新编译后要重新打包（包不会自动更新）

## 5. assets 主题包（表情 / 字体资源）

分区：`assets, data, spiffs, 0x800000, 8M`（`partitions/v2/16m.csv`）；本板包：`bin/assets-240-280.bin`。

```bat
:: 只写 assets 分区，不动固件（端口按实际，工程根目录执行）
esptool.exe --chip esp32s3 -p COM4 -b 460800 ^
  write-flash --flash-mode dio --flash-freq 80m --flash-size 16MB ^
  0x800000 main\boards\bread-compact-wifi-s3cam-airobot\bin\assets-240-280.bin
```

```sh
# macOS / Linux
esptool.py --chip esp32s3 -p /dev/cu.usbserial-XXXX -b 460800 \
  write-flash --flash-mode dio --flash-freq 80m --flash-size 16MB \
  0x800000 main/boards/bread-compact-wifi-s3cam-airobot/bin/assets-240-280.bin
```

- esptool v5（IDF v6 自带）用连字符：`write-flash`、`--before default-reset`、`--after hard-reset`；旧版是下划线 `write_flash` / `default_reset`，混用报 `invalid choice`。
- 地址不能写错（app 在 `0x20000`，写错会盖掉 app）；分区表改过要重新确认：`grep assets partitions/v2/16m.csv`。
- 校验：`esptool.exe --chip esp32s3 -p COM4 verify-flash 0x800000 <bin>`；刷完复位生效，无需重编固件。
- **`idf.py flash` 会覆盖主题包**（它把 `build/generated_assets.bin` 写到 `0x800000`）；只改代码用 `app-flash` 就不会。
- 想让 `flash` 直接刷主题包：menuconfig → Xiaozhi Assistant → Flash Assets → **Flash Custom Assets**，Custom Assets File 填 `boards/bread-compact-wifi-s3cam-airobot/bin/assets-240-280.bin`（相对 `main/`）：

  ```
  CONFIG_FLASH_CUSTOM_ASSETS=y
  CONFIG_CUSTOM_ASSETS_FILE="boards/bread-compact-wifi-s3cam-airobot/bin/assets-240-280.bin"
  ```

  Flash Assets 是 choice，只能选一项；clean/换机后回到默认 `FLASH_DEFAULT_ASSETS`，需重选。

## 6. 无 TF 卡变体

- 构建：`--name bread-compact-wifi-s3cam-airobot-no-tfcard`，或 menuconfig → `TF Card Features` 取消勾选后 `idf.py build`
- 保留：AI 对话、摄像头（拍照/翻转）、屏幕、按钮、唤醒词、Arduino 通信、IP 显示、非存储 Web 功能
- ⚠️ **引脚会变**：功放 DOUT/BCLK/LRCK 恢复 `39/40/41`（TF 版是 `3/14/46`），背光恢复 `38`（TF 版 NC）。仍按 `3/14/46` 接线会无声。

## 备查：Windows 全新安装（与 v5.5 共存于 `D:\Espressif`）

前提：`python`、`git` 在 PATH（可复用 `D:\Espressif\tools\idf-git\...\cmd\git.exe`）。

```cmd
:: ① 拉源码（国内镜像）
cd /d D:\Espressif\frameworks
git clone --branch v6.0.2 https://gitee.com/EspressifSystems/esp-idf.git esp-idf-v6.0.2

:: ② 子模块（gitee 无子模块镜像，改写为 GitHub 绝对地址）
cd /d D:\Espressif\frameworks\esp-idf-v6.0.2
python -c "import re,io; s=io.open('.gitmodules',encoding='utf-8').read(); io.open('.gitmodules','w',encoding='utf-8',newline='\n').write(re.sub(r'url = \.\./\.\./', 'url = https://github.com/', s))"
git submodule sync && git submodule update --init --recursive --depth 1

:: ③ 工具链
set IDF_PATH=D:\Espressif\frameworks\esp-idf-v6.0.2
set IDF_TOOLS_PATH=D:\Espressif
set IDF_GITHUB_ASSETS=dl.espressif.cn/github_assets
set IDF_PIP_WHEELS_URL=https://dl.espressif.com/pypi
python %IDF_PATH%\tools\idf_tools.py install --targets=all

:: ④ 独立 Python 环境（必须显式指定，勿复用 v5.5）
set IDF_PYTHON_ENV_PATH=D:\Espressif\python_env\idf6.0_py3.12_env
python %IDF_PATH%\tools\idf_tools.py install-python-env --features=core

:: ⑤ 验证
idf.py --version
```
