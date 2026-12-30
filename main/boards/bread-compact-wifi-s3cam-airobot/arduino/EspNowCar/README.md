# EspNowCar — XiaoZhi ESP-NOW 小车底座（ESP8266 + L298N）

> 本板文档索引：[README](../../README.md) · 主控侧说明：[docs/06-espnow-and-network.md](../../docs/06-espnow-and-network.md)

ESP8266 两路直流电机小车底座，带 1 个头部云台舵机（语义同 UNO 麦轮底座的舵机 1）。
通过主控现有 **ESP-NOW 自动发现**接入（节点号 **5**，设备名「小车底座」），
**纯明文 ESP-NOW**（ESP8266 不支持 PMK/LMK 加密；主控收到 `@n5 plain` 后把它登记为明文对端）。

- 不配置 SSID / 密码 / 信道 / 主控 MAC：开机在信道 1..13 hop（500ms/信道），收到主控
  `@beacon <信道>` 即锁定并跟随；
- 节点自描述能力（`info`），主控零设备硬编码；网页「机器人控制」页选择「ESP-NOW 小车底座」
  即可用摇杆 / 速度 / 停止 / 舵机 / 回正控制；
- AI 的 `self.uno.*` 工具跟随当前启用底座自动路由到本车（支持 5 个特技动作与开关灯，巡线不支持）；
- 安全：看门狗 1500ms 无新驱动命令自动停车；失联 3000ms 自动停车并重新扫描；上电默认停。

## 硬件与接线

| 元件 | 引脚 | 接到 ESP8266（NodeMCU / D1 mini） | 说明 |
|---|---|---|---|
| 迷你 L298N（无 ENA/ENB） | IN1 | D1(GPIO5) | 右轮 **PWM 调速**（`analogWrite`） |
| 迷你 L298N | IN2 | D2(GPIO4) | 右轮方向（HIGH=反转） |
| 迷你 L298N | IN3 | D5(GPIO14) | 左轮 **PWM 调速**（`analogWrite`） |
| 迷你 L298N | IN4 | D6(GPIO12) | 左轮方向（HIGH=反转） |
| 迷你 L298N | OUT1/OUT2、OUT3/OUT4 | 右电机、左电机 | 若转向相反，对调该电机的两根线 |
| 迷你 L298N | 12V / GND | 电池正 / 电池负（与 ESP8266 共地） | 电机电源；**本板没有 5V 输出口** |
| 舵机 | 信号（橙/黄） | D4(GPIO2) | **必须 10kΩ 上拉到 3.3V**（见下） |
| 舵机 | VCC / GND | 独立 5V / GND（与 ESP8266 共地） | 不要直接从板载 3V3 取电 |
| 灯（单针脚） | 信号 | D7(GPIO13) | 高电平点亮；LED 串限流电阻或接小灯模块，GND 共地 |
| NodeMCU | VIN(5V) / GND | USB 供电，或电池经独立 5V 降压模块接 VIN / 共地 | **不能从 L298N 取 5V**（无 5V 输出口）；用 USB 供电时 VIN 不用接 |

> **迷你 L298N 没有 ENA/ENB**：IN1~IN4 直接支持 PWM 调速。固件用 `setMotor(speedpin, dirpin, speed)`
> 两根 IN 脚都支持 PWM：
> - 正转（speed > 0）：IN2=0，IN1=`analogWrite(speed)`；
> - 反转（speed < 0）：IN1=0，IN2=`analogWrite(|speed|)`；
> - 停车（speed == 0）：两脚都 0。
> 正反转都是「驱动占空比 D + 其余时间悬空」完全对称（旧实现反转时另一脚恒高、非驱动期变刹车，
> 实测左转/右转速度不一样，不要改回去）。
> 若某轮转向相反，直接对调该电机 OUT1/OUT2（或 OUT3/OUT4）两根线即可。
>
> **为什么 D4(GPIO2) 要加 10kΩ 上拉**：GPIO2 是 ESP8266 启动模式引脚（上电必须为高）。
> 舵机信号线在上电瞬间是高阻态，若被拉低会导致进不了 Flash 启动（串口一直 `ets Jan 8 ...` 或反复复位）。
> 加 10kΩ 从 D4 上拉到 3.3V 可保证启动电平正确，再让程序接管 PWM。
>
> **L298N 逻辑电平**：ESP8266 输出 3.3V，迷你 L298N 的 IN 高电平阈值约 2.3V，通常可直接驱动；
> 若电机不转，先确认共地、电池电压与 IN1~IN4 四根线是否接对。
>
> **供电**：迷你 L298N **没有 5V 输出口**，不能给 NodeMCU 供电。NodeMCU 用 USB 供电，或电池经
> 独立 5V 降压模块接 VIN；舵机也用独立 5V（可用降压模块另一路 5V）。电机与舵机启动电流大，
> 建议加 100~470µF 退耦电容，避免拉低 5V 导致 ESP8266 复位。所有 GND（电池负、NodeMCU、
> L298N、舵机、降压模块/5V 电源负）必须共地。
>
> 接线示意图：高清图 [wiring-car.png](wiring-car.png)（矢量源文件 [wiring-car.svg](wiring-car.svg)）

## 协议（与主控 `espnow_home.cc` 同构，明文）

| 方向 | 报文 | 用途 |
|---|---|---|
| 节点→主控 | `@n5 plain` | **明文自声明**：主控据此把本节点 MAC 登记为 `encrypt=false` 对端（ESP8266 解不开加密）；每次收到 beacon 与 `info` 一起重报 |
| 节点→主控 | `@n5 info 小车底座 drive:forward(spd),back,left,right,stop,speed,read;servo:set(0-180),home,home_set,read;stunt:yaotou,shandian,zhuanquan,sxzw,diaotou;light:on,off,read` | 能力自描述（报文 ≤200B；每项 spec ≤47B，主控 `kCapSpecLen=48` 会截断超长文案） |
| 主控→节点 | `@n5#42 do drive forward 200` | 目标态驱动（带序号信封；回执原样带回 `#42`） |
| 节点→主控 | `@n5#42 ok drive forward 200` | 执行回执（主控据此销账并写状态缓存） |
| 主控→节点 | `@n5#43 do servo set 90` | 头部舵机角度 0-180 |
| 节点→主控 | `@n5#43 ok servo 90` | 回执 |
| 节点→主控 | `@n5 evt drive forward 200` / `@n5 evt servo 90` / `@n5 evt light on` | 状态事件（主控推送 web 状态） |
| 节点→主控 | `@n5 evt hb 1` | 每 5 秒心跳（刷新在线 + 推动主控补发未确认命令） |

- 上行一律明文广播，每条连发 3 次（间隔 150ms）；同键合并（`evt drive` / `ok drive` 等）。
- 同 `seq` 重复命令只重发上次回执，不重复执行。
- 收包按 `len` 补 `'\0'` 再解析（与 `EspNowNode` 同一约定）。

## 能力与动作

| 能力 | 动作 | 参数 | 说明 |
|---|---|---|---|
| `drive` | `forward` / `back` / `left` / `right` | `speed`(70-255，可选) `duration_ms`(0-10000，可选) | 目标态驱动；`duration_ms=0` 时靠看门狗/后续命令保持 |
| `drive` | `stop` | 无 | 立即停车 |
| `drive` | `speed` | `70-255` | 只改速度（行驶中立即生效） |
| `drive` | `read` | 无 | 返回 `forward 200` / `stop` |
| `servo` | `set` | `0-180` | 转到指定角度 |
| `servo` | `home` | 无 | 回到回正角（默认 82°，存 EEPROM） |
| `servo` | `home_set` | `0-180` | 设置回正角并转过去（存 EEPROM；flash 写入在 loop 中执行，不在 ESP-NOW 回调里） |
| `servo` | `read` | 无 | 返回当前角度 |
| `stunt` | `yaotou` / `shandian` / `zhuanquan` / `sxzw` / `diaotou` | 无 | 特技：摇头 / 闪电走位 / 转圈 / 蛇形走位 / 调头（非阻塞时间轴，总时长 ≤3.5s；新驱动命令/失联会打断） |
| `light` | `on` / `off` | 无 | 开灯 / 关灯（单针脚 D7，高电平点亮） |
| `light` | `read` | 无 | 返回 `on` / `off` |

**看门狗**：非 `stop` 驱动命令后 **1500ms** 内没有新驱动命令自动停车；主控网页遥控每 250ms
发一次目标态心跳，AI 单条命令带 `duration_ms`。**失联**：**3000ms** 未收到主控任何报文（含 beacon）
立即停车并回 hop 重扫。

## 编译与烧录

需要 Arduino **esp8266 core 3.x**（实测 3.1.1）与 `arduino-cli`。板子接 USB 后先确认端口（Windows 设备管理器里
`USB-SERIAL CH340 (COMx)`；`arduino-cli board list` 也能看到）。4MB Flash 的 NodeMCU 用 `esp8266:esp8266:nodemcuv2`
（Wemos D1 mini 用 `esp8266:esp8266:d1_mini`）。

### 方式 A：复用本机 Mixly 2.0 自带的 core（已实测通过，免下载）

Mixly 2.0 自带 esp8266 core 3.1.1 和工具链，设置 `ARDUINO_DIRECTORIES_DATA` 指向它即可：

```bat
:: CMD（仓库根目录执行）
set "ARDUINO_DIRECTORIES_DATA=D:\Program Files\mixly2.0\arduino-cli\Arduino15"
arduino-cli compile --fqbn esp8266:esp8266:nodemcuv2 ^
    main\boards\bread-compact-wifi-s3cam-airobot\arduino\EspNowCar
arduino-cli upload -p COM17 --fqbn esp8266:esp8266:nodemcuv2 ^
    main\boards\bread-compact-wifi-s3cam-airobot\arduino\EspNowCar
```

```bash
# Git Bash / PowerShell（仓库根目录执行）
export ARDUINO_DIRECTORIES_DATA="D:/Program Files/mixly2.0/arduino-cli/Arduino15"
arduino-cli compile --fqbn esp8266:esp8266:nodemcuv2 \
    main/boards/bread-compact-wifi-s3cam-airobot/arduino/EspNowCar
arduino-cli upload -p COM17 --fqbn esp8266:esp8266:nodemcuv2 \
    main/boards/bread-compact-wifi-s3cam-airobot/arduino/EspNowCar
# 或先编译到目录再上传：
# arduino-cli compile ... --output-dir build_car
# arduino-cli upload -p COM17 --fqbn esp8266:esp8266:nodemcuv2 --input-dir build_car ...
```

实测编译占用：RAM 30732/80192 (38%)、Flash 252660 bytes (24%)；上传约 20 秒，结束后自动硬复位运行。

### 方式 B：标准安装 core

```bash
arduino-cli config add board_manager.additional_urls \
    https://arduino.esp8266.com/stable/package_esp8266com_index.json
arduino-cli core update-index
arduino-cli core install esp8266:esp8266@3.1.1
```

> 国内直连 GitHub 下载工具链常超时；可改用方式 A，或给 `arduino-cli` 配镜像/代理后再装。

### 烧录后确认

```bash
arduino-cli monitor -p COM17 -c baudrate=115200   # 串口独占，Ctrl+C 退出
```

打开串口后按一下板子 RST（或重新插拔 USB）应看到启动日志：

```
[启动] ==== 节点 5（小车底座）上电 ====
[启动] 舵机回正=82 当前=82
[信道] 本机MAC=xx:xx:xx:xx:xx:xx 扫描信道 1..13 已连路由器=0 当前信道=1
```

- 开头一段乱码是 ESP8266 ROM 的 74880 启动日志在 115200 下的正常现象，不是烧录失败；
- 接上主控并通电后出现 `[信道] 已锁定主控，当前信道 N` 即接入成功；
- 上传卡住/找不到端口：按住板子 FLASH（IO0）键，点按 RST 后松开 FLASH 进入下载模式再上传；
- 上电反复重启：检查 D4(GPIO2) 的 10kΩ 上拉、舵机是否独立 5V 供电、是否共地。

## 串口日志

| 日志 | 含义 |
|---|---|
| `[启动] ==== 节点 5（小车底座）上电 ====` | 上电 |
| `[启动] 舵机回正=82 当前=82` | EEPROM 里的回正角 |
| `[信道] 本机MAC=… 扫描信道 1..13 …` | 开始找主控 |
| `[信道] 已锁定主控，当前信道 N` | 收到 beacon |
| `[信道] 跟随主控切到 N` | 主控换信道后跟随 |
| `[信道] 与主控失联（>3000ms），已停车并重新扫描` | 失联保护触发 |
| `[收到] drive forward -> ok forward 200` | 收到命令并执行 |
| `[驱动] 自动停车（看门狗超时）` / `（duration 到期）` | 安全停车 |

不想看日志可把文件顶部 `#define NODE_LOG` 改为 0（编译期移除）。

## 排错

| 现象 | 检查 |
|---|---|
| 主控 `self.home.devices` 看不到节点 5 | 串口是否出现 `[信道] 已锁定主控`；主控 ESP-NOW 是否启动；`plain` 是否被主控接收（主控 `kMaxNodes` 需 ≥6） |
| 节点上线但命令无反应 | 看主控 ESP-NOW 日志 `收到节点5消息`；确认主控已收到 `@n5 plain` 且以明文登记；检查网页当前启用底座是否为「ESP-NOW 小车」 |
| 网页切到小车提示离线 | 节点是否上电、是否已锁定主控信道；主控 `UnoStatusJson` 的 `online` 来自 15 秒内收到任何上行（含 5 秒心跳） |
| 电机不转 | 共地、电池电压、L298N 逻辑供电；IN1~IN4 是否按 D1/D2/D5/D6 接线 |
| 电机转向相反 | 对调该电机 OUT1/OUT2（或 OUT3/OUT4）两根线，或改 `applyMotors()` 里的正负号 |
| 左转/右转方向反了 | 对调 `left`/`right` 分支里的电机方向 |
| 上电反复复位/进不了程序 | D4(GPIO2) 是否加了 10k 上拉；舵机是否由独立 5V 供电；是否共地 |
| 舵机不动/抖动 | 舵机电源是否独立 5V、电流是否足够；信号是否接 D4；角度是否被限位卡住 |
| 走一下就停 | 正常：看门狗 1500ms 无人续命即停；网页遥控需保持页面打开（4Hz 心跳），AI 命令带 duration |

## 验证步骤

1. 上电串口出现 `[启动] … 节点 5（小车底座）上电`，随后 `[信道] 已锁定主控`；
2. 主控 `self.home.devices` 出现节点 5「小车底座」，能力 `drive`/`servo`/`stunt`/`light`，`online: true`；
3. 网页「机器人控制」页底座选择「ESP-NOW 小车底座」：摇杆前进/后退/左转/右转、速度、停止正常；
4. 舵机滑块、回正、回正设置生效；重新上电回正角保持；
5. AI 「前进」/「停下」/「头部舵机转 90 度」/「特技」（1-5）/「开灯」「关灯」生效；AI 说「巡线」时提示当前底座不支持；
6. 松开摇杆 1.5 秒内停车；拔主控电 3 秒内停车；切回 UNO 底座时小车立即停车；
7. 主控重启 / 换路由器信道后节点自动重锁并重报 `plain`+`info`。
