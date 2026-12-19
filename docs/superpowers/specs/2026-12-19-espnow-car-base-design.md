# ESP-NOW 小车底座 + 主控底座切换设计

日期：2026-12-19
范围：`main/boards/bread-compact-wifi-s3cam-airobot/`（主控固件、web、文档）+ 新增
`arduino/EspNowCar/`（ESP8266 固件）

## 目标

- 新增一个 **ESP8266（Arduino）两路电机小车底座**：L298N 驱动两路直流电机，支持
  前进 / 后退 / 左转 / 右转 / 停止 / 调速；另带 1 个**头部云台舵机**（0-180°，
  默认回正 82°，与现有 Arduino UNO 麦轮底座的舵机语义一致）。
- 用主控现有的 **ESP-NOW 自动发现**接入：不配置 SSID / 密码 / 信道 / MAC，节点
  自 hop 找主控 beacon、自描述能力（`info`），复用 `self.home.devices`。
- **延用现有 web「机器人控制」页**控制它：摇杆、速度、停止、舵机、回正照常可用。
- 同一时刻只启用一个底座：web 上可在「Arduino UNO 底座」与「ESP-NOW 小车底座」间
  切换，选择存 NVS、断电保留；AI 的 `self.uno.*` 工具跟随当前启用底座。
- 低延迟：ESP-NOW 首包直达（正常 5~30ms），电机命令为「目标态 + 看门狗」，
  web 4Hz 心跳保持运动；无命令/失联自动停车。

## 非目标

- 不做两个底座同时控制；不做真实双工互斥的硬件检测（只用软件启用项）。
- 不新增 MCP 工具（复用 `self.uno.*` 和 `self.home.control`）。
- 不改现有 ESP32 居家节点（`arduino/EspNowNode/`）及已接入设备的行为。
- 不新增第三方库（ESP8266 侧用 Arduino 核心自带 `espnow`、`Servo`）。
- 不接 AP、不做 WiFi HTTP 控制（全程 ESP-NOW）。

## 反目标（失败判定）

- 破坏现有 UNO 底座任一功能（遥控、舵机、回正、特技、巡线、AI 工具、诊断）。
- 增加常驻任务、堆增长或明显内部 RAM 占用；拖慢聊天/相机/音频/现有 ESP-NOW。
- 主控新增任何 `ESP_LOG`（UART0 与 UNO 指令共用，日志走现有 `[UNO]`/ESP-NOW 通道）。
- 小车误动作：上电乱转、失联不停车、切换底座不停旧底座。

## 关键约束（已调研确认）

| 约束 | 来源 | 影响 |
|---|---|---|
| ESP8266 的 ESP-NOW **只支持明文**（无 PMK/LMK） | ESP8266 SDK | 主控对它的单播 peer 必须 `encrypt=false` |
| 主控收到节点首包即按 `encrypt=true` + LMK 登记 peer | `espnow_home.cc` HandleRecv | 需识别明文自声明后再登记 |
| 主控节点数上限 `kMaxNodes=4`，节点号 1~4 已用满 | `espnow_home.h` | 扩到 6，小车节点号 **5** |
| 每节点只留 1 条在途命令，新命令覆盖旧命令 | `EspNowHome::SendTo` | 高频控制必须是幂等目标态；web 4Hz 心跳可覆盖 |
| 单包 ≤200B；字段空格分隔；收包须按 len 补 `'\0'` | 现有协议 | 小车 `info` 文本须 ≤200B |
| ESP32-S3 `esp32:esp32` core 3.3.10；ESP8266 core 未安装 | `arduino-cli core list` | 实现前安装 `esp8266:esp8266` |
| 主控待机 `WIFI_PS_MAX_MODEM`（web 控制页连接时已升 PERFORMANCE） | 板级现有逻辑 | 沿用，不改省电策略 |
| UART0 与 UNO 共用 | 板级约束 | 主控侧不加日志 |

## 方案与取舍

### 底座接入方式

- **A. 主控识别明文自声明节点（选定）**：节点首包发 `@n5 plain`，主控据此把该节点
  登记为明文 peer；其余协议（`info`/`do`/`ok`/`evt`）与 ESP32 节点完全一致。
  代价：主控改 `espnow_home.cc` 一处登记逻辑 + `kMaxNodes`。
- B. 主控按 MAC 白名单硬编码明文：需改代码且失去「零配置自描述」，弃用。
- C. 把主控变成全局明文 ESP-NOW：降低已有 ESP32 节点的加密保护，弃用。

### web / AI 复用方式

- **A. 增加「底座路由层」（选定）**：现阶段 AI 的 `self.uno.*` 与 web `UnoWebApi`
  最终都落到 `SendUartMessage(cmd)`（串口指令）。在它前面加一层按当前启用底座
  分发：UNO → 原串口路径；小车 → 翻译成 ESP-NOW `do` 发给节点 5。
  web 面板、AI 工具、状态 JSON、回正 NVS 全部复用，前端只加一个底座下拉和少量
  禁用提示。
- B. web 另做一个小车专用面板与专用 WS 接口：前端与 AI 工具体系两套，重复，弃用。
- C. 小车自己连 WiFi 用 HTTP：失去 ESP-NOW 自动发现与零配置，弃用。

### ESP-NOW 下行与延迟

- 主控 `SendTo` 立即发首包，不阻塞、不排队；节点执行后回 `ok#seq` 销账，丢包才
  按 150ms 重传。小车节点常醒（`WiFi.setSleep(false)`），`loop()` 内不阻塞。
- 小车命令语义为**目标态**：`forward/left/...` 一直保持，直到新命令、`stop`、
  `duration_ms` 到期或看门狗超时。web 4Hz 心跳天然保活；AI 单条命令带 `duration`。

## 详细设计

### 1. 主控：ESP-NOW 明文节点支持（`espnow_home.h/.cc`）

- `kMaxNodes` 4 → **6**（节点号 1~6；小车固定 5）。
- `DeviceEntry` 增加 `bool plain`、`bool peer_registered`。
- `HandleRecv` 调整登记顺序：先解析 `@n<id>[#seq]` 并拷贝正文，再决定 peer 登记
  - 正文为 `plain`（新报文 `@n5 plain`）：设 `dev.plain=true`；删除已存在的旧 peer
    （若曾被加密登记）并以 `encrypt=false` 重新登记；直接返回（不进 state、不去重）。
  - 其它正文：首次见到该 MAC 时按 `dev.plain ? 明文 : 加密（kLmk）` 登记；已有
    ESP32 节点行为不变（仍加密）。
  - 每条收到的上行仍刷新 `last_seen_ms`、触发 pending 重发提前。
- 明文 peer 的 `esp_now_send` 无需其他改动（`esp_now_peer_info_t.encrypt=false`）。
- ESP8266 每收到 beacon 都重发 `plain` + `info`，主控重启后自动自愈。
- 不加日志、不新增堆分配；静态增量约几十字节。

### 2. 主控：底座路由层（板级 `compact_wifi_board_s3cam_airobot.cc`）

- 状态：`enum class BaseKind { kUno, kCar }`，成员 `active_base_`，NVS
  namespace `base`、key `active`（0=UNO 默认，1=Car）；启动时读取。
- 统一发送入口：现有 `SendUartMessage(cmd, debounce)` 保留为 **UNO 专属**实现；
  新增 `SendBaseCommand(cmd, debounce)`：
  - `active_base_ == kUno` → 调 `SendUartMessage`（原样，含串口队列/防抖/日志）。
  - `active_base_ == kCar` → 翻译后 `espnow_home_.SendTo(5, body)`，返回值约定与
    现有 web 接口一致（成功为"指令已提交…"文本，失败含"失败"）。
- 指令翻译表（现有命令 → 节点 5 的 `do` 正文）：

| 现有命令 | 小车 `do` 正文 | 说明 |
|---|---|---|
| `drive-forward-<spd>` / `drive-back-...` / `drive-left-...` / `drive-right-...` | `do drive <dir> <spd>` | 无 duration，看门狗保持（web 4Hz 刷新） |
| `drive-stop` | `do drive stop` | 立即停 |
| `speed-<spd>` | `do drive speed <spd>` | 仅改速度 |
| `servo-<deg>` | `do servo set <deg>` | 头部角度 |
| `servo-home` | `do servo home` | 回正 |
| `servo-home-set <deg>` | `do servo home_set <deg>` | 存回正角并回正 |
| `go-*` / `tj-*` / `line-*` / `diag` | 不支持 | 返回明确文本「当前底座(ESP-NOW 小车)不支持该动作」 |

- AI `self.uno.action` 在 car 模式：`action` 0/1/2/3/4 → stop/forward/back/left/right；
  5~10（平移/斜移）返回不支持；`steps` 换算 `duration_ms = steps*100`（上限 10000）
  带在 `do drive <dir> <spd> <duration_ms>` 末尾，由小车侧定时停车。基础速度取
  当前 `uno_speed_`（未设置用 200，钳位 70-255）。
- AI `self.uno.teji` / `self.uno.line_follow` 在 car 模式返回不支持；`self.uno.speed`
  与 `self.uno.servo` 照常。
- `SetServoHome` / `ApplyServoHome` 走 `SendBaseCommand`（car → `do servo home_set <N>`；
  切换/上线时下发主控 NVS 里的回正角）。
- `self.home.control`：若目标是节点 5 且 `active_base_ != kCar`，返回
  「当前未启用小车底座，请先在网页机器人控制页切换」；其它节点行为不变。
- 切换 `SetActiveBase(kind)`（在主任务执行）：
  1. 若相同则直接返回；
  2. 先给**旧**底座发停止（UNO：`drive-stop`；Car：`do drive stop`）；
  3. 写 NVS、更新 `active_base_`；
  4. 若切到 Car 且节点 5 已见过：下发回正角；若未见过则节点上线后由 `info` 事件
     补发一次（板级在 `HandleRecv` 回调 `info` 场景用已有主任务 `Schedule` 处理）。
  5. 推送状态给 web（`WebNotifyUnoStatus`）。

### 3. 主控：状态与 web

- `UnoStatusJson()` 按 `active_base_` 分派，保持现有字段（`mode`/`action`/`speed`/`servo`），
  新增 `"base":"uno"|"car"`，car 分支加 `"online":bool`：
  - car 状态从节点 5 的 `state` 解析：`drive=forward 200`、`servo=90`；`mode`：
    `drive` 非 stop 时 `moving`，否则 `idle`；离线时 `online=false`。
  - UNO 分支行为与字段不变（仅多 `base` 字段，前端忽略未知字段）。
- `UnoWebApi` 增加 `get_base()`、`set_base(const std::string&)`（返回 JSON）；
  `http_upload_server.cc` 新增 WS action：
  - `base_get` → `{"base":"uno"|"car","online":bool}`
  - `base_set`（`base` = `uno`|`car`）→ `{"ok":true,"base":...}` / 错误 JSON
  - REST `GET /uno` 响应自然带上 `base`（走 `get_status`）。
- web（`web/index.html`）：
  - `#panel-uno` 顶部新增「底座」下拉/分段选择（Arduino UNO 底座 / ESP-NOW 小车底座），
    打开面板时 `base_get` 同步，变更时 `base_set`；切换前提示停车。
  - 切到 car：禁用/隐藏 `检测 Arduino 连接`、`测试当前舵机角度` 两个诊断按钮与
    `unoDiagResult`，显示小车在线状态；摇杆、速度、停止、舵机滑块、回正、回正设置
    保持可用。所有 `uno_*` WS 指令不变（服务端按底座路由）。
  - `renderUnoStatus` 继续按 `servo` 同步滑块；可选用 `j.online` 显示离线提示。
  - 切换底座时若当前正在摇杆驱动，前端先 `unoStop()`。
- 状态推送：ESP-NOW 上行处理（已有主任务 `Schedule` 回调）中，若 `node_id == 5`
  且 `active_base_ == kCar`，调用 `WebNotifyUnoStatus()`。
- 日志：car 命令与回执沿用现有 `LogCaptureAppend("[UNO] …")` 指令记录区，便于排查；
  不新增 `ESP_LOG`。

### 4. ESP8266 固件：`arduino/EspNowCar/EspNowCar.ino`（+ README、接线图）

**硬件与引脚（NodeMCU / Wemos D1 mini，ESP8266）**

| 功能 | 引脚（建议） | 说明 |
|---|---|---|
| L298N IN1 / IN2 | D1(GPIO5) / D2(GPIO4) | 右电机方向（或按实际调换） |
| L298N IN3 / IN4 | D5(GPIO14) / D6(GPIO12) | 左电机方向 |
| L298N ENA / ENB | D7(GPIO13) / D8(GPIO15) | PWM 调速；ENB 上电低=默认停 |
| 舵机信号 | D4(GPIO2) | 加 10kΩ 上拉到 3.3V，避免拉低 GPIO2 影响启动；舵机 5V 独立供电、共地 |
| 供电 | 电池/L298N 5V → NodeMCU 5V/VIN，L298N 12V 与 GND 共地 | 舵机电源独立退耦，避免复位 |

- 代码：不连 AP；`WiFi.mode(WIFI_STA)`、`WiFi.disconnect(false, true)`、
  `WiFi.setSleep(false)`；`esp_now_init()`、`esp_now_set_self_role(ESP_NOW_ROLE_COMBO)`、
  广播 peer、`esp_now_register_recv_cb/send_cb`；`wifi_set_channel` 跟随 beacon。
- 协议（与 `EspNowNode` 同构，纯明文）：
  - 上行一律广播明文：`@n5 plain`（收到 beacon 时先于 `info` 重发）、
    `@n5 info 小车底座 drive(...):...,servo(...):...`、`@n5#<seq> ok <cap> <结果>`、
    `@n5 evt hb 1`（5 秒心跳）。上行每条连发 3 次（150ms），6 槽队列 + 同键合并。
  - 下行解析 `@n5#<seq> do <cap> <action> [args]`；同 `seq` 重复只重发回执不重复执行；
    收包先按 len 补 `'\0'`。
  - 能力表（`info` 总长 ≤200B，实现时打印长度确认）：
    - `drive`（两路电机）: `forward(speed),back(speed),left(speed),right(speed),stop(),read()`
    - `servo`（头部云台）: `set(0-180),home(),home_set(0-180),read()`
  - 回执把状态写入主控 `state`：`ok drive forward 200`、`ok servo 90`。
- 行为：
  - 方向/速度：两路 PWM（0-255，有效下限 70）；`left`/`right` 原地差速转；
    `stop` 立即停止并清看门狗。
  - 看门狗：非 stop 驱动命令后 **1500ms** 无新驱动命令自动停车（web 4Hz 心跳可保持）；
    命令带 `duration_ms`（>0，上限 10000）时到期自动停。
  - 失联：超过 3000ms 未收到主控任何报文（含 beacon）立即停车；上电默认停。
  - 舵机：core 自带 `Servo` 库，50Hz，角度 0-180，默认回正角 82（主控 NVS 为准，
    通过 `do servo home_set <N>` 同步；未收到则用 82）。
  - 日志：可开（串口独占，115200），中文分类标签；提供 `#define NODE_LOG` 关闭。

### 5. 文档

- 新增 `arduino/EspNowCar/README.md`（接线、编译烧录、协议、能力表、日志、排错、
  验证清单）与接线图（svg/png，风格同 `arduino/EspNowNode`）。
- 更新 `main/boards/bread-compact-wifi-s3cam-airobot/docs/06-espnow-and-network.md`
  补充明文节点与底座切换说明；板级 `README.md` 文档索引与常见问题加一行。
- 更新 `arduino/EspNowNode/README.md` 协议表补充 `plain` 报文（向后兼容说明）。

## 测试与验证

1. 主机测试：`python3 -m unittest discover -s scripts/tests -v`。
2. 主控构建：`python scripts/build.py bread-compact-wifi-s3cam-airobot --name bread-compact-wifi-s3cam-airobot`，
   确认 `heap_caps_get_free_size(MALLOC_CAP_INTERNAL)` 改动前后差值并记录（预期静态
   增量 < 0.3KB，无新增任务/堆）。
3. ESP8266：安装 `esp8266:esp8266` core 后用 `arduino-cli compile --fqbn esp8266:esp8266:nodemcuv2 arduino/EspNowCar` 编译通过。
4. 真机：小车发现上线（`self.home.devices` 出现节点 5 且 `online:true`）；
   web 切换底座 → 摇杆前进/后退/左转/右转/调速/停止；舵机滑块/回正/回正设置；
   AI `self.uno.action`/`speed`/`servo` 在 car 模式生效，`teji`/`line_follow` 提示
   不支持；切换底座时旧底座停车；拔电/失联自动停车；主控重启/换信道自愈；
   UNO 底座原有功能回归通过。
5. 仅硬件验证项（需实车）：电机转向/速度曲线、舵机角度与限位、L298N 3.3V 逻辑电平、
   供电跌落与上电默认状态。

## 待实现时确认/开放点

- ESP8266 Arduino core 3.x 的 ESP-NOW 头文件与函数签名（安装 core 后核对，
  预计为 `espnow.h`：`esp_now_init` / `esp_now_set_self_role` / `esp_now_add_peer` /
  `esp_now_send` / `esp_now_register_recv_cb`）。
- ESP8266 `Servo` 库与 WiFi 共存稳定性需实测；若脉冲抖动则改用软件定时/其他核心库，
  不改主控协议。
- `EspNowHome::SendTo` 被 4Hz 目标态命令覆盖 pending 时 ACK 匹配行为需实测确认
  （预期最新命令 ACK 销账，旧 ACK 被忽略，不产生 `cmdfail`）。
- 主控 `self.home.control` 对未启用底座节点 5 的拦截为本次选择；若希望 AI 始终能
  直接控制节点 5，可在实现后调整。
- 引脚表为建议值，以实际接线/开发板丝印为准；不得改动已有板/节点的引脚。
