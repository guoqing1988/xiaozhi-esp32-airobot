# 09 Arduino 下位机（Mecanum 机器人）

> 返回本板文档索引：[README](../README.md)

## Arduino 下位机（Mecanum 机器人）

本板可选配一个 **Arduino 下位机**（麦克纳姆轮机器人），由 ESP32 通过串口控制。

> 完整操作手册（依赖库 / 编译 / 烧录 / 排错）见 **[arduino/MecanumRobot/README.md](../arduino/MecanumRobot/README.md)**，以下为本板固件侧要点。

### 代码位置
```
main/boards/bread-compact-wifi-s3cam-airobot/arduino/MecanumRobot/MecanumRobot.ino
```
> 该 `.ino` 是 **Arduino 代码**，由 Arduino IDE 编译烧录到 Arduino 板，**不参与 ESP-IDF 固件编译**。

### 硬件
- Emakefun 电机驱动板（I2C 0x60）：4 个直流电机（麦克纳姆轮）+ **2 个舵机**（servo1 头部 / servo2）
- PS2 手柄（`config_gamepad(13,11,10,12)`）：**可选**。未接时 `setup()` 的 `config_gamepad()` 失败 → `ps2_ready=false`，`handleGamepad()` 每轮直接返回（**必须如此**，否则无手柄时 `read_gamepad()` 每轮阻塞约 300ms，见踩坑 6）
  - **不会“永久失效”**：没连上时 `loop()` 会在**空闲时刻**每 3 秒重试一次 `config_gamepad()`（`ps2RetryIfNeeded()`；web 摇杆驾驶中、或串口有命令待处理时**不**重试，避免把遥控延迟重新拖大）。手柄插好/开机后 3 秒内自动连上。
  - 手柄状态在网页「下位机指令记录」里看：`@stat s200 v82 ps2:1`（`1`=已连上，`0`=没连上/正在重试）；末尾多这个字段对 ESP32 解析无影响（只取 s/v）。
- 蜂鸣器（A0，NewTone）

### 与 ESP32 连接

> 接线图（电池 / 供电 / 分压电阻 / 信号全图）：**[arduino/MecanumRobot/wiring_esp32s3_uno.svg](../arduino/MecanumRobot/wiring_esp32s3_uno.svg)**（同目录 `.png` 为位图预览）。
> 下载模式按键（GPIO0 10kΩ 上拉）+ 串口直连/分压细图：**[wiring_gpio0_uart.svg](../arduino/MecanumRobot/wiring_gpio0_uart.svg)**。

| Arduino ←→ ESP32 | 说明 |
|---|---|
| **RX ← GPIO43** | ESP32 UART0 TX 发指令（**直连**，3.3V 可被 UNO 识别为高电平）|
| **TX → GPIO44** | ESP32 UART0 RX（**双向回执**，需接线）；UNO TX 是 **5V**，**必须经 5kΩ/10kΩ 分压到 ≈3.3V** |
| GND | 共地 |
| 波特率 | **115200** |

**电平（UNO TX 5V → ESP32 RX 只有 3.3V 耐受）**

```
UNO D1(TX) ──[ 5kΩ ]──┬── GPIO44 (ESP32 RX)
                      │
                  [ 10kΩ ]
                      │
                     GND
```

- 分压 = 5V × 10k ÷ (5k+10k) ≈ **3.3V**；**5kΩ 在上臂（靠 UNO TX）、10kΩ 在下臂（接 GND）**——装反只到 1.67V，不烧但收不到数据。
- **手上只有 10kΩ 时**：上臂 1 只 10kΩ、下臂 2 只 10kΩ **串联**（20kΩ）→ 5V×20k÷30k = **3.33V**，3 只电阻全用上。两只电阻都放 ESP32 这端也行，只要节点到 GPIO44 的线短。
- **只串一个电阻降不了压**：ESP32 输入是高阻，串电阻不产生分压，仍会灌 5V（靠内部 ESD 钳位硬扛，超 3.6V 绝对最大值）。必须两只电阻分压，或直接用 BSS138 / TXS0108E 电平转换模块。
- 反方向 `ESP32 GPIO43(3.3V) → UNO D0(RX)` 可直连（UNO 高电平门限约 3.0V）。

**供电（驱动板舵机口 V/G → ESP32 的 USB 口）**

| 项目 | 做法 |
|---|---|
| 取电 | 驱动板**舵机接口**的 **V(5V) / G** |
| 接到 ESP32 | 一根 **A-to-C 充电线剪掉 A 头**：**红→V、黑→G**，C 头插 ESP32 的 **USB 口**（等于标准 USB 供电，板载二极管可防反灌；剪断的断头必须热缩绝缘，防红黑短路）|
| 电压校验 | ① 接线前量舵机口 **V–G = 5.0V**——「舵机电源选择」跳线若在电池档是 **7.4V，禁止接**，会烧板；② 上电后量 ESP32 **5V–GND ≥ 4.6V**（USB 口经二极管有 0.2~0.4V 压降）|
| 备选 | 杜邦线直连 V/G → ESP32 排针 **5V/GND**（无压降）。**不要同时插两根 USB**（两路 5V 并联会反灌）|
| 上传代码 | 拔掉供电 C 头 → 插电脑线。本板 GPIO19/20 已改作 LCD SPI，只剩 **USB-Serial 口**能烧录，而 CH340 占 **GPIO43/44**，所以**必须同时拔掉 D0/D1 两根信号线**，否则抢线 → 上传失败 / 串口乱 |
| 电源余量 | 舵机与 ESP32 共用板载 5V；若一让舵机/电机动作就重启（brownout），在 ESP32 电源脚并 **470~1000µF**，或给 ESP32 单独一路 5V 降压模块（只共 GND）|

> 命令以 **`@`** 开头（如 `@go-forward-3\n`），其余行（如 ESP32 日志）会被 Arduino 忽略。

### 上位机串口指令（对应 ESP32 的 `self.uno.*` MCP 工具，均以 `@` 开头）
| 指令 | 效果 |
|------|------|
| `@go-{action}-{steps}` | 动作：forward/back/left/right/leftmove/rightmove/leftup/rightup/leftdown/rightdown |
| `@servo-{degree}` | 设置舵机1 角度(0-180) |
| `@speed-{value}` | 设置电机速度(70-255) |
| `@tj-yaotou` / `@tj-shandian` / `@tj-zhuanquan` / `@tj-sxzw` / `@tj-diaotou` | 特技动作 |
| `@line-start` / `@line-stop` | 巡线模式（沿地面黑线自动行驶）开始/停止 |

**按需诊断**：网页「机器人控制」可点击「检测 Arduino 连接」（无动作）或「测试当前舵机角度」（头部会转动）。仅点击时发送，不执行周期检测或自动重试；ESP32 与 Arduino 两端均须烧录支持该功能的新固件。检测超时仅表示本次未收到回执，不能区分接线、电平、下位机忙或旧固件。舵机回执仅表示命令处理，不代表物理到位。

**双向回执（Arduino → ESP32）**：
- 耗时动作（`go-*` / `tj-*` / 巡线）开始执行时回传 `@busy {动作}`，执行完毕回传 `@done {动作}`；
- 速度/舵机1角度变化时回传状态快照 `@stat s{速度} v{舵机1角度}`（事件驱动，非周期轮询；后续扩充在此追加字段，如 ToF 距离 ` d{cm}`）。

ESP32 的 UART0 RX 解析任务维护状态（含 30 秒 busy 看门狗，防 `@done` 丢失导致状态卡死），可通过 `/uno` 接口读取（GET 查询 / WS 推送），返回 JSON：`mode`(idle/moving/line_follow)、`action`(当前或最近动作名)、`speed`(电机速度，未上报为 null)、`servo`(头部舵机角度，未上报为 null)。

> 页面目前只消费其中的 **`servo`**（把 Arduino 侧 SELECT/START 微调、AI 改角度同步回滑块）；`mode`/`action`/`speed` 已**不再在页面显示**（原「机器人控制」面板顶部的状态条已移除），要看下位机到底收没收到指令、收了什么，看面板底部的**下位机指令记录**更直接（见「实时日志与下位机指令」）。

> **不提供 AI 查询下位机状态的 MCP 工具**（原 `self.uno.get_status` 已移除）：动作执行完自动停止、无需确认，而 AI 每次动作后额外查询会多一轮云端工具调用往返，明显拖慢响应。

### 实时日志与下位机指令（网页查看）

**需求**：ESP32 的 console 与 Arduino 控制指令共用 UART0(GPIO43/44)，一旦把日志级别调高就会污染指令流（控制失灵/延迟）；而接线又一直连着 Arduino，串口 monitor 根本看不了日志。

**做法**：用 `esp_log_set_vprintf()` 接管 `ESP_LOGx`，把日志写进**内存环形缓冲**（`log_capture.cc/h`），网页通过 WebSocket 按序号增量拉取。**默认不再写 UART0**，所以日志级别开到信息/调试也不会干扰 Arduino。

- **入口**：网页顶部的「🐞 系统日志」Tab（排在最末）。日志区与「🎮 机器人控制」面板底部的**下位机指令记录**是同一份数据（同一个环形缓冲），只是这里看全文、那里只筛 `[UNO]` 行，不额外占内存。
  - **级别**：无 / 错误 / 警告 / 信息 / 调试。默认 `错误`（`ERROR`）；排查完请调回「错误」（级别调高会增加 CPU 与内存环写入量）。
  - **同时输出到串口**：逃生开关。勾上后日志除进网页外**也照旧写 UART0**（会干扰 Arduino，仅网页打不开或需要接 USB-TTL 抓日志时用）。
  - **清空 / 暂停**：只影响浏览器画面，不影响设备缓冲。
  - **清空设备**（`🗑`）：清掉**设备侧**环形缓冲历史（含重启后保留的崩溃前日志）。想重新观察一轮重启日志时用它。
  - **拉取频率**：停在「🐞 系统日志」Tab 时 1 秒/次（跟手）；停在「🎮 机器人控制」Tab 时 3 秒/次（够用）。切到其他 Tab 则停止——但**这两个 Tab 都会拉**，因为下位机指令记录与系统日志**同源**（停了指令回执就不刷新）。
- **下位机指令记录**：「🎮 机器人控制」面板底部（同一份数据，已按 `[UNO]` 前缀自动筛出）。看懂它就基本能定位控制问题：

| 标记 | 含义 |
|------|------|
| `[UNO] > @go-forward-10` | ESP32 UART 驱动已接收完整指令，不能证明 Arduino 已收到或执行 |
| `[UNO] ! @go-forward-10 （重复调用已忽略）` | 命中防抖窗口，**本次没有发出**；不能据此判断上次是否执行 |
| `[UNO] x @... （指令过长 / UART 写入失败）` | 发送失败 |
| `[UNO] < @busy go-forward-10` | Arduino 回执：**开始执行**（`@done` 为执行完毕，`@stat` 为速度/舵机快照）|

  排查经验：**有 `>` 无 `<`** 可能是下位机未收到、未执行或回执未返回；**只有 `!`** 表示防抖拦截；**什么都没有**也可能是日志被覆盖、网页断线或未及时拉取，不能据此断言指令没发出。发送队列有限，忙时请求会返回失败；停止优先，旧摇杆方向会被清除或过期。
- **AI 侧逃生与调试工具**（网页打不开时用语音）：
  - `self.debug.log_to_serial(on)`：0=关闭（默认，日志只在网页）、1=打开串口日志（会干扰 Arduino）。
  - `self.debug.set_log_level(level)`：0~4 切换日志级别。
- **内存开销**：环形缓冲 4KB（放在 `.noinit` 段，**不额外增加占用**——只是从 `.bss` 平移过来）+ 拉取缓冲 0.5KB；指令记录与系统日志**共用**同一个缓冲，因此指令功能不额外占内存。
  - ⚠️ **另外还有两笔常驻占用，做重内存操作前要想到**：httpd 任务栈 8KB（上传写 SD 卡需要，见 `http_upload_server.cc`）与一条 WebSocket 连接。本板内部 SRAM（**不是 PSRAM**）实测空载 `free sram` 仅 20~25KB、历史最低 `minimal sram` 曾掉到 6KB 量级——所以**拍照/上传这类重内存操作时建议先关掉网页**（页面常驻的 WS 会一直占着内部 SRAM）。
  - 注意 `SystemInfo: free sram` 打印的是 `MALLOC_CAP_INTERNAL`（内部 SRAM），与 8MB PSRAM 无关，别被“内存很大”误导；`minimal sram` 是**历史最低值**，比瞬时值更能暴露峰值不足。
  - 为何定 4KB：本板内部 RAM 很紧（实测 `free sram` 仅 20~25KB），日志功能静态占用要克制；4KB 够存约 30~40 行日志。需要更长历史时调大 `log_capture.cc` 的 `kRingSize` 即可。
  - 为何不放 PSRAM：临界区内访问 PSRAM 可能长时间持锁，会让等锁的中断超时（见 `sdkconfig.defaults` 关于中断看门狗的说明）。
  - 写入路径用两段 `memcpy`（非逐字节循环）：日志级别开到“调试”时这条路径每秒走很多次，临界区持锁时间直接决定 WiFi/音频中断被推迟多久。
- **崩溃日志怎么看**（偶发重启排查）：
  - 设备**软重启后**（panic / 看门狗 / OTA / `self.reboot`）环形缓冲内容会保留，网页系统日志里会出现一行：
    `================ 设备重启 #N：PANIC 异常或 abort(多为内存不足/空指针/栈溢出) ================`
    **这一行的上方就是崩溃前的日志**（重启前最后做了什么，一目了然）。上电冷启动（拔电/按复位）则缓冲清空——这是刻意的，避免把随机 RAM 当成日志显示。
  - 分隔行里的**重启原因**直接指向方向：`PANIC` 多为内存不足/空指针/栈溢出；`中断看门狗` 多为临界区过长或中断被饿死；`任务看门狗` 多为某任务长时间不让出 CPU；`欠压重启` 是供电问题。
  - ⚠️ **panic 的 `Guru Meditation Error`、backtrace、`stack overflow in task xxx` 永远不在网页里**：它们由 IDF panic handler 用 ROM printf **直写 UART0**，不经过 `esp_log_set_vprintf` 的钩子。**要抓 backtrace 必须接 USB 串口**（按上面说明先断开 Arduino 接线），而且**不需要**打开「同时输出到串口」开关——panic 输出本来就写 UART0。
  - 拿到地址后用踩坑 14 里的 `xtensa-esp32s3-elf-addr2line -pfiaC -e build/xiaozhi.elf <地址>` 解析，并比对日志里的 `ELF file SHA256` 确认固件版本一致。
- **注意**：日志级别默认 `ERROR`，正常运行时网页日志面板几乎是空的，**只有下位机指令行**——这正是想要的（指令不被系统日志冲掉）。

### 巡线（4 路循迹传感器）
- **接线**：传感器 `S1→D7, S2→D4, S3→D3, S4→D2`（`S1..S4` 从左到右），`GND→GND`，`5V→5V`（VCC）。
- **原理**：4 路数字输出读线位置（加权 -1.5/-0.5/+0.5/+1.5 → 偏差 `-3`~`+3`）→ 按偏差比例差速（`LINE_KP`）：内侧轮减速、外侧轮加速。偏差到 ±3（只有最外侧探头压线）、或一路都没压到（丢线）时，改用**原地拐**（一侧两轮倒转、另一侧正转），丢线时朝**最后看到线的方向**转着找线。
- **AI 指令**：说「开始巡线 / 沿着线走」→ `self.uno.line_follow(1)`；「停止巡线」→ `(0)`。
- **结束条件**：连续丢线超过 `LINE_LOST_MS`（当前 **800ms**，线断/到终点）或总时长超 `LINE_MAX_MS`（当前 2 分钟）→ 自动停车并回传 `@done line-follow`，AI 会汇报「巡线结束」。
- **可调参数**（`arduino/MecanumRobot/MecanumRobot.ino` 顶部宏）：`LINE_BASE_SPEED` 基础速度（90）、`LINE_KP` 转向强度（40）、`LINE_MIN_SPEED` 内侧轮最低速（20）、`LINE_PIVOT_MAG` 触发原地拐的偏差（3）、`LINE_PIVOT_SPEED` 原地转速（110）、`LINE_LOST_MS` 丢线找人时长（800）、`LINE_MAX_MS` 时长上限。
- **调参方向**：弯道拐不过来 → 加大 `LINE_KP` 或减小 `LINE_BASE_SPEED`；弯道扭来扭去 → 减小 `LINE_KP`；起步就冲出去 → 减小 `LINE_BASE_SPEED`。
- **巡线日志**：动作变化时打一行 `巡线: 前进 (0) 探头[0110]`（`探头` 4 位 = S1~S4，`1`=压到黑线），弯道/直角/丢线排查直接看这行；详见 [arduino/MecanumRobot/README.md](../arduino/MecanumRobot/README.md)「代码实际动作 + 日志怎么看」。
- **探头 / 指示灯 / 动作对照表**（调车时对着看）：见同一份 README 的「巡线：探头 / 指示灯 / 动作对照表」一节。
- **若黑线电平反向**（黑线=LOW）：把 `LINE_ACTIVE` 改为 `false`；**若传感器左右朝向装反**：把 `readLinePosition()` 返回值取反。
- **巡线中**：`@line-stop` 可随时急停（非阻塞检测）；PS2 手柄仍可干预（但**不刹车、不 `delay(30)`**：`handleGamepad(false, false)`，否则手柄每轮无按键时的 `stopMove(10)` 会把巡线速度压到 ~1/4 且一顿一顿——见踩坑 6.1）。
- **不影响手柄/网页驾驶**：巡线不修改手柄/网页驾驶用的速度（`speed`），退出巡线时会把左右轮速拉回对称——否则巡线结束后用手柄走直线会跑偏（左右轮速被巡线的差速/原地转改过，且不再对称）。

### PS2 手柄键位
| 按键 | 功能 |
|------|------|
| 十字键 ↑↓←→ | 前进/后退/左移/右移 |
| PINK / RED | 原地左转 / 原地右转 |
| GREEN / BLUE（单击）| 降速 / 加速 |
| L1 / R1 / L2 / R2 | 左前斜 / 右前斜 / 左后斜 / 右后斜 |
| SELECT / START | 舵机1 微调(-2 / +2) |

### 编译 & 烧录方法

**依赖库（需安装到 Arduino 库目录 `~/Documents/Arduino/libraries`）：**
- `Emakefun_MotorDriver`
- `NewTone`
- `PS2X_lib`
> 这三个库**不在 arduino-cli 官方库管理器**中，需从各自 GitHub 仓库手动 clone 到库目录（以实际仓库地址为准）。

**方式一：一键脚本（推荐）**
```bat
:: 在 sketch 目录双击或命令行运行（.ino 同目录）
build_arduino.bat              :: 仅编译
build_arduino.bat COM5         :: 编译 + 烧录到 COM5
```

**方式二：命令行（arduino-cli）**
```bash

# 1) 把 3 个库 clone 到库目录(示例)
cd ~/Documents/Arduino/libraries
git clone <Emakefun_MotorDriver仓库URL>
git clone <NewTone仓库URL>
git clone <PS2X_lib仓库URL>

#    (Emakefun 库取仓库内 arduino_lib/ 目录, PS2X_lib 取仓库内 PS2X_lib/ 目录)

# 2) 编译(Arduino UNO)  —— 打印编译进度、依赖库列表、Flash/RAM 占用
arduino-cli compile --fqbn arduino:avr:uno \
  main/boards/bread-compact-wifi-s3cam-airobot/arduino/MecanumRobot

#     查看详细日志(编译命令/警告): 加 -v

#     保留日志: 末尾加 2>&1 | tee build.log

# 3) 烧录(示例端口, 按实际修改)
arduino-cli upload -p /dev/cu.usbmodemXXXX --fqbn arduino:avr:uno main/boards/bread-compact-wifi-s3cam-airobot/arduino/MecanumRobot
```
> **RX 缓冲（无需额外参数）**：`arduino:avr 1.8.8+` 的 HardwareSerial 没有 `setRxBufferSize` API，RX 缓冲由编译期宏 `SERIAL_RX_BUFFER_SIZE` 控制（默认 64B≈4-5 条指令，AI 长指令序列会溢出丢指令）。已在本机核心目录建好 `platform.local.txt`（内容 `compiler.cpp.extra_flags=-DSERIAL_RX_BUFFER_SIZE=256`），**IDE 和 CLI 编译都会自动带上**，命令无需再加长参数。
> **换电脑/重装核心后**：在核心目录 `D:\Arduino15\packages\arduino\hardware\avr\1.8.8\` 重新建 `platform.local.txt`，或改用 `arduino-cli compile --build-property "compiler.cpp.extra_flags=-DSERIAL_RX_BUFFER_SIZE=256" ...`。

**方式三：Arduino IDE**
1. 用 Arduino IDE 打开 `MecanumRobot.ino`。
2. 库管理器搜索安装上述 3 个库（或手动安装）。
3. 选择板型（Arduino UNO）和端口，编译烧录。

### 使用注意
- **看日志不再需要断开 Arduino 接线**：ESP32 运行日志已改写到内存环形缓冲，用网页「🐞 系统日志」Tab 查看（详见「实时日志与下位机指令」）。仅**烧录**（USB 接电脑）时仍需断开 Arduino 接线，避免串口冲突。
- ESP32 默认日志已降到 **`ERROR`**，且命令带 **`@` 前缀**（Arduino 只认 `@` 开头的行），日志乱码会被忽略，命令更稳定。
- Arduino 程序用**固定 `char` 缓冲**解析命令（不用 `String`），适合 UNO 的 2KB SRAM，抗内存碎片。

### 指令执行模型与串口缓冲（重要）
- **顺序执行**：Arduino 读一条执行一条（`runMotors` 内 `delay` 阻塞），先到先执行，**不会乱序**。
- **RX 缓冲**：UNO 默认 HardwareSerial 接收缓冲仅 **64 字节（≈4-5 条指令）**。动作阻塞执行期间（如 `go-forward-15` 执行 1.5 秒）不读串口，后续指令积压在缓冲里，超出部分**溢出丢弃**（表现为“后面的指令跳过了”）。已通过编译期宏 `SERIAL_RX_BUFFER_SIZE=256`（≈17 条）加大——**注意该宏须在编译时传入**（见上文 arduino-cli `--build-property` / IDE `platform.local.txt`），.ino 内无法设置（`arduino:avr 1.8.8+` 无 `setRxBufferSize` API）；正常 AI 编排序列（3-10 条）不会丢；若实测超长序列仍丢，可再加大或让 ESP32 读 Arduino 回执（`Serial.println("F")` 等已存在）判断动作完成再发下一条。
- **点动命令必须显式停车**：`moveForward()` 等只做 `runMotors(方向, t)` + `delay(t)`，**自身不停车**；`handleCommand()` 的 `go-*`/`tj-*` 分支末尾必须 `stopMove(0)`。**不要**依赖 `handleGamepad()` 无手柄时每轮 `stopMove(10)` 的副作用（`ps2_ready=false` 时它已直接返回，见踩坑 6），否则 AI 动作执行完电机停不下来（踩坑 5）。
- **loop 周期**：未接 PS2 手柄时为亚毫秒级；接手柄时每轮有 `read_gamepad()` + `delay(30)`（约 35ms）。web 遥控驾驶分支（`web_drive_`）每轮 `drivePulse()` 的短脉冲为 `WEB_DRIVE_PULSE_MS`（30ms）。**巡线分支例外**：手柄只读按键（`handleGamepad(false, false)`），不加 `delay`、不刹车，否则巡线控制频率和轮速都会被拖垮（踩坑 6.1）。
