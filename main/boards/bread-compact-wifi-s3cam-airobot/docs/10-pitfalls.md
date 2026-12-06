# 10 踩坑记录

> 返回本板文档索引：[README](../README.md)

## ⚠️ 踩坑记录

### 改 config.json 后 `idf.py build` 不生效

> **教训**：只修改 `config.json` 的 `sdkconfig_append`，再用 `idf.py build` 编译，新配置**完全不会生效**——`idf.py build` / `idf.py menuconfig` 根本不读 config.json，它只被 `scripts/build.py` 读取。本次调试 TF 卡中文文件名乱码时就因此误以为改动无效，浪费了时间。

改 Kconfig 配置有三条路径，按推荐度排序：

1. **统一用 `scripts/build.py` 构建**（推荐）：配置只写在 `config.json` 的 `sdkconfig_append`，一处维护，脚本每次重新生成 sdkconfig 自动带上。
2. **`idf.py menuconfig` 手动设置**：直观，但每次改动都要手动操作，易漏。
3. **直接改 `sdkconfig` 文件**：当前构建立即生效，但 `sdkconfig` 是构建生成物（已被 .gitignore），kconfig 在 cmake 阶段可能回写/重建，改动可能被覆盖，不推荐作为长期维护方式。

**本板实例**：TF 卡中文文件名乱码的根因是 FATFS API 编码为 ANSI/OEM(CP437，不含中文字符)，需改为 `CONFIG_FATFS_API_ENCODING_UTF_8=y`。该配置按标准做法写入两处**持久入口**：
- **`sdkconfig.defaults`**（项目级）：`idf.py build` 重建 sdkconfig 时生效；
- **`config.json` 的 `sdkconfig_append`**（本板）：`scripts/build.py` 构建时生效。

> ⚠️ **不要直接改 `sdkconfig` 文件**——它是构建生成物（`.gitignore`），`reconfigure`/`build.py` 重建时会被覆盖丢失，不是配置入口。验证方法：

```bash

# Windows PowerShell
Select-String FATFS_API_ENCODING sdkconfig

# 应看到 CONFIG_FATFS_API_ENCODING_UTF_8=y
```

**本板另一个必须开的开关（2026-09 起）**：`CONFIG_XIAOZHI_CAMERA_ALLOW_JPEG_INPUT=y`（相机直出 JPEG 的直通编码）。
它**只在 `config.json` 的 `sdkconfig_append` 里**（两个变体都有），**没有** `sdkconfig.defaults` 兜底 ——
因为那是项目级文件，开了会影响其它板（本板专属配置就该放本板 `config.json`）。
后果：拿一个**陈旧的 `sdkconfig`** 直接 `idf.py build` 编出来的固件，会表现为
**「网页拍照 500 / AI 拍照失败，而推流正常」**（日志 `image_to_jpeg: unsupported format: 0x4745504a`）。
完整配置方法、验证命令与失效症状见「网页实时视频流 → ▶ `CONFIG_XIAOZHI_CAMERA_ALLOW_JPEG_INPUT` 怎么配」。

> ⚠️ **本机（Windows + ESP-IDF v6.0.2）实测（2026-12）**：上面推荐的“第 1 条路径”当前**根本跑不起来** ——
> `scripts/build.py` 内部用 `subprocess.run(["idf.py", ...])` 调 idf.py，Windows 下报
> `OSError: [WinError 193] 不是有效的 Win32 应用程序`，**在 `_configure_build()` 阶段就退出**，而且它是先执行
> `sdkconfig → sdkconfig.old` 重命名、再调 idf.py，所以失败时**工程里会暂时没有 `sdkconfig`**（从 `sdkconfig.old` 恢复即可）。
> 后果：`config.json` 里的 `CONFIG_XIAOZHI_CAMERA_ALLOW_JPEG_INPUT=y` **永远同步不进 sdkconfig**，
> 一路 `idf.py build` 编出来的固件就是“视频正常、拍照报 `unsupported format: 0x4745504a`”。
>
> 应急做法（已实测可用）：`build.py` 在失败前已经生成好 `build/xiaozhi-build.sdkconfig.defaults`（内含本板全部配置），
> 先移走旧 sdkconfig（否则旧值优先，defaults 不生效），再用同样的 defaults 重新 configure：
>
> ```bat
> move sdkconfig sdkconfig.bak
> idf.py -DIDF_TARGET=esp32s3 "-DSDKCONFIG_DEFAULTS=sdkconfig.defaults;build/xiaozhi-build.sdkconfig.defaults" -DBOARD_NAME=bread-compact-wifi-s3cam-airobot reconfigure
> idf.py build
> ```
>
> 详见「[05 摄像头 → 构建脚本跑不起来时](05-camera.md)」。根治办法是修 `scripts/build.py` 的
> `_run_idf()`（Windows 下用 `sys.executable + idf.py` 或 `idf.py.bat` 调用）。

### 1. CH340 新驱动导致 Arduino 上传失败（`cannot set com-state`）

**现象**（Windows + CH340 方案的 UNO 克隆板，本机实测）：

- 上传报 `avrdude: ser_open(): can't set com-state for "\\.\COMx"` / `Error: unable to open port ...`；PowerShell 直接打开串口报「设备没有发挥作用」（ERROR_GEN_FAILURE）。
- **间歇性**：同一板、同一端口时好时坏；用 Mixly 先「打开串口监视器 → 关掉窗口」再上传基本能成功（即「预热」现象，可作应急 workaround）。
- 设备管理器里 CH340 **枚举正常、驱动正常**——注意：**枚举正常 ≠ 串口可用**（设备不响应 `SetCommState`）。

**根因**：WCH CH340 **新版驱动 3.8+（含 3.9.2024.9）在 Windows 11 上的驱动 bug**。avrdude 官方确认（[avrdudes/avrdude#1328](https://github.com/avrdudes/avrdude/issues/1328)，标签 `not our bug`）：Win10 一般正常、Win11 复现；**与 avrdude 版本无关**（6.3/8.0 同样受影响），不是板子/线材/代码问题。多台 Windows 电脑出现同类问题属正常。

**解决：降级 CH340 驱动到 3.5.2019.1**（官方验证可靠，一步到位）：

1. 获取驱动：本机备份在 `C:\Users\liuguoqing\Downloads\ch340_v35\wch340_v35\`；或下载 avrdude issue 附件 `wch340_v35.zip` / `https://github.com/wemos/ch340_driver`。
2. 设备管理器 → 端口(COM 和 LPT) → **USB-SERIAL CH340** → 右键 → **更新驱动程序** → 浏览我的电脑 → **让我从列表选取** → **从磁盘安装** → 选 `CH341SER.INF` → 弹警告选「仍然安装」。
3. 确认版本变为 **3.5.2019.1** → 拔插 USB 线。
4. ⚠️ **Windows 更新可能自动升回新版驱动**——若日后复现，设备管理器 → CH340 属性 → 驱动 → **回滚驱动**。

**备选方案**（仅 3.8 驱动有效，3.9 无此选项）：设备管理器 → CH340 属性 → **高级** 选项卡 → 勾选 **「Enabling the Serial Port Enumerator (SerEnum)」** → 拔插 USB。

**烧录前检查清单**：

- 端口用 `arduino-cli board list` 确认（**别用 COM1**，那是主板通信口；Arduino 在 CH340 端口上）。
- **完全退出 Mixly / Arduino IDE**（它们会独占串口；被占用时报「拒绝访问」而非上面的错误）。
- 烧录 ESP32 时保持 Arduino 接线断开（见上方「使用注意」）。

### 2. AI 重复调用 uno 工具（已修复）

**现象**：说一次“前进”，ESP32 串口发出几十次 `@go-forward-10`，机器人反复动。
**根因**：服务端 AI 无执行确认机制，对 `uno` 工具反复生成相同调用（实测 30 次、间隔约 700-900ms、JSON-RPC id 递增）；设备端每次毫秒级正确回复，**设备端无 bug**——同一日志里 `music.*` 工具全部只调用一次（同样返回 `true` 却不重复），对照即可实锤。
**修复**（ESP32 端三重机制，均在板级文件 `compact_wifi_board_s3cam_airobot.cc`）：
1. **工具描述**明确“调用本工具一次即完成整个动作并自动停止，不要重复调用”——治本，实测 AI 不再重复（前进/后退/走 20 步/特技编排均只调用一次，组合动作正常）；
2. `SendUartMessage` 返回**描述性文本**（`指令已发送: xxx` / `指令发送失败: xxx`）而非裸 `true/false`——AI 能确认执行结果；
3. **指令防抖**：相同指令在窗口内只发送一次（命中时**续期**，AI 持续重复调用也挡得住），AI 不听话也挡得住；不同指令（组合编排）不受影响。**窗口按命令类型区分**：动作类（`go-*`/`tj-*`）3 秒（特技最长约 7.5 秒，窗口须大于服务端重试间隔），状态类（`servo-*`/`speed-*`）1 秒。命中时的**回执语义**很关键——必须回“已完成”而不是“防抖/失败”，否则会把 AI 推进重试死循环，详见踩坑 15。
**排查方法备忘**：在 `McpServer::ReplyResult` 临时加一行日志打印 payload，可确认设备端每次调用都发出结果；比较重复调用 id 递增（服务器独立请求）还是相同（重发）；对比不同工具（uno 重复 vs music 正常）即可定位是设备端还是服务器端。

### 3. Web 控制与 AI 控制互斥（AI 指令 & 头部舵机失效，已修复）

**现象**：启用 web 页面机器人摇杆后，上下左右（`@drive-*`）正常，但**头部舵机 & AI 全部控制指令失效**；AI 发 `@go-*` 无反应，于是 AI 反复调用 `uno.get_status` 查询状态（因指令未生效只能反复确认）。
**根因**：Arduino 下位机 `MecanumRobot.ino` 的 `loop()` 里，`checkDriveCommand()`（处理 web 摇杆 `@drive-*`）与 `executeCommand()`（处理 AI 的 `@go-*`/`@servo-*`/`@tj-*`）**各自用 `while(Serial.available())`/`if(Serial.available())` 抢读同一串口**。而 `checkDriveCommand()` 的 `while` 会**一次性读空整个 RX 缓冲**，只识别 `drive-` 前缀，其余命令（含 AI 的 go/servo/tj）被 `continue` 丢弃，导致随后执行的 `executeCommand()` 永远读不到——AI 控制与头部舵机全部失效。web 摇杆心跳（`@drive-*`）本身能被 `checkDriveCommand` 识别，所以上下左右正常。
**修复**（Arduino）：将串口命令读取统一收敛为 `serialCommand()`，一次读一行并按前缀**分发**：`drive-*` → `handleDrive()`（保留原 web 驾驶逻辑），其余 → `handleCommand()`（原 `executeCommand` 的点动逻辑）。`loop()` 的三个分支统一调用 `serialCommand()`，不再有两个函数抢读互相吞命令。

### 4. `/uno` HTTP 接口慢（~1s，已修复）

**现象**：web 摇杆按下后 `/uno` GET 每次约 1s、POST 几百 ms~1s；“网页多控制时延迟特别高”。
**根因**：ESP32 侧 `InitializeEchoUart()` 里 `uart_driver_install(ECHO_UART_PORT_NUM, BUF_SIZE*2, 0, ...)` 的 **`tx_buffer_size=0`**（仅 128B 硬件 FIFO）。web 摇杆约 4Hz（250ms）心跳（`@drive-*`，走 `SendUartMessage(..., false)`，绕过防抖）+ AI 指令同时涌入时，`uart_write_bytes` 会因 TX FIFO 填满而**阻塞**。而 `/uno` 的 `HandleUnoGet`/`HandleUnoPost` 都运行在 **httpd 单任务** 里，一旦被阻塞，后续所有 `/uno` 请求（含 GET）**串行排队**，表现为每次调用 1s、多控制时延迟叠加。
**修复**：`uart_driver_install` 的 TX buffer 从 `0` 改为 `BUF_SIZE`（1024，软件环形缓冲），避免短时高频写阻塞 httpd。
**备注**：该修复是降低阻塞概率；若 web 心跳频率仍过高，可考虑前端加大心跳间隔或在 ESP32 侧改为非阻塞/带超时写，需实测确认。

### 5. AI 重复调用时“一直摇头 / 一直前进停不下来”（已修复）

**现象**：说一次“摇头”，机器人**一直摇**；说一次“前进”，AI 反复发 `@go-forward-*`，动作间隙电机也不停。

**根因（两个独立缺陷叠加）**：
1. **防抖不续期**（ESP32）：`SendUartMessage` 的防抖命中分支直接返回，**不刷新 `s_last_us`**，于是窗口语义变成“距上次**实际发送**的时间”。AI 每 0.9 秒重复调用一次时，每 2 次调用就放行 1 次 → **约每 1.8 秒下发一条**；而 `tj-yaotou` 本身要跑 3.5 秒、`tj-sxzw` 约 7.5 秒 → 缓冲里永远有下一条 → “一直摇”。
2. **动作执行完不刹车**（Arduino）：`moveForward()` 等只做 `runMotors(方向, t)` + `delay(t)`，**本身不停车**；旧实现靠 `loop()` 里 `handleGamepad()` 在“无手柄按键”时每轮 `stopMove(10)` 的**副作用**停车。加入 `ps2_ready` 守卫（见踩坑 6）后该副作用消失 → `@go-*` 执行完电机持续转动。

**修复**：
- ESP32：防抖命中时**刷新时间戳（续期）**——只要 AI 持续重复调用同一指令就一直拦截，停止调用超过窗口后才允许再次触发；窗口按类型区分（动作类 3 秒 / 状态类 1 秒）。中间夹了别的命令（`forward`→`left`→`forward`）不受影响。
- Arduino：`handleCommand()` 的 `go-*` 与 `tj-*` 分支末尾**显式 `stopMove(0)`**。注意**不能**加进 `moveForward()` 等函数内部——巡线的 `moveForward(0)` 和手柄的 `moveForward(10)` 都依赖“设置方向后不刹车”。

**回归防护**：`scripts/tests/test_uno_debounce.py` 用 Python 复刻防抖判定并断言 `.ino` 源码里的 `stopMove(0)`，同时固化“旧逻辑每 1.8 秒放行一条”的证据。

### 6. 无 PS2 手柄时 loop 每轮被阻塞 ≈300ms（延时根因，已修复）

**现象**：web 摇杆按下后要等半秒以上才动；舵机点一下“经常没反应”。

**根因**：`loop()` 的 `else` 分支每轮无条件调用 `handleGamepad()`，其中 `ps2x.read_gamepad()` 在**没有手柄**时会失败重试 5 次、每次失败都 `reconfig_gamepad()` + `delay(read_delay)`，而 `read_delay` 每次失败 +1（上限 10）。实测 `read_delay=10` 时单次约 250ms，加 `delay(30)` 与 `stopMove(10)` ≈ **每轮 loop 300ms**。

**为什么首帧要 600ms+**：命令到达时 loop 正阻塞在 `handleGamepad()`（最多 300ms）；该轮结束进入下一轮时 `web_drive_` 仍为 false → 又走 `else` 分支**再执行一次** `handleGamepad()`（再 300ms）→ 第三轮才进入 `web_drive_` 分支开始驱动。

**修复**（Arduino）：`setup()` 记录 `ps2_ready = (config_gamepad(...) == 0)`，`handleGamepad()` 开头 `if (!ps2_ready) return;`。
**注意（已改进）**：该守卫本身是“一次性判定”——手柄接触不良/开机时手柄还没开机导致 `config_gamepad` 失败时，手柄会**一直不可用**（旧实现每轮重试能自愈，但那正是本踩坑的根因）。现在改为**空闲时定期重试**：`loop()` 的 `else` 分支里 `ps2RetryIfNeeded()`，`ps2_ready=false` 时每 `PS2_RETRY_MS`（3 秒）重试一次。
- **为什么只在空闲时重试**：重试一次失败要阻塞约 100~250ms（`read_gamepad()` 失败重试 5 次 + `reconfig_gamepad()` + `delay(read_delay)`）。若不加条件，等于把阻塞从“每轮”换成“每 3 秒一次”，摇杆遥控仍会周期性卡顿（回归踩坑 4/6）。所以 `web_drive_` 为真（正在摇杆驾驶）或 `Serial.available()` 有命令待处理时**直接跳过**，只在真空闲时重试 → 连上之前，遥控延迟与“完全跳过轮询”时一致。
- 连上后每轮恢复 `read_gamepad()` + `delay(30)`（约 35ms/轮），这是用手柄的固有代价（见 1304 行的 loop 周期说明）。
- **状态可见**：首次连上/重连成功时打印一行 `@stat s{speed} v{servo} ps2:1`（网页「下位机指令记录」可见），没连上就是 `ps2:0`。

### 6.1 手柄接入后巡线变得“特别慢、一顿一顿”（2026-09 修复）

**现象**：手柄后插上（能被识别了）后，进入巡线功能正常巡线，但速度只有原来的 1/4 左右，且一顿一顿。

**根因**：巡线分支每轮都调 `handleGamepad()`，而手柄接上后（`ps2_ready=true`）它每轮执行 `read_gamepad()` + `delay(30)`，**无按键时还会 `stopMove(10)`**。于是每个循环：巡线刚把 4 个轮子设好方向/速度 → 手柄立刻 BRAKE 10ms → 再设 → 再 BRAKE，实际只有约 1/4 时间在转，所以又慢又颠。手柄没接时 `if (!ps2_ready) return;` 直接返回，故以前巡线正常——所以很容易让“修手柄”与“巡线变慢”看起来无关。

**修复**：`handleGamepad(bool idle_brake = true, bool wait = true)`：空闲分支（手柄自用）仍传默认值（松手即停）；巡线分支传 `handleGamepad(false, false)`——只读按键、不刹车、不 `delay(30)`。
**为何不直接不调 `handleGamepad()`**：保留“巡线中手柄可干预/急停”的设计（见巡线一节），同时消除它对巡线控制环路的干扰。
**注意**：`handleGamepad()` 里“无按键 → `stopMove(10)`”是手柄“松手即停”的实现，也是旧代码停 AI 点动的副作用（踩坑 5），**不能直接删**，只能像这样在巡线时关掉。

### 7. 待机时 web 遥控有几百毫秒延迟（WiFi 省电，已修复）

**现象**：web 摇杆/舵机**所有**命令都有几百毫秒延迟；**激活小智对话后延迟明显变小**。

**根因**：设备待机时 WiFi 处于**最大省电**。链路：`application.cc` 的 `OnAudioChannelClosed` → `SetPowerSaveLevel(LOW_POWER)` → `wifi_board.cc` → `WifiManager` → `wifi_station.cc` 的 `esp_wifi_set_ps(WIFI_PS_MAX_MODEM)`。该模式下 station 大部分时间睡眠，AP 只能把 WS 帧缓存到下一个 DTIM beacon 才下发（beacon interval 100ms 量级）→ **几百毫秒**。对话中走 `OnAudioChannelOpened` → `PERFORMANCE`（`WIFI_PS_NONE`），所以激活后延迟变小。

**修复**：web 控制页 WS 连接期间强制性能模式。
- `UnoWebApi` 新增 `on_client_change(count)` 回调；`http_upload_server.cc` 在 WS 会话登记/注销时通知板级，并用 `cfg.close_fn` 兜底 CLOSE 帧丢失（浏览器崩溃/网络中断）的情况。
- 板级 `override SetPowerSaveLevel()`：`web_control_active_` 为真时强制 `PERFORMANCE`。**必须用 override**——`Application` 在状态切换（如对话结束回 Idle）时会再把级别设回 `LOW_POWER`，只有在 override 里拦截才挡得住。

**代价**：web 页面打开期间 WiFi 不省电（功耗略增），关闭页面后自动恢复。对需要实时遥控的机器人是必要取舍。

**验证方法**：待机状态下摇杆延迟约几百毫秒 → 唤醒小智进入对话后再摇，延迟明显变小 → 即为此根因。

### 8. 舵机“拖回原角度没反应 / 回正偶发失效”（已修复）

**现象**：拖滑块到 120° → 点回正 → 再拖回 120°，舵机**完全不动**；偶尔点回正没反应且无任何提示。

**根因（两个前端缺陷）**：
1. **`lastServoDeg` 不同步**：`servoHome()` / `homeStep()` 改了滑块 UI 却没有更新拖动缓存 `lastServoDeg`，于是再拖回同一角度时 `onServoInput` 的“值未变不重复发送”判断成立 → 一条命令都不发。
2. **一次性命令静默丢失**：舵机/回正是**没有心跳重发**的一次性命令，`wsSend` 在 WS 未就绪（页面刚加载、断线重连的 1 秒窗口、切后台回来）时直接 reject，而 `servoHome()` 没有 `.catch()` → 命令静默丢弃，用户毫无感知。摇杆因为有 250ms 心跳重发，丢一条下一条补上，所以只表现为卡顿。

**修复**（`web/index.html`）：`servoHome()` / `homeStep()` 同步 `lastServoDeg`；三处舵机命令补 `.catch()` 并在失败时**回滚 `lastServoDeg`**（否则失败后拖回同一角度仍会被拦）并在页面 `#wslog` 提示“发送失败，请重试”。

### 9. web 控制一会儿后彻底失联、AI 同时失效（fd 泄漏，已修复）

**现象**：web 页面打开后摇杆/舵机**一开始灵敏**（延迟已修好），控制一会儿后**突然失联**，之后**任何控制都没反应**——包括小智 AI 语音控制。

**根因**：注册 `httpd_config_t.close_fn` 后**没有关闭 socket**。IDF 的 `httpd_sess_delete()`（`components/esp_http_server/src/httpd_sess.c`）实现是：

```c
if (hd->config.close_fn) {
    hd->config.close_fn(hd, session->fd);
} else {
    close(session->fd);          // ← 默认才关
}
```

即 **`close_fn` 是“替代”默认的 `close(fd)`，而不是“关闭前的通知”**。回调只清了 WS 登记表，于是**每个 HTTP 请求都泄漏一个 fd**；累积到 `CONFIG_LWIP_MAX_SOCKETS`（本板 16）后 `socket()` 失败 → **web 页面与小智协议（同样需要 socket）一起失联**。

**修复**：`OnWsSessionClosed()` 末尾补 `close(sockfd)`（并 `#include <unistd.h>`）。

**回归防护**：`scripts/tests/test_http_close_fn.py` 断言 `OnWsSessionClosed` 函数体必须含 `close(sockfd)`、且 `WsUnregisterClient` 不重复 close（避免双重关闭）。

**排查备忘**：“用着用着彻底没反应”的现象优先怀疑 **fd/socket 泄漏**（而非 WiFi 或内存）——可临时在 `lwip` 打印 socket 计数确认；`close_fn` 是 IDF 里少见的“替代式”回调，务必对照 `httpd_sess.c` 源码确认语义。

### 10. web 页面删除闹钟无效（已修复）

**现象**：网页「⏰ 闹钟提醒」里点「删除」，列表原样不动；偶尔又能删掉，但删掉的并不是点的那一条。
**根因**：前端 `wsSend()` 用**请求序号覆盖了消息体的 `id` 字段**：

```js
const id = wsId++;                                            // 请求序号, 1,2,3...
ws.send(JSON.stringify(Object.assign({}, obj, { id: id })));  // ← 覆盖调用方传入的 id
```

而删除闹钟恰好用 `id` 传闹钟编号（`wsSend({ action: 'alarm_remove', id: id })`）→ 服务端 `alarm_remove` 拿到的是**请求序号**而非闹钟编号：序号与编号不符时 `AlarmManager::Remove()` 查不到 → `{"ok":false}`；旧前端又不检查 `ok`、照旧刷新列表 → 表现为「删除无效且毫无提示」。若序号碰巧等于某个闹钟编号，则会**误删另一个闹钟**。
> 其它功能不受影响的原因：`music_delete` 用 `name`、`alarm_add` 无业务 id，都不与 `wsSend` 的序号字段冲突——这也是问题只出现在「删除闹钟」的原因。

**修复**：业务字段改用不与序号冲突的 `alarm_id`（前端 `delAlarm`），服务端 `alarm_remove` 优先取 `alarm_id`、回退 `id`（兼容 HTTP `/alarm` 的 `{"action":"remove","id":N}` 与旧页面缓存）；前端失败时不再静默刷新，而是提示「未找到编号 N 的闹钟」（**不在服务端加日志**：板级日志与下位机控制指令共用 UART0，打日志会干扰指令下发）。

**回归防护**：`scripts/tests/test_alarm_remove_wire.py` —— 复刻 `Object.assign` 覆盖语义 + 服务端取值逻辑，固化根因（旧字段必然取到序号）；并静态断言 `delAlarm` 使用 `alarm_id`、检查 `ok`，C++ 分支优先 `alarm_id`、且该分支**不含日志调用**。

**排查备忘**：`wsSend` 的协议是「请求序号与业务字段共用同一个 JSON 对象」，**任何业务字段都不要叫 `id`**，否则会被序号覆盖（不读 `wsSend` 实现几乎无法从现象推断）。另：`web/index.html` 经 `EMBED_FILES` 嵌入固件，改完**必须重新编译**才生效；浏览器若缓存了旧页面，删除仍会失败（旧 JS 依旧发 `id`），需强制刷新（Ctrl+F5）。

### 11. web 页面首屏歌曲列表为空（已修复）

**现象**：首次打开网页（默认「歌曲管理」）列表空白，点「刷新列表」才出来——加载入口只有 tab 点击，初始化路径上没有任何加载调用。
**修复**：`ws.onopen` 首次连上时调 `loadActivePanel()`，按当前可见面板分发（`wsFirstOpen` 保证只补一次）。
**坑**：不能写 `window.onload -> loadSongs()`——那时 `ws.readyState` 还是 `CONNECTING`，`wsSend` 直接 reject，表格会显示「接口不可用」。

### 12. web 页面头部舵机滑块不好用 / 回正值输入框点不动（已修复）

**现象**：滑块在手机上 1px≈1°、手指还挡住角度值，没法微调；`#servoHomeVal` 带 `readonly`，只能一点点调。
**修复**：滑块保留做粗调，两侧加「− / +」（每次 5°），三者共用 `setServoDeg()` 同步显示与去重下发（设备上报的 `servo` 也回填到这里）；`#servoHomeVal` 去 readonly + `onchange` 手动输入（空值/非数字回退）。
**两个坑**：
1. 滑块 `oninput` 只更新显示，`onchange`（松手）才下发——拖动时事件可达数十 Hz，每条都发会灌爆设备 httpd。
2. 发送失败**不能回滚角度基准**：`servoDeg = null` 会让下一次 `null + 5 = 5`，表现为「点一下变 5° 后卡住」（没连设备 / WS 重连窗口必现）。0 是合法角度，兜底也不能用 `||`。
**回归防护**：`scripts/tests/test_web_servo_step.py`（含 wsSend 失败路径）。

### 13. 上传中断留下截断文件，页面却提示「上传成功」（已修复）

**现象**：上传大文件（转码后的 MP3）或歌词时，若浏览器/网络中途断开，TF 卡上会留下**半个文件**，页面却显示上传成功——表现为歌曲播到一半就结束、歌词只显示前半段，且因为文件名已存在，重传时容易被误当成「覆盖成功」。
**根因**：`esp_http_server` 的 `httpd_req_recv()` 在**对端提前断开**时返回 `0`，与「body 已读满」的返回值相同；旧代码只判 `ret < 0`，截断文件于是被当成上传成功保留。
**修复**：循环结束后以 `req->content_len` 为准复核实收字节数，不一致则 `remove(path)` 并回 500 `receive interrupted`；`content_len == 0`（无 body/无长度信息，如 chunked）时只保留 `ret < 0` 判断，避免误杀正常上传。
**回归防护**：`scripts/tests/test_upload_truncation_guard.py`（固化「旧逻辑保留截断文件」+「新逻辑不误杀正常上传」）。

### 14. 删掉时钟日期小字导致开机无限重启（LVGL 对象野指针，已修复）

**现象**：为「去掉时钟上方的日期小字」，把 `date_label_` 的创建、`clock_date_text_` 成员、`LV_FONT_DECLARE(clock_bebas_date)` 声明一并删除（时间对齐偏移同时归零）。编译烧录后**开机即无限重启**：`Guru Meditation Error: LoadProhibited`，`EXCVADDR: 0x25`，崩在 `is_transformed`（`lv_obj_pos.c:1347`）。
**根因**：`addr2line` 定位到崩溃链为 LVGL 内部——`update_layout_completed_cb`（`lv_label.c:1076`）→ `lv_label_refr_text(obj)` → `lv_obj_update_layout` → `lv_obj_refr_size` → `lv_obj_invalidate` → `obj_invalidate_area_internal` → `lv_obj_tree_walk(blur_walk_cb)` → `is_transformed`。其中 `update_layout_completed_cb` 是 LVGL 挂在 **display** 上、以 label 为 `user_data` 的回调（`lv_label_set_text` 后注册，用于重启 `SCROLL_CIRCULAR` 滚动），**不随对象删除而清理**；删掉一个 label 改变了对象数量与堆分配序列，就使这个上游弱点现形（A2=`0x1d`，即 `obj->spec_attr->layer_type` 读到非法地址）。注意整条崩溃链**没有任何本板代码**，极易误判为“跟我改的无关”。
**修复**：**不删对象**——保留 `date_label_` 的创建与每分钟的文本更新（对象数量、堆分配、display 级回调注册与历史版本逐一一致），只在 `UpdateClock` 的显示分支**不再 `lv_obj_remove_flag(date_label_, LV_OBJ_FLAG_HIDDEN)`**，让它永远停在 `SetupUI` 设的 HIDDEN 状态；`clock_label_` 对齐偏移由“给日期腾位”的 `+14px` 改为 `0`，实现真正的垂直居中（纯坐标改动）。
**教训**：**本板去掉 UI 元素只改可见性（`LV_OBJ_FLAG_HIDDEN`）或坐标，不要删除 LVGL 对象的创建。** 对象数量一变，堆布局随之变化，很容易触发上游 label 回调的野指针问题——表现却是与本板代码毫无关系的 LVGL 内部崩溃。定位手段：`xtensa-esp32s3-elf-addr2line -pfiaC -e build/xiaozhi.elf <地址>`，并用 `sha256sum build/xiaozhi.elf` 与日志的 `ELF file SHA256` 比对，确认抓到的就是设备上那份固件。

### 15. AI 狂发 stop、对话卡在「说话中」约 30 秒（已修复）

**现象**：语音说「左转」，动作走了，但之后日志里 `[UNO] ! @go-stop-5` 刷 40 多次（对应云端 AI 每 0.7~1 秒调用一次 `self.uno.action`），页面底部对话文字赖着不消失、状态机停在 `speaking` 约 30 秒才回到 `listening`。

**根因（两层叠加，缺一不可）**：

1. **回执文案在暗示“动作还没完成”**：AI 左转后想停下，调 `action(0,5)`；而工具把 `stop` 也按 `steps*100` 算时长，回了「指令已发送: go-stop-5，动作约500毫秒后自动停止」。AI 读成“动作尚未完成”，于是隔一会儿再调一次确认。
2. **防抖回执是“失败语义”**：命中防抖时回「指令已发送(防抖): xxx」——**“防抖”两个字让 AI 认为没发出去**，于是继续重试；而防抖的**续期**逻辑（踩坑 5 引入）让窗口永不失效 → **AI 越试越被拦、越被拦越试，永不收敛**。工具调用不结束，对话就不会结束，状态机也就一直卡在 `speaking`（表现就是“卡在说话中，实际没声音”）。

**为何“卡在说话中”是必然的**：`speaking` 状态要等 TTS 结束/通道关闭才退出，而 AI 还在连续发工具调用轮次 → 对话不结束 → 状态机不动。**这不是音频问题**，别去查喇叭和音频通道。

**修复**（均在板级文件）：
- 防抖命中改为回**已完成语义 + 时间证据**：「该指令已于 2300 毫秒前执行完成（go-stop-5），本次重复调用已忽略，动作会自动完成并停止，无需再次调用」。单独记录 `s_last_sent_us` 是因为续期会把 `s_last_us` 一直刷成“刚刚”，报不出“多久前真正执行过”。
- `stop` 单独分支：**强制 `steps=0`**（下位机 `stopMove` 本就是立即刹车，后面的 `delay(t)` 纯属白等），回「机器人已停止，无需再次调用确认」，不再走时长文案。
- 左/右转**最小 25 步**：`turnLeft` 每步仅 10ms，AI 常用的默认 `steps=10` 只有 **100ms**，短到几乎看不出转动、也容易让 AI 误判“没执行”；与网页端左转的最小有效时长（250ms）对齐。
- 工具描述补「返回即代表已执行完毕，不要重复调用、也不要再调用本工具确认」。

**回归防护**：`scripts/tests/test_uno_debounce.py` 的 `TestAiRetryLoopFix` 断言源码不得再出现 `指令已发送(防抖)`、`stop` 必须 `steps=0`、左/右转必须钳到 25 步、`s_last_sent_us` 只能在真正写出 UART 之后更新。

**教训**：给 AI 的工具**回执不能有歧义**。“防抖/已忽略/失败”这类词会被读成“没成功”，而带**时间证据**的“已完成”才能终结重试。另外：防抖拦截本身是**正常行为**（AI 重复调用同一指令），看到 `[UNO] !` 刷屏不必惊慌，真正要盯的是**回执有没有让 AI 以为失败**。

### 16. AI 拍照片偶发重启（内部 SRAM 耗尽，2026-09 修复）

**现象**：加了网页日志功能后，让 AI 拍照，有时照片已拍成功、屏幕也显示了，ESP32 却直接重启。
网页日志在 `HttpClient: Established new connection ... cost=40` 一行后戛然而止，下一行就是开机日志
（`I (365) Display: ...`），**没有任何错误信息**；`SystemInfo` 显示 `free sram: 24579 minimal sram: 6175`。

**根因（两层叠加）**：

1. **内部 SRAM 余量被 web 功能吃掉**：本板 `free sram`（`MALLOC_CAP_INTERNAL`，**非 PSRAM**）空载只有 20~25KB。
   web 日志功能常驻占用 = 4KB 环形缓冲 + 0.5~1KB 拉取缓冲 + **httpd 任务栈 8KB** + 一条 WS 连接；
   而**拍照上传那一刻**主任务还要开一条到 `api.xiaozhi.me` 的 HTTP 连接、创建 JPEG 编码线程
   （pthread 默认栈 3KB），同时 LVGL 任务在把 640×480 RGB565 预览图缩放渲染到 240×240
   （2026-09 改单一 JPEG 模式后预览是解码好的 320×240，LVGL 侧工作量更小）——
   多方并发抢内部 SRAM，于是“有时够、有时不够”（第一次成功、第二次崩）。
   崩溃点落在没有 try/catch 的上下文（HTTP 接收任务 / LVGL 任务 / esp_timer），所以表现为直接重启。
2. **lwIP/WiFi 缓冲不能落 PSRAM**：`CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP` 默认关闭，
   8MB PSRAM 完全帮不上忙；而 `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=2048` 又把所有
   ≤2KB 的分配塞进内部 RAM，碎片化更严重。

**为何完全看不到崩溃原因（最惨的教训）**：`log_capture` 用 `esp_log_set_vprintf()` 只接管 `ESP_LOGx`；
panic 的 `Guru Meditation`、backtrace、`abort()` 消息由 IDF panic handler 用 ROM printf
**直写 UART0**，不经过该钩子 —— 网页日志**永远看不到崩溃原因**；而设备一重启，`.bss` 里的
环形缓冲又被清零，崩溃前的日志也一起没了。**结果就是“重启了但什么线索都没有”。**

**修复**：
- 环形缓冲迁到 `.noinit` 段（软重启保留崩溃前日志），并打印 `esp_reset_reason()` 分隔行指明重启原因；
  新增网页「🗑 清空设备」按钮。
- 本板 `config.json`：开 `CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP=y`，
  `LWIP_TCP_SND_BUF_DEFAULT` / `LWIP_TCP_WND_DEFAULT` 5760→2920。
  > ⚠️ **这两项只在用 `scripts/build.py` 构建时才会写进 `sdkconfig`**；`idf.py build` 不读 `config.json`，
  > 所以走 `idf.py build` 路线时它们从未生效（如上表实测）。要生效只能 `menuconfig` 手改一次，
  > 或跑一次 `build.py`（它会重建 `sdkconfig`）。
  >
  > ⚠️ 原先这里还有 `LWIP_MAX_SOCKETS=10`，**已删除**：它与 `sdkconfig.defaults` 里“故意设 16 以免
  > socket 池被占满挤掉小智 UDP 音频通道”的注释直接冲突（详见踩坑 9）。
- 日志拉取路径瘦身（原地 UTF-8 清洗代替字符串拷贝 + 缓冲 1KB→0.5KB + WS 会话上限 4→2）、
  前端拉取频率分层（展开 1s / 收起 3s）。

**排查手段（已固化）**：以后遇到偶发重启，先用网页日志的重启分隔行拿**复位原因**，
再接 USB 串口抓 backtrace（panic 输出不受网页日志开关影响）。**不要再只盯网页日志找崩溃原因。**

**回归防护**：`scripts/tests/test_airobot_log_persist.py`（`.noinit` 段、三重校验、
冷启动必须清空、复位原因必须覆盖 PANIC/看门狗/欠压）+ `test_airobot_web_photo.py`
（拍照必须复用已捕获帧、不得新增帧缓冲、JPEG 必须落 PSRAM）。

> 后续更正（见踩坑 18）：真正的根因是 **JPEG 编码线程 3KB 栈溢出**，不是内部 SRAM 耗尽。
> 本节当时只有网页日志、没抓到 backtrace，归因偏了；内存优化本身无害，但治不了这个崩溃。

### 17. 照片相册的 4 个坑（2026-09）

**① ESP32 上做不了缩略图**：JPEG 缩略图必须先解码（640×480 解码约 100~300ms + 一块解码缓冲），
而本板内部 SRAM 只有几十 KB。因此列表**直接用原图**让浏览器缩放，靠 `loading="lazy"` + 分批
（12 张/批）避免一次把 100 张全拉下来——设备是从 TF 卡**逐张**读取发送的（每张约 50KB、100~300ms），
一次全量拉图会把**单线程的 httpd 任务**卡住（连 WS 日志拉取都要排队）。

**② httpd 的 URI 通配符匹配默认关闭**：`/photos/<name>.jpg` 这种路径需要
`CONFIG_HTTPD_URI_MATCH_WILDCARD`（本项目未开启），所以文件名用 **query 参数**传
（`/photos/file?kind=web&name=…`），零额外配置。

**③ 滚动清理必须放在写卡成功之后**：先清理再写，写失败就把用户的旧照片白删了。
同理，`fwrite` 长度不符要**删掉半截文件**再返回失败（半截 JPEG 打不开，比没有更糟）。
删除/读取的文件名都要净化（拒绝 `/`、`\`、`..`，只收 `.jpg`），否则
`/photos/file?name=../../config.json` 这类请求能读走卡上其它文件。

**④ AI 拍照的 JPEG 是流式的，没有现成缓冲**：`Explain()` 边编码边入队上传，
要顺带存卡只能在编码回调拿到完整 JPEG（`index==0`）的那一刻**同步写卡**——
那个指针只在回调期间有效，记下来稍后再读就是野指针。为此在共享的 `Esp32Camera` 上
加了一个默认空的观察者 `SetJpegObserver()`（纯增量，其它板行为不变）。
写卡与上传是**并行**的（上传线程已从队列取到数据），AI 响应只慢约 100~300ms。

另一种思路是重写一遗 JPEG 去存卡（复用 `Capture()` 的帧），但会多一次编码（多 100~200ms CPU
且内存峰值更高）——本板内部 SRAM 很紧，不值得。

> ⚠ 这个观察者回调跑在 `Explain()` 的**编码线程**里，写卡是重活：该线程栈已显式放大到
> **16KB**（见踩坑 18）。改编码线程的创建方式时**别退回 `std::thread` 默认栈**（3KB 必崩）。

### 18. AI 拍照必重启（编码线程 3KB 栈溢出，2026-09 修复）

**现象**：网页「📷 拍照」一切正常，但**只要让 AI 拍照**就立刻重启。网页日志只有复位分隔行
（`设备重启 #N：PANIC 异常或 abort`），**真正的 backtrace 只有接 USB 串口才看得到**：

```
***ERROR*** A stack overflow in task pthread has been detected.
--- vApplicationStackOverflowHook
--- vTaskSwitchContext
```

**根因**：`Esp32Camera::Explain()` 用 `std::thread` 起编码线程，而 `std::thread` 底层是 pthread，
栈只有 **3KB**（`CONFIG_PTHREAD_TASK_STACK_SIZE_DEFAULT=3072`）。这条线程里要干两件重活：

1. 软件 JPEG 编码（`image_to_jpeg_cb` → esp_new_jpeg）；
2. 板级 JPEG 观察者里的**同步写 TF 卡**（照片相册那版新加的：FatFS + SDMMC + 目录清理）。

两者叠加远超 3KB → 任务 `pthread` 栈溢出 → panic 重启。同一条线程此后还背着
`JpegEncodeCb` 的入队与 `std::function` 调用，栈本来就在临界点上。

**判决性对照**：网页拍照在 **httpd 任务（栈 8192）** 里跑**同一段**编码 + 写卡代码，
从来不重启——唯一差别就是任务栈大小（这也是「网页拍照没问题、AI 拍照就崩」的原因）。

**修复**（`esp32_camera.cc`）：新增 `CreateEncoderThread()`，显式给编码线程 **16KB** 栈并优先放
PSRAM（与 `local_music_player` 的播放线程同法），任务名从 `pthread` 改成 `cam_encode`
（崩溃日志一眼认出是谁）；`esp_pthread_set_cfg()` 改的是**全局默认值**，创建完（含异常路径）
立即恢复。编码耗时日志顺带打印 `stack free=`（栈剩余字节）——接近 0 就是又快爆栈了。

**排查手段**：AI 拍照重启时先接串口看 backtrace 里的**任务名**：`pthread` = 无名 std::thread
（本条）、`cam_encode` = 本条修复后的编码线程、`httpd` = 网页拍照那条路、`music_play` = 本地音乐。
**只盯网页日志永远看不到这条 backtrace**（panic 输出由 IDF panic handler 直写 UART0）。

**回归防护**：`scripts/tests/test_airobot_camera_encode_stack.py`
（必须经 `CreateEncoderThread` 建线程、栈 ≥8KB、优先 PSRAM、创建后恢复全局默认配置、
线程必须有可辨认名字）。

**教训**：本仓库 `std::thread` 的默认栈只有 3KB，**凡是带着重活（编解码、写卡、JSON、网络）
的线程都必须显式放大栈**；尤其是往已有回调/线程里加新调用时，先问一句「这条线程的栈还剩多少」。

> 后续：栈修好后 AI 拍照又露出了下一层问题（ml307 `HttpClient` 析构竞态）——见踩坑 19。
> 两次崩溃的 backtrace 完全不同，不要混为一谈：栈那层看 `vApplicationStackOverflowHook`，
> 下一层看 `xQueueSemaphoreTake` / `OnTcpDisconnected`。

### 19. AI 拍照偶发重启（ml307 HttpClient 析构竞态，2026-09 规避）

**现象**：栈溢出修好后，AI 拍照仍会重启，且“偶发”得很有规律（重启几次后又正常几次）。
串口 backtrace **全部落在上游组件里**（本项目自己的代码一帧都没出现）：

```
assert failed: xQueueSemaphoreTake queue.c:1709 (( pxQueue ))
--- pthread_mutex_lock_internal → std::mutex::lock()
--- HttpClient::OnTcpDisconnected()        http_client.cc:281
--- HttpClient::Open(...)::{lambda()#1}    http_client.cc:213
--- EspTcp::DoDisconnect → EspTcp::ReceiveTask
```

**根因**（组件生命周期竞态，不是内存问题）：`pthread_mutex_destroy()` 会把 mutex 的 sem 置空，
断言 `pxQueue` 为空就说明 **mutex 已经被析构**；而调用它的却是 EspTcp 的 `tcp_receive` 任务
—— 对象析构后回调才到：

```
tcp_receive 任务                    主任务（Explain）
──────────────────────────────────  ─────────────────────────────────
recv 返 0（服务器关连接）            ReadAll() 返回
DoDisconnect(false)                 Close()   ← connected_ 已 false，直接 return，
  connected_ = false                             **不等接收任务退出**
  close(fd)                         Explain 返回 → unique_ptr<Http> 析构
  回调 OnTcpDisconnected() ──┐              → **mutex_ 被销毁**
                             └────→ 此刻才 lock(mutex_) → assert → 重启
```

触发条件是 `Connection: close`（`HttpClient::keep_alive_` 默认 false，`Explain()` 也没开它）：
服务器响应完就主动关连接——也就是**几乎每次拍照都会走到这条路径**，只是窗口只有**微秒级**，
命中与否取决于两条线程的相对速度。

**为什么会“先网页拍一张，AI 拍照就正常”**：网页拍照会引入几百毫秒额外活动（抓帧 + 编码 +
httpd 回图 + WS 推送），把时序错开，于是那一枪没打中。**那是躲开子弹，不是治病** —— 多试几次仍会崩。
反过来，这也是判断“偶发重启是不是竞态”的一个实用信号：**任何打乱时序的操作都能改变命中概率**。

**为什么升级组件也修不掉**：拉过 `78/esp-ml307` **main 分支**的两个文件，
`~HttpClient()`（仍只做 Close + 删 event group）与 `EspTcp::Disconnect()`（仍 `if (!connected_) return;`）
**一字未改**；上游 3.7.1/3.7.2 修的是 `ReadAll` 死锁与栈缓冲，不是这条竞态 —— 升级到 3.7.x 无效
（还带 `NetworkResult` 的破坏性 API 变更）。

**规避做法**（板级做不了：线程与对象都在共享的 `Esp32Camera::Explain()` 里）：把 Explain 的
HttpClient 改成**常驻复用**（`static std::unique_ptr<Http> explain_http`，判空只建一次）：

- 对象不析构 → `mutex_` 一直有效 → 晚一步的回调不再致命（最多一次无害的重复状态更新）；
- 下一次拍照重建 TCP 时，上一次的接收任务早已退出（间隔是“秒”，它只需“毫秒”）；
- `Close()` 一个都不能省：常驻的是**对象**不是**连接**，不关连接会占满 LWIP socket 池并把
  小智的 UDP 音频通道挤掉（踩坑 9）。

> ⚠ **这是规避，不是根治**。等上游把 `~HttpClient` / `EspTcp::Disconnect` 改成“析构前等待接收任务退出”
> 后，可以改回每次新建（代码注释里已写明，单测也会拦住“顺手改回去”）。

**排查手段**：这类崩溃的 backtrace 里看不到本项目源码 —— 只要看到 `http_client.cc` / `esp_tcp.cc`，
就是组件的 HTTP 生命周期问题，不要去查摄像头或内存。

**同类隐患（本次未动）**：`main/mcp_server.cc`（屏幕快照上传）与 `main/boards/common/esp_video.cc`
也各自 `CreateHttp(3)` 用完即弃，同一条竞态路径；本板目前只有 AI 拍照会稳定触发。

**回归防护**：`scripts/tests/test_airobot_camera_explain_http.py`（不得每次新建、常驻必须判空只建一次、
Close/超时必须保留、注释必须写明是规避）。

### 20. 歌单“整表按值拷贝”持续碎化内部 SRAM（2026-09 修复）

> **现象**：`self.music.list`（列歌单）、`self.music.search`（搜歌）以及**闹钟响铃前的判空**，
> 每次都会把整张歌单按值拷贝一份 —— N 首歌就是 N 次堆分配。而本板内部 SRAM 空载只剩
> 20~25KB、历史最低 6KB（见踩坑 16/18），歌多时这些短命小分配会不断碎化内部堆，
> 是“偶发分配失败 / 重启”的隐性来源，且**平时完全看不出来**。

**根因**：`LocalMusicPlayer::ListSongs()` 按值返回 `std::vector<std::string>`：

| 调用点 | 实际只需要 | 却做了 |
|---|---|---|
| `self.music.list` | 前 30 首歌名 + 总数 | 先拷整表 |
| `self.music.search` | 匹配的歌名 | 先拷整表 |
| 闹钟响铃前 | 判断“有没有歌” | `!ListSongs().empty()` —— **只为判空也拷整表** |

**修复**：接口改成按需访问，**锁内零拷贝**（`local_music_player.{h,cc}`）：

```cpp
bool HasSongs() const;                                        // 判空（不拷贝）
void ForEachSong(const std::function<bool(const std::string&)>& cb) const;  // 锁内遍历
```

板级三处调用点全部改走这两个接口；`ListSongs()` 已删除。

> ⚠️ **使用约束**：`ForEachSong` 的回调运行在 `songs_mutex_` 持锁状态下，
> **回调内不得再调用 `LocalMusicPlayer` 的任何方法**（`std::mutex` 非递归，会死锁）。
> 当前两处回调只做字符串拼接，安全。

**回归防护**：`scripts/tests/test_music_list_api.py` —— 拦住“把按值返回整张列表的接口加回来”、
要求遍历持锁且支持提前退出、要求板级不得再出现 `.ListSongs()`。

> **同类检查思路**：本板内部 SRAM 紧张的根因往往不是“一次性大分配”，而是**高频短命小分配**
> （`std::string` 拷贝、JSON 拼接、`vector<string>` 复制）。改内存相关代码时先问一句：
> “这个接口是不是为了判空 / 取前几个而复制了全部？”

### 21. 「关灯」偶发失效（节点侧 ESP-NOW 收包未补 `'\0'`，2026-09 修复）

**现象**：对 AI 说「关灯」，灯不灭；节点串口（115200）里动作名后面挂着乱码：

```
[收到] 主控指令（第15条）：do light offxV??
[发送] 回执·执行失败：unknown-action offxV??（第1/3次）
```

> （日志已中文化；更早的固件里这两行显示为 `[cmd] seq=15 …` 与 `[espnow] TX  (1/3) …`。）

更迷惑的是**只有部分命令失效**：调色「调成蓝色」、调暗「暗一点」一直正常，
关灯 / 开灯 / 查询（`read`）则偶发失效。

**根因**：ESP-NOW 回调给的是「**原始字节 + 长度**」，**没有字符串终止符** ——
Arduino 核心 `ESP32_NOW.cpp` 的 `_esp_now_rx_cb()` 把 IDF 的 `data`/`len` **原样透传**给
`onReceive()`（无拷贝、无补零；`esp_now_send()` 发的也是长度不含终止符的裸字节）。
而节点侧 `handleCommand()` / `nextField()` 全程是 C 字符串函数（`strcmp`/`strchr`/`strlen`）：

```cpp
// nextField()：取字段时用 strchr 找空格，找不到就 strlen
const char* sp = strchr(p, ' ');
size_t n = (sp == nullptr) ? strlen(p) : (size_t)(sp - p);   // ← 越过包尾读残留
```

**为什么只有“最后一个字段”中招**（这也是“调色正常、关灯失效”的全部原因）：

| 下行报文 | 节点解析到的 action | 结果 |
|---|---|---|
| `do light off` | `off` + 残留（无空格可截断）| ❌ `strcmp` 失败 → `err unknown-action` |
| `do light on` / `do dist read` | 同上 | ❌ |
| `do light rgb 0 0 255` | `rgb`（后面紧跟空格，截断干净）| ✅ args 虽带残留，但 `parseNums` 只挑数字 |
| `do light bright 100` | `bright` | ✅ |

残留字节来自驱动接收缓冲（上一次更长的包 / 未初始化内存），所以**命中与否是概率**，
这就是“偶发”的来源。连带影响：主控收到 `err` 会当作“节点已收到、只是执行不了”而
`CompletePending(confirmed=true)` **销账不再重传**，连 ACK 重传兜底都失效了。

**修复**：`EspNowNode.ino` 的 `onReceive()` 先拷贝到本地缓冲并按 `len` 补 `'\0'`，之后一律用该缓冲：

```cpp
char text[256];
if (len >= sizeof(text)) return;
memcpy(text, data, len);
text[len] = '\0';          // ← 关键：此后才能安全地当 C 字符串解析
```

> **对照**：主控侧 `espnow_home.cc` 的 `HandleRecv()` 一直是对的（`body[body_len] = '\0'` 后才解析），
> 只有节点侧漏了 —— 所以两侧共用一份协议文本时，**“按长度收包”这条约束必须两侧都写进注释**。

**回归防护**：`scripts/tests/test_espnow_home_protocol.py` 的
`TestEspNowPayloadTermination`（复刻“无终止符 → 最后字段被污染”，固化旧逻辑必然出错）
+ `test_node_terminates_espnow_payload_before_parsing`（源码必须 `memcpy` + 补 `'\0'`，
且拷贝后不得再把裸 `data` 当 C 字符串用）。

**教训**：ESP-NOW / UART / socket 这类“字节流 + 长度”的接口，**收到的都是裸字节，不是字符串**。
只要后面用了 `strcmp`/`strchr`/`strlen`/`printf("%s")`，就必须先按长度拷贝并补 `'\0'`；
能“大部分时候正常”只是因为没越界到非法字节而已 —— 这种 bug 永远是**概率性的、且只在某类字段上**。

### 22. 关掉实时视频后拍照必 500（相机 deinit 后再也 init 不回来，2026-09 定位并修复）

**现象**：开过「📹 实时视频」再取消勾选，切到「📷 照片」拍照 → 网页 **500**，AI 拍照也失败；
**不碰视频时一切正常**。真机日志（网页日志，级别「错误」，按时间顺序）：

```
E image_to_jpeg: unsupported format: 0x4745504a      # 0x4745504a 小端就是 'JPEG' FOURCC
E Esp32Camera: EncodeCurrentFrameToJpeg: JPEG encode failed
E cam_hal: cam_dma_config(524): DMA buffer 16384 Byte malloc failed, the current largest free block:12800 Byte
E Esp32Camera: Reinit: esp_camera_init failed with error 0xffffffff
E cam_hal: cam_dma_config(524): DMA buffer 30720 Byte malloc failed, the current largest free block:12800 Byte
E Esp32Camera: restore RGB565 camera failed
E Esp32Camera: Camera capture failed
E MCP: tools/call: Failed to capture photo
```

**关键数字（源码 + 日志双证）**：两种格式的 DMA 缓冲都要一整块**连续内部 SRAM**，而且**与分辨率无关**：

| 格式 | DMA 缓冲 | 来源（`managed_components/espressif__esp32-camera/target/esp32s3/ll_cam.c`） |
|---|---|---|
| VGA RGB565 | **30720** 字节 | `ll_cam_calc_rgb_dma()`：half buffer = 12 行 × 1280 B = 15360，`dma_buffer_size = 2 × half` = 30720 |
| JPEG（任意分辨率） | **16384** 字节 | `ll_cam_dma_sizes()`：`dma_half_buffer_cnt = 16` × 1024 = 16384 |

（RGB565 那档依赖 `CONFIG_CAMERA_DMA_BUFFER_SIZE_MAX=32768`，本板 `sdkconfig` 正是这个值；日志里的 30720 与推导吻合。）

而本板实测**最大连续块只有 12800 字节**（内部 SRAM 空载也才 20~25KB，见踩坑 16）：

```
12800  <  16384（JPEG 需要）  <  30720（RGB565 需要）   →  两种模式都 init 不回来
```

**根因链**（旧实现的致命处）：

1. **旧设计“按需切格式”**：`VideoStreamStart()` → `Reinit(PIXFORMAT_JPEG)`；`VideoStreamStop()` → `Reinit(PIXFORMAT_RGB565)`。
2. **`Reinit` = deinit + init**：`Release()` 先 `esp_camera_deinit()`，随后 init 又要同一块连续 DMA 内存。
3. **这块内存回不来**：日志里 21:48 与 21:49 两次相隔 **64 秒**，最大连续块都还是 12800 ——
   说明不是瞬时碎片，而是**开过视频之后不再回升**（内存归还了，但堆已被切碎/无法合并）。
4. **失败没有兜底**：`Reinit` 失败后相机停在“已 deinit / init 失败”的残留态，
   而 `VideoStreamStop()` **只打一行 ERROR，仍返回 `{"ok":true,"msg":"视频已关闭"}`** ——
   用户看到的是“一切正常 + 拍照莫名 500”。

**两种“拍照 500”要分清**（历史日志对照；新设计下第一种只可能是开关没开）：

| 日志 | 相机实际状态 | 为什么拍照失败 |
|---|---|---|
| `Esp32Camera: EncodeCurrentFrameToJpeg: JPEG encode failed`<br>+ `image_to_jpeg: unsupported format: 0x4745504a` | **还能取到帧** | JPEG 帧被送进不支持 JPEG 输入的软件编码器 —— 现在只可能是 `CONFIG_XIAOZHI_CAMERA_ALLOW_JPEG_INPUT` **没开**（见「网页实时视频流 → 怎么配」）|
| `Esp32Camera: Camera capture failed`<br>+ `MCP: tools/call: Failed to capture photo` | **连帧都取不到**（`streaming_on_` 仍为 true，但 `esp_camera_fb_get()` 返回 NULL，`esp32_camera.cc:153`） | 旧实现 `Reinit` 失败后相机停在“已 deinit / init 失败”的残留态；新设计不再有这条路径 |

**修复（2026-09 已实现）：相机全程单一 JPEG 模式，不再 deinit/Reinit**

| 环节 | 旧做法 | 现在 |
|---|---|---|
| 初始化 | 每次切模式重建相机 | **开机按 JPEG init 一次**（最大档 SVGA、`CAMERA_GRAB_LATEST`、`fb_count=1`）|
| 开视频 | `Reinit(JPEG)` | 只写 sensor：`set_framesize(用户档)` + `set_quality(用户质量)` |
| 停视频 | `Reinit(RGB565)`（**会失败**） | 只写 sensor：`set_framesize(VGA)` + `set_quality(12)` → **不可能失败** |
| 拍照编码 | RGB565 帧 → 软件编码 | JPEG 帧**直通**（`CONFIG_XIAOZHI_CAMERA_ALLOW_JPEG_INPUT=y`）|
| LCD 预览 | RGB565 直接给 LVGL | JPEG 用 `esp_jpeg` 的 ROM 解码器解成 RGB565（1/2 缩放）→ **预览保留** |

为什么选 JPEG 当“唯一模式”：**JPEG 的 DMA 只要 16384，比 RGB565 的 30720 少一半**，
而推流本来就要 JPEG，拍照与预览都能由 JPEG 派生出来（预览解码输出在 PSRAM、
草稿纸用静态 `work[3100]`，**不占内部堆**）。

- ~~开 `CONFIG_CAMERA_PSRAM_DMA=y`~~ → **实测不可用**（视频流完全不能用、关流后拍照仍 500），已回退；
  机理与回退方法见「网页实时视频流 → PSRAM DMA 模式：实测不可用」。
- **前端：`<img src>` 必须等 `video_start` 返回 ok 之后再设**。
  原来在“先出框”里就把 src 设了，而设备端 81 端口还没监听 → 首次勾选必现“接口不可用：未连接设备，
  或视频服务未启动”，切走再切回（切走会 `removeAttribute('src')` 重连）才正常。
  现在拆成 `videoShowBox()`（只出框、不连流）+ `videoOpen()`（服务就绪后才设 src）。
- ✅ **旧方案的“待做项”已全部作废**（不是没做，是换了解法）：
  - 不需要“停流失败重试”：停流现在**不可能失败**（只写 sensor 寄存器，零内存分配）。
  - 不需要“降级 QVGA 恢复”：**降 QVGA 也救不了 RGB565** —— 那 30720 是 `ll_cam_calc_rgb_dma()`
    算出的双缓冲总量，真正的瓶颈是**连续块**不够（12800），不是总量不够。
  - 不需要“JPEG 直通补丁”：改由上游开关提供（见上表），`EncodeCurrentFrameToJpeg()` 保持上游原样；
    `Explain()` 只多了一个归还驱动帧的守卫（见踩坑 23，同一块 `current_fb_` 的释放时机问题）。
  - 历史疑点（`free sram` 是否回升、deinit 是否归还）**不再影响决策**（新设计根本不走 deinit），
    但第 3 条“最大连续块不回升”的实测事实**必须保留** —— 它正是“永不 deinit”的依据。

**真机验证要点**：开机日志 `cam_hal: buffer_size:` 应为 **16384**；
「开视频 → 关视频 → 网页拍照 → AI 拍照 → 再开视频」来回 ≥10 次不坏（照片、LCD 预览、AI 识别都正常），
且**拍照后视频画面必须能继续出画**（这条当时漏验，随即暴露了踩坑 23）。

**过程教训（本条也应当记住）**：拿“源码里看起来能行”的开关去解决内存问题，**必须先在真机上只验证它本身**再往下推 ——
`CONFIG_CAMERA_PSRAM_DMA` 就是这样一次失败尝试：机理上说得通（跳过内部 DMA 分配），
实际却让视频流直接不可用。**未实测的推断不要写进文档当结论**。

**教训**：

- 本板的“内存不够”往往不是**总量**不够，而是**连续块**不够：`largest free block` 比 `free sram` 更能定位问题。
- **8MB PSRAM 不是万能**：IDF 里 PSRAM 区域不带 `MALLOC_CAP_DMA`，凡是用 `MALLOC_CAP_DMA` 分配的
  大块（相机 DMA、部分驱动缓冲）都只能在内部 SRAM 里找。驱动自带的 PSRAM 模式开关
  （`CONFIG_CAMERA_PSRAM_DMA` / 运行时 `esp_camera_set_psram_mode()`）是本板试过的**唯一**绕开途径，
  但**实测不可用**（见上文）—— 所以只能从“减少内部连续块需求 / **永不 deinit 相机**”下手
  （本板即如此：全程单一 JPEG 模式，见上）。
- **失败路径必须如实返回**：当时 `video_stop` 失败仍回 `ok:true`，用户看到的是“一切正常 + 拍照莫名 500”，
  排查成本全转嫁到了现象端（无重试、无降级、无错误文案）。

**回归防护**：`scripts/tests/test_web_realtime_video.py` 的 `TestSingleCameraMode`：
板级不得再出现 `Reinit`、`Capture()` 的 JPEG 分支只允许一行调用、
`config.json` 两个变体都必须带 `CONFIG_XIAOZHI_CAMERA_ALLOW_JPEG_INPUT=y`、
预览解码必须有两道越界保护（先读 JPEG 头定尺寸 + 把 `outbuf_size` 交给解码器）；
另有 `test_img_src_set_only_after_device_ready`（`<img src>` 必须在 `video_start` 之后设）
+ `test_show_box_does_not_open_stream`（出框不许连流）。

### 23. 拍照后实时视频再也出不了画（驱动帧不归还，2026-09 修复）

**现象**（用户真机报告，两条路径都中招）：

- 先开「📹 实时视频」→ 再拍照：**照片能拍成**，但拍完之后视频**再也不动**（定格/全黑）；
- 先拍照 → 再开视频：视频**从头一帧都没有**；
- 两者都**只能重启设备**恢复，且「停流 → 重开」也救不回来。

真机日志（网页「🐞 系统日志」）特征极固定 —— 两条 WARN **成对出现、每 ~4 秒一次**：

```
W (149619) cam_hal: Failed to get frame: timeout
W (149619) LocalVideo: fb_get failed
W (153669) cam_hal: Failed to get frame: timeout
W (153669) LocalVideo: fb_get failed
I (153789) LocalVideo: stream server stopped
I (153799) CompactWifiBoardS3CamAirobot: video stream stopped
I (159979) LocalVideo: stream server started on port 81
I (159979) CompactWifiBoardS3CamAirobot: video stream started (jpeg mode)
W (164029) cam_hal: Failed to get frame: timeout   ← 停流重开照样失败
```

**关键线索**：间隔 **4.05 秒** —— 正好是驱动取帧超时 `FB_GET_TIMEOUT = 4000ms`
（`managed_components/espressif__esp32-camera/driver/esp_camera.c:387`）。
“超时”意味着驱动侧**根本没有可用帧**，与网络/编码无关，所以“停流重开”当然无效。

**根因（驱动源码双证）**：本板 `fb_count=1`（帧池只有一块），cam_hal 判断某块帧“可用”看的是
`frames[x].en`：`cam_give()`（= `esp_camera_fb_return()`）置 1、采集时置 0。
`Esp32Camera::Capture()` 取走帧后放进 `current_fb_` **长期不还** —— 旧实现靠 `Reinit()` 里的
`Release()` 顺手归还，所以从不暴露；而“单一 JPEG 模式永不 Reinit”之后，那块帧的 `en` 永远是 0，
cam_task 的 `cam_get_next_frame()` 找不到空闲缓冲 → 相机停摆 → 之后每次 `esp_camera_fb_get()`
都等满 4 秒返回 NULL。
**拍照本身反而正常**（`Capture()` 读的是自己 `current_fb_` 里那份数据），所以现象看起来是“照片好、视频坏”。

**为什么“先拍照”更惨**：网页拍照/AI 拍照都不归还，于是**开机后第一张照片就是相机停摆的时刻**，
此后视频无论怎么开都拿不到帧 —— 与用户描述完全一致。

**修复（2026-09）**：新增 `Esp32Camera::ReleaseCurrentFrame()`（幂等：还了就置空），拍照链路用完即还：

| 链路 | 归还点 | 备注 |
|---|---|---|
| AI 拍照（`Explain()`）| 函数**最开头**的 `FrameReleaser` 守卫 | 覆盖全部出口（含 6 处 `throw`）；必须等编码线程 join 之后 |
| 网页拍照（`LocalPhotoCapture()`）| `EncodeCurrentFrameToJpeg()` 之后 | 成功失败都要还：编码要读 `current_fb_` |
| `Capture()` 自己 | 取新帧之前先 `ReleaseCurrentFrame()` | 连取两帧时先还再取，取帧失败也不会把旧帧扣住 |
| 实时视频流（`local_video_stream.cc`）| 每帧 `fb_get` → 发送 → `fb_return(fb)` | 本来就是配对的，本次未改动 |

> ⚠️ 不要图省事改成“等下一次 `Capture()` 再归还”：那样一次拍照之后到下次拍照之间帧一直被攥着，
> 期间只要开视频（或视频正在跑）必然全黑 —— 那就正是本次的 bug。

**真机验证要点**（上一节的“≥10 次来回”按这三条判）：

1. 开视频 → 拍照（网页 + AI 各一次）→ 画面应在 1~2 帧内恢复；
2. 拍照 → 开视频必须能出画；
3. 日志里**不应**再出现 `cam_hal: Failed to get frame: timeout` + `LocalVideo: fb_get failed` 成对刷屏。

**教训**：

- `fb_count=1` 不只是“少占内存”，它把帧变成了**全局唯一资源**：谁 `Capture()` 谁就必须
  **显式归还**，而且归还时机要写进接口注释（否则下一个改代码的人一定会漏）。
- 单一模式/长生命周期对象会把“借用”变成“持有”：旧代码里那条顺手归还的路径一消失，问题才浮出来 ——
  **删掉/绕过一条清理路径时，要顺查它顺带兜住了什么**。
- 日志里**稳定的时间间隔**往往就是某个超时常量（这里 4.05s ≈ 4000ms）：先把它和源码对上，再往下查会少走很多弯路。

**回归防护**：`scripts/tests/test_web_realtime_video.py` 的 `TestPhotoReturnsDriverFrame`（归还接口存在且幂等、
`Explain()` 的守卫必须在启动编码线程之前就装好、`Capture()` 先还再取且不再手写裸 `fb_return`、
网页拍照必须在编码后归还、取帧超时只重试不退出）
+ `test_airobot_web_photo.py::test_reuses_captured_frame`（“不得自己取帧”的另一半：**拍完必须归还**）。

### 24. 加了钉钉推送后：`/notify` 读不到配置、聊天连不上、拍照上传超时（2026-12 修复）

**现象**

- 网页「📢 告警推送」红字：`读不到配置（钉钉推送接口不可用，可能是设备内存不足）`；
- 聊天偶尔一直「连接中」，最后连不上服务器；
- AI 拍照上传失败：
  ```
  E (223055) HttpClient: Wait for HTTP headers receive timeout
  E (223055) Esp32Camera: Failed to upload photo, status code: -1
  E (238055) MCP: tools/call: Failed to upload photo
  ```

**根因**

钉钉是"旁路"功能，但实现上占了**内部 RAM**：消息队列（1.1KB）用 `xQueueCreate`、发送任务栈（8KB）用 `xTaskCreate`，都落在内部 SRAM。本板空载内部 SRAM 只剩 20~25KB，被占后 TLS 握手（`esp_http_client` / WebSocket 建连都要内部 RAM）分配失败 →
- 主链路（对话、拍照上传）建连/收响应失败，表现为"一直连接中"和 15s 超时；
- 内存更紧时队列都建不起来 → `Begin()` 返回 false → `s_dingtalk_api` 未注册 → `/notify` 直接 500，页面就报"接口不可用"。

**修复**

- 队列与任务栈都移到 PSRAM：`xQueueCreateWithCaps(..., MALLOC_CAP_SPIRAM)` / `xTaskCreateWithCaps(..., MALLOC_CAP_SPIRAM)`，删除配对改用 `vQueueDeleteWithCaps` / `vTaskDeleteWithCaps`（配错会泄漏 PSRAM 栈）；
- 发送失败后固定退避 5s，避免连续新开 TLS 连接与主链路抢 socket/内存。

**教训**

- 旁路功能的资源必须放 PSRAM（本板 `CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM=y`、PSRAM 8MB，内部 RAM 才是稀缺资源）；
- 加功能前后对比 `heap_caps_get_free_size(MALLOC_CAP_INTERNAL)`，差值写进提交说明（AGENTS.md 底线）；
- `Wait for HTTP headers receive timeout` 说明**连接已建立**，不是"分配不到内存"的建连失败——两者要分开定位，别一看到超时就调 lwIP 参数。

### 25. 内部 SRAM 只剩 6.5KB：视频流开不了、拍照上传超时、天气请求失败（2026-12 修复）

**现象**（三项同时出现，且与"加新功能"时间上吻合）

```
E (37360) LocalVideo: httpd_start failed on port 81
E (38970) httpd: httpd_server_init: error in listen (112)
E (412030) HttpClient: Wait for HTTP headers receive timeout
E (412030) Esp32Camera: Failed to upload photo, status code: -1
E (396860) EspTcp: Failed to wait for receive task exit      ← 关旧连接卡了 10s
I (396930) HttpClient: Established new connection ... cost=10070   ← 建连耗时 10s
```

同时 `get_weather` 也报"连不上"；聊天（MQTT/WebSocket 小包）却正常。

**判断依据（关键）**：`SystemInfo: free sram: 6539 minimal sram: 299`
——`free sram` 是 `heap_caps_get_free_size(MALLOC_CAP_INTERNAL)`，**内部 RAM 只剩 6.5KB，历史最低 299 字节**。
httpd 新建 4KB 栈任务 + 2 个 socket 必然失败；上传 11KB body 的发送缓冲也分配不出来，只能卡到超时。

**根因**：`CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP=y`。
这一项名字像"省内存"（lwIP 缓冲挪到 PSRAM），但 IDF 6 的 Kconfig 里
`ESP_WIFI_DYNAMIC_TX_BUFFER` **依赖 `!(SPIRAM_TRY_ALLOCATE_WIFI_LWIP && ...)`** ——
开了它就只能走**静态 TX 缓冲**，默认 `STATIC_TX_BUFFER_NUM=16` + `CACHE_TX_BUFFER_NUM=32`
≈ **70KB 内部 RAM**（WiFi 缓冲必须能被 DMA 访问，不能放 PSRAM）。

**修复**（`sdkconfig.defaults.esp32s3` + `config.json` 两处都写死）：

```ini
CONFIG_ESP_WIFI_STATIC_TX_BUFFER_NUM=8
CONFIG_ESP_WIFI_CACHE_TX_BUFFER_NUM=8
```

实测 `free sram` 从 **6539 → 24667**（最低 9815），拍照上传、实时视频、天气请求全部恢复；
上传耗时从"卡 10s + 超时"回到 `cost=60ms` + `{"success":true,...}`。

**教训**

- 看到 `error in listen (112)` 别信 112：112 是 `EHOSTDOWN`，lwIP 的 `listen` 根本不会返回它，
  那是 **errno 残留值**（前一次调用留下的），真因要按"资源分配失败"查。
- 定位顺序应该是：先看 `free sram`（内存），再看端口/连接数，最后才怀疑配置项。
- 日志时间戳乱序（`httpd_start failed` 早于 `error in listen`）说明是多线程异步打印，别按顺序推理因果。
- "内存优化"类选项要读 Kconfig 依赖链：`SPIRAM_TRY_ALLOCATE_WIFI_LWIP` 换走的是 lwIP 缓冲，
  代价是 WiFi TX 静态化。功能少时看不出来，加了视频流/钉钉/相机后立刻爆。

### 26. 一触发播报就 PANIC 重启（PSRAM 栈任务写 NVS，2026-12 修复）

**现象**：开灯/遮挡红外触发播报后 0.2~0.6 秒整机重启；`kind=say` 收到、`播报开始: motion.mp3` 打出，
紧接着就是重启横幅。放本地歌曲却**完全正常**。网页日志被环形缓冲截断（`已??`），一直拿不到 backtrace。

**抓原始 backtrace 的方法**（必须这么抓，网页日志不可信）：

```powershell
python -c "import serial,time;s=serial.Serial('COM16',115200,timeout=0.5);..." > panic.log
```

拿到后按 `Guru Meditation` / `assert failed` 后的地址用 `addr2line` 解析：

```bash
xtensa-esp32s3-elf-addr2line -pfiaC -e build/xiaozhi.elf 0x4203498b 0x42036358
```

**真正的根因**（backtrace 解析结果）：

```
DingTalkNotifier::TaskLoop → FlushSeenIfDirty → Settings::SetString("seen")
→ nvs_set_str → esp_flash_write → spi_flash_disable_interrupts_caches_and_other_cpu
→ assert(esp_task_stack_is_sane_cache_disabled())
```

`dingtalk_task` 的栈是**分配在 PSRAM** 的（为了满足“新增功能不占内部 RAM”这条硬约束，
用 `xTaskCreateWithCaps(..., MALLOC_CAP_SPIRAM)`）。而**写 flash 时必须关闭 cache**，
一关 cache，PSRAM 就不可访问 —— 栈指针在 PSRAM 里，于是立刻 assert。

**为什么“加钉钉之前一切正常”**：播报会顺带把事件推给钉钉，钉钉任务去把 `seen` 去重表落盘；
只放歌不推钉钉，所以永远不触发。

**修复**：`FlushSeenIfDirty()` 不再自己写 NVS，改成投递到主任务：

```cpp
std::string snapshot(csv);
Application::GetInstance().Schedule([snapshot]() {
    Settings settings("dingtalk", true);
    settings.SetString("seen", snapshot);
});
```

**教训 / 硬规则**

- **栈在 PSRAM 的任务，绝不能做任何会关 flash cache 的事**：NVS 读写、`esp_flash_*`、
  分区操作、OTA、`esp_partition_*`。这类操作必须回主任务（内部 RAM 栈）执行。
- 同一条规则也适用于**跨线程调 `SetDeviceState()`**：`LocalMusicPlayer` 的播放线程栈在 PSRAM，
  它在“播完回待机”时直接 `SetDeviceState(kDeviceStateIdle)` 同样会与主任务状态机打架
  （已一并改成 `Application::GetInstance().Schedule()`）。
- 现象有欺骗性：**短提示音必崩、长歌曲不崩** —— 因为歌曲没人等到播完就切走了，
  而提示音每次都会执行到“播完回待机”那一步。
- 排查顺序：`assert failed` 那行比 `Guru Meditation` 更有用，它直接给出函数名 + 行号。

### 27. 节点天天「扫描中」、事件时有时无（把“跳信道”当兜底用错了，2026-12 修复）

**现象**：节点日志每十几秒一条 `[信道] 扫描中...（还没收到主控广播）`；主控侧表现是
**播报时有时无、报警延迟**，偶尔甚至“主控什么都收不到”。

**两个错误叠在一起**：

1. **失联判据贴得太近**：节点 8~12 秒收不到主控 beacon 就判定断线，回 hop 重扫 13 个信道（6.5 秒）。
   但主控是 **STA + `WIFI_PS_MAX_MODEM`**，ESP-NOW 广播要等 DTIM 窗口才上射频，抖动几秒很常见
   → 频繁误判。跳信道期间发出的包全落在**错误信道**上，成片丢。
2. **“未锁定就不发”把链路彻底堵死**：为了省电/省队列，`evtTick()` 里加了 `if (!locked) return;`。
   而 `locked` 只在 `onNewPeerCb()` 里置位 —— 一旦被置 false，`tx_peer`（广播对端）仍在、
   能收到 beacon，但 `onNewPeerCb` 不再触发 → **永远回不来**，主控一条上行都收不到。

**修复**：信道由主控告知，节点不再靠猜。

- 主控 beacon 改成 **`@beacon <信道号>`**（`esp_wifi_get_channel` 读出的真实信道）；
- 节点收到 beacon 就 `esp_wifi_set_channel` 跟随；**锁定后永不主动跳**，
  只有 60 秒一包都没有才回 hop 兜底（正常永远走不到）；
- `evtTick()` 的判断改成 `tx_peer == nullptr`（广播对端没建成功才不发），**不能用 `locked` 当开关**。

**教训**

- ESP-NOW **必须收发同信道**（IDF 示例就是双方 `esp_wifi_set_channel` 到同一个固定值）。
  接收方是 STA 时信道由 AP 决定，**正确做法是发送方在报文里带上信道号**，接收方跟随；
  “收不到就自己扫一圈”只能用于**首次发现**，不能当稳态心跳用。
- 广播（`ff:ff:ff:ff:ff:ff`）**没有 ACK**，`sendData()` 返回 true 只代表“进了驱动队列”。
  判断链路健康要看**主控单播的 beacon 是否持续到达**，而不是看发送返回值。
- 任何“省事”的提前 return（`if (!locked) return;`）都要先想清楚：**这个标志由谁恢复？**
  只能由“新对端事件”恢复的标志，一旦置 false 就是单向门。

### 28. 没触发却一直播「厨房燃气泄漏」（DO 引脚悬空 = 低电平 = 触发，2026-12 修复）

**现象**：节点 4 上电后日志反复出现

```
[燃气] 浓度 0（DO=LOW，超过电位器阈值）
[燃气] 仍在报警（浓度 0），重复提醒
[发送] 请求播放提示音：smoke.mp3
```

浓度是 **0**（干净空气）却判定超标，每 30 秒播一次。

**根因**：MQ-2 与火焰模块都是 **LM393 比较器输出，低电平 = 触发**。
`pinMode(pin, INPUT)` 没有上拉，**模块没接好/没供电时引脚悬空被读成 LOW**，
固件就当成“一直有燃气/明火”。

**修复**：两个 DO 引脚都改 `INPUT_PULLUP`。

```cpp
pinMode(PIN_GAS_DO, INPUT_PULLUP);
pinMode(PIN_FLAME_DO, INPUT_PULLUP);
```

模块 DO 是推挽输出，接好时上拉不起作用、不影响真实读数；悬空时读 HIGH → 不误报。

**同类坑的识别特征**：**数值与开关量自相矛盾**（浓度 0 却报警、温度正常却报高温）时，
优先怀疑“这个开关量到底是不是真的接到了模块”，而不是去调阈值。
`INPUT_PULLUP` 是零成本的兜底，所有“低电平=触发”的模块脚都该加上。

**顺带**：MQ-2 电位器要在干净空气里拧到 `DO=HIGH`；模块必须 5V 供电（3V3 会灵敏度不足）；
DO/AO 是 5V 域，必须 1kΩ 串 + 2kΩ 下分压后再进 GPIO。

### 29. 蜂鸣器「接 5V 不响、接 3.3V 才响」（信号电平 vs 供电电压，2026-12 记录）

**现象**：3 脚高电平触发蜂鸣器模块（VCC / GND / I-O）：

- `VCC → 5V`、`I-O → GPIO42`：**完全不响**；
- 把 VCC 换到 `3V3`：**响了**。

**根因**：模块的 I-O 是 **CMOS 输入**，判定阈值约 `0.7 × VCC`：

| 模块 VCC | 高电平判定阈值 | ESP32 输出的 3.3V | 结果 |
|---|---|---|---|
| 5V | ≈3.5V | 3.3V | **不够，不触发** |
| 3.3V | ≈2.3V | 3.3V | 够，触发 |

也就是说**供电电压越高，要求的信号电平也越高**——「电压高一定更好推」是错的。

**两种处理（按响度需求选）**：

1. 音量够 → 直接 `VCC` 接 **3V3**，固件不动；
2. 嫌小声 → `VCC` 接 5V，信号经 **NPN 反相**（`GPIO42→1kΩ→B`、`E→GND`、`C→模块 I-O`），
   此时 GPIO 高电平会把 C 拉低 → 变成**低电平触发**，必须同时把
   `node4_kitchen.h` 的 `BUZZER_ACTIVE` 改成 **0**，否则逻辑反了（待机一直响、触发不响）。

**顺手排查（同样表现）**：某些 S3 开发板的 `5V/VIN` 脚在 USB 供电时并不输出 5V。
接 5V 不响时先用万用表量 `5V↔GND`，别把「引脚没电」当成「模块坏了」。

**通用结论**：**信号电平要与模块的供电电压匹配**。3.3V 的 MCU 驱动 5V 模块时，
先查模块输入是 TTL（阈值 2.0V，可直接接）还是 CMOS（阈值 0.7×VCC，5V 下要 3.5V，接不了）。

**顺带**：2 脚蜂鸣器直连 GPIO 一定小声（S3 单脚 20mA / 3.3V，蜂鸣器按 30mA+ / 5V 标定），
必须用 NPN 低边开关或 3 脚模块——软件调不了音量。
