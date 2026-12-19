# ESP-NOW 小车底座 + 主控底座切换 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 新增 ESP8266 ESP-NOW 两路电机 + 云台舵机小车底座，并让主控通过「当前启用底座」在现有 UNO 串口底座与它之间路由 web 遥控和 AI `self.uno.*` 工具。

**Architecture:** 主控 `espnow_home` 增加明文节点自声明（`@n5 plain` → `encrypt=false`）并扩节点数上限；板级新增 `BaseKind` + `SendBaseCommand` 路由与指令翻译；web 复用现有机器人控制面板，仅加底座切换与诊断禁用；ESP8266 固件复刻现有文本协议（beacon 锁信道、`info` 自描述、`do`/`ok#seq`、心跳）并加看门狗停车。

**Tech Stack:** ESP-IDF v6.0.2（ESP32-S3 主控，C++）、Arduino esp8266 core 3.x（ESP8266 固件，C++）、原生 HTML/JS web、Python unittest 源码/逻辑测试。

**Spec:** `docs/superpowers/specs/2026-12-19-espnow-car-base-design.md`

## Global Constraints

- 主控 UART0 与 UNO 指令共用：主控侧**不得新增 `ESP_LOG`/`printf`**，日志只走现有 `LogCaptureAppend("[UNO] …")` 或 ESP-NOW 链路事件。
- 内存底线：不新增常驻任务、不新增持续堆分配；`kMaxNodes` 扩到 6 只增加静态数组；记录 `idf.py size` 的前后 DRAM/.bss 增量并在提交说明里报告。
- ESP32 节点（节点 1~4）行为与加密不变；ESP8266 小车节点号固定 **5**，纯明文，无 PMK/LMK。
- ESP-NOW 单包 ≤200B；字段只用空格分隔；收包按 len 补 `'\0'`；上行每条连发 3 次（150ms）。
- ESP8266 小车：`drive`/`servo` 两个能力；非 stop 驱动 **1500ms** 无新驱动命令自动停；**3000ms** 未收到主控任何报文停车；上电默认停。
- 不改已有板/节点引脚；新固件目录 `arduino/EspNowCar/`。
- 主控 NVS：`Settings("base", true)`，key `active`（0=UNO 默认，1=Car）。
- 现有 web 指令字符串格式不变：`drive-<dir>-<spd>`、`drive-stop`、`speed-<spd>`、`servo-<deg>`、`servo-home`、`servo-home-set <deg>`。
- 提交格式 `<type>: <描述>`；每个任务单独提交。

## Review Focus

- **明文登记顺序**：`@n5 plain` 必须在登记 peer 前被识别，否则先以 `encrypt=true`+LMK 登记，小车永远收不到下行；Task 1 测试固化。
- **切换底座不停旧底座**：切走前必须先给旧底座发停止（UNO `drive-stop` / car `do drive stop`），否则切走后旧底座继续动；Task 2 测试固化。
- **小车看门狗/失联停车**：web 松手或主控断电后电机必须在 1.5s/3s 内停，不能保持最后方向；Task 5 测试固化常量与逻辑。
- **4Hz 目标态覆盖 pending**：web 心跳每 250ms 发新命令会覆盖同节点 pending，最新 `ok#seq` 必须能销账、旧 seq ACK 不得误报失败；Task 2 测试固化（不改 `CompletePending` 的 seq 匹配语义）。
- **未启用底座不可控**：`self.home.control` 对节点 5 在 UNO 模式下应返回未启用提示，不得绕过路由直接驱动；Task 2 测试固化。

---

### Task 1: 主控 ESP-NOW 明文节点自声明 + 节点上限扩容

**Files:**
- Modify: `main/boards/bread-compact-wifi-s3cam-airobot/espnow_home.h`
- Modify: `main/boards/bread-compact-wifi-s3cam-airobot/espnow_home.cc`
- Test: `scripts/tests/test_espnow_home_protocol.py`

**Interfaces:**
- Consumes: 现有 `EspNowHome::HandleRecv` / `DeviceEntry` / `kMaxNodes`。
- Produces: `EspNowHome::kMaxNodes = 6`；`@n<id> plain` 上行报文支持；`DeviceEntry::plain` / `peer_registered`。

- [ ] **Step 1: 更新测试（先失败）**

在 `scripts/tests/test_espnow_home_protocol.py`：
- `MAX_NODES = 4` 改为 `6`。
- 新增测试 `test_plain_node_registration`：
  - 断言 `espnow_home.cc` 含 `strncmp(body, "plain", 5) == 0`（或等价 `plain` 分支）；
  - 断言该分支将 `dev->plain = true` 且登记 peer 时 `encrypt = false`；
  - 断言其它分支首次登记 peer 用 `dev->plain ? false : true` 语义（源码同时出现 `plain` 与 `peer.encrypt = !` / `encrypt = !dev->plain` 形式的赋值，按实现统一为 `peer.encrypt = !dev->plain;`）；
  - 断言 `last_mac`/`plain` 报文不会进入 `UpsertState`（`plain` 分支直接 `return;`）。
- 新增测试 `test_plain_node_survives_reboot`：断言 `HandleRecv` 中 `plain` 分支出现在 `HandleInfo` 调用之前与 `UpsertState` 调用之前（保证主控重启后首包 `plain` 能先重建明文 peer，不被当作状态写入）。

- [ ] **Step 2: 运行测试确认失败**

Run: `PYTHONUTF8=1 python -m unittest discover -s scripts/tests -p "test_espnow_home_protocol.py" -v`
Expected: FAIL（`MAX_NODES` 断言或 `plain` 分支缺失）

- [ ] **Step 3: 实现**

`espnow_home.h`：
- `static constexpr int kMaxNodes = 6;`
- `DeviceEntry` 增加 `bool plain = false; bool peer_registered = false;`。

`espnow_home.cc`：
- `HandleRecv` 调整顺序：解析 `@n<id>[#seq]` 后先把正文拷到 `body` 并补 `'\0'`；再 `FindOrCreateDevice` 并刷新 `last_seen_ms` / MAC；然后登记 peer：
  - 正文以 `"plain"` 开头（精确 `strcmp(body, "plain") == 0`）：设 `dev->plain = true;`，若 `esp_now_is_peer_exist(src_mac)` 且之前非明文则 `esp_now_del_peer(src_mac)`；再以 `peer.encrypt = false;` 登记，置 `dev->peer_registered = true;`，直接 `return;`（不进 state、不去重、不回调、不触发 pending 提前以外的逻辑）。
  - 其它正文：若 `!dev->peer_registered`（或 `!esp_now_is_peer_exist(src_mac)`）时登记，`peer.encrypt = !dev->plain;`，仅当 `!dev->plain` 时 `memcpy(peer.lmk, kLmk, sizeof(kLmk))`；登记成功置 `dev->peer_registered = true;`。
- 保留现有 `info`/`do`/`ok`/`err`/`say`/`evt` 解析与 pending 逻辑不变；`plain` 不写入 state。
- 不新增日志、不新增堆分配。

- [ ] **Step 4: 运行测试确认通过**

Run: `PYTHONUTF8=1 python -m unittest discover -s scripts/tests -p "test_espnow_home_protocol.py" -v`
Expected: PASS（全部）

- [ ] **Step 5: Commit**

```bash
git add main/boards/bread-compact-wifi-s3cam-airobot/espnow_home.h \
        main/boards/bread-compact-wifi-s3cam-airobot/espnow_home.cc \
        scripts/tests/test_espnow_home_protocol.py
git commit -m "feat: ESP-NOW 支持明文自声明节点并扩容到 6 节点"
```

---

### Task 2: 主控底座路由核心（NVS / 翻译 / 工具 / 状态 / 拦截）

**Files:**
- Modify: `main/boards/bread-compact-wifi-s3cam-airobot/compact_wifi_board_s3cam_airobot.cc`
- Test: `scripts/tests/test_base_route.py`（新建）

**Interfaces:**
- Consumes: Task 1 的 `EspNowHome::SendTo(int, const std::string&)`、`StateValue(int, const char*, char*, size_t)`、`IsOnline(int)`、`HasNode(int)`；现有 `SendUartMessage(const char*, bool)`、`UnoStatusJson()`、`InitializeUnoTools()`、`SetServoHome/GetServoHome/ApplyServoHome`。
- Produces（板级）:
  - `enum class BaseKind : uint8_t { kUno = 0, kCar = 1 };`
  - `static constexpr int kCarNodeId = 5;`
  - `static bool TranslateCarCommand(const char* cmd, char* body, size_t body_len);`
  - `std::string SendBaseCommand(const std::string& cmd, bool debounce = true);`
  - `void LoadBase();` / `bool SetActiveBase(BaseKind kind);`
  - `BaseKind ActiveBase() const;`
  - `int GetServoHomeValue() const;`（从 NVS `servo/home` 读取，默认 82，钳位 0-180）
  - `UnoStatusJson()` 增加 `"base":"uno"|"car"`，car 增加 `"online":bool`。

- [ ] **Step 1: 写失败测试** `scripts/tests/test_base_route.py`

Python 复刻并断言（风格同 `test_uno_debounce.py` + 源码断言）：
- 翻译表测试（复刻 `TranslateCarCommand` 的规则，断言源码包含对应分支）：
  - `drive-forward-180` → `do drive forward 180`；`drive-back-120` → `do drive back 120`；`drive-left-70` → `do drive left 70`；`drive-right-255` → `do drive right 255`；`drive-stop` → `do drive stop`；`speed-200` → `do drive speed 200`；`servo-90` → `do servo set 90`；`servo-home` → `do servo home`；`servo-home-set 90` → `do servo home_set 90`。
  - 不支持：`go-forward-10`、`tj-yaotou`、`line-start`、`diag 1 ping` 返回 False。
  - 非法速度/角度越界钳位（spd 70-255，deg 0-180）由上层保证；翻译函数按输入原样转发（与现有 web 端钳位一致）。
- 源码断言：
  - `BaseKind`、`kCarNodeId = 5`、`Settings("base"` 且 key `"active"`；
  - `SendBaseCommand` 在 `BaseKind::kCar` 分支调用 `TranslateCarCommand` 与 `espnow_home_.SendTo(kCarNodeId`；
  - `SetActiveBase` 中切换前先发旧底座停止（出现 `drive-stop` 与 `do drive stop`）；
  - AI 工具 `self.uno.action` 在 car 模式映射 0/1/2/3/4 → stop/forward/back/left/right，5~10 拒绝；`duration_ms` 计算包含 `steps * 100` 且上限 `10000`；
  - `self.uno.teji`、`self.uno.line_follow` 在 car 模式返回不支持文本；
  - `self.home.control` 回调对 `id == kCarNodeId && active_base_ != BaseKind::kCar` 返回包含「未启用小车底座」的文本；
  - `UnoStatusJson` 含 `"base"` 与 `"online"`，car 分支读 `StateValue(kCarNodeId, "drive"` / `"servo"`；
  - `SendBaseCommand` 不新增 `ESP_LOG`（板级文件 diff 中无新增 `ESP_LOG`）；
  - `espnow_home.cc` 的 `ok` 分支保持 `seq == 0 || pend->seq == seq` 匹配（4Hz 覆盖 pending 后只由最新 seq 销账）。

- [ ] **Step 2: 运行测试确认失败**

Run: `PYTHONUTF8=1 python -m unittest discover -s scripts/tests -p "test_base_route.py" -v`
Expected: FAIL

- [ ] **Step 3: 实现**

在 `compact_wifi_board_s3cam_airobot.cc`：
1. `enum class BaseKind : uint8_t { kUno = 0, kCar = 1 };`、`kCarNodeId = 5`；成员 `BaseKind active_base_ = BaseKind::kUno;`。
2. `LoadBase()`（构造/初始化 UNO 工具前调用）：`Settings settings("base", false); active_base_ = (settings.GetInt("active", 0) == 1) ? BaseKind::kCar : BaseKind::kUno;`。
3. `SetActiveBase(BaseKind kind)`：若相同 return true；先停旧（UNO：`SendUartMessage("drive-stop", false)`；Car：`espnow_home_.SendTo(kCarNodeId, "do drive stop")`）；写 `Settings("base", true).SetInt("active", kind==kCar?1:0)`；更新 `active_base_`；若切到 Car 且 `espnow_home_.HasNode(kCarNodeId)` 则 `SendBaseCommand("servo-home-set " + std::to_string(GetServoHomeValue()), false)`（回正值下发）；`WebNotifyUnoStatus();` return true。`GetServoHomeValue()` 实现为 `Settings("servo", false).GetInt("home", 82)` 并钳位 0-180。
4. `TranslateCarCommand(const char* cmd, char* body, size_t body_len) -> bool`：实现上表精确匹配（`snprintf` 输出 `do ...`），长度不足返回 false。
5. `SendBaseCommand(const std::string& cmd, bool debounce = true)`：
   - `kUno` → `return SendUartMessage(cmd.c_str(), debounce);`
   - `kCar` → `char body[64]; if (!TranslateCarCommand(cmd.c_str(), body, sizeof(body))) return "当前底座(ESP-NOW 小车)不支持该动作: " + cmd;`；`if (!espnow_home_.SendTo(kCarNodeId, body)) return "指令发送失败，ESP-NOW 小车节点未登记: " + cmd;`（含"失败"）；成功 `return "指令已提交，无需等待、查询或再次调用: " + cmd;`。
   - car 模式不走串口队列/UNO 防抖；`LogCaptureAppend("[UNO] > %s\n", body)` 记录一次（成功路径，保持网页指令记录可见）。
6. 路由替换：web `send_drive` 回调改调 `SendBaseCommand(cmd, !is_drive_pulse)`；`self.uno.speed` / `self.uno.servo` 改调 `SendBaseCommand`；`SetServoHome` 改调 `SendBaseCommand(cmd, false)`；`ApplyServoHome()` 改调 `SendBaseCommand(cmd, false)`。
7. `self.uno.action`：car 模式：action 0/1/2/3/4 映射 `stop/forward/back/left/right`，5~10 返回 `"当前底座(ESP-NOW 小车)不支持平移/斜移动作"`；方向动作拼 `do drive <dir> <speed> <duration_ms>`（`speed = uno_speed_ > 0 ? uno_speed_ : 200` 钳位 70-255；`duration_ms = min(steps * 100, 10000)`），直接 `espnow_home_.SendTo(kCarNodeId, ...)`，返回现有「指令已提交…」文本；UNO 模式保持现有 `go-<action>-<steps>` 串口路径。`self.uno.teji`/`self.uno.line_follow` 在 car 模式返回不支持文本。
8. `self.home.control`：在工具 lambda 中若 `id == kCarNodeId && active_base_ != BaseKind::kCar`，返回 `"当前未启用小车底座，请先在网页机器人控制页切换到底座：ESP-NOW 小车"`；其它节点与原逻辑不变（仍 `espnow_home_.SendTo(id, ...)`）。
9. `UnoStatusJson()`：UNO 分支原 JSON 加 `"base":"uno"`；car 分支构造：`base:"car"`、`online: espnow_home_.IsOnline(kCarNodeId)`、`mode`（`StateValue(kCarNodeId, "drive", buf, ...)` 首个字段非 `stop` 且在线 → `"moving"`，否则 `"idle"`）、`action`（上述 drive state）、`speed`/`servo` 从 state 解析（`drive=forward 200` → speed 200；`servo=90` → 90；缺失输出 `null`）。
10. 状态推送：在 ESP-NOW 上行 `Schedule` 回调（现有 `OnHomeEvent` 同处或新回调内）当 `node_id == kCarNodeId` 且 `active_base_ == BaseKind::kCar` 时调用 `WebNotifyUnoStatus()`；并在 `info` 到达且 car 启用时补发回正角（每个节点上线成功只发一次；用 `bool car_home_sent_` 标记，收到节点离线/重新 info 后可重发——实现为收到 `info` 后总是 `SendTo("do servo home_set <N>")`，幂等）。
11. 主控 `OnHomeEvent` 或上行回调无需其他业务改动；`self.home.devices` 自然显示节点 5。

- [ ] **Step 4: 运行测试 + 构建**

Run: `PYTHONUTF8=1 python -m unittest discover -s scripts/tests -p "test_base_route.py" -v` → PASS
Run: `PYTHONUTF8=1 python -m unittest discover -s scripts/tests -p "test_uno_*.py" -v` → PASS（原 UNO 测试回归）
（构建验证放到 Task 6 统一执行，可先 `python scripts/build.py bread-compact-wifi-s3cam-airobot --name bread-compact-wifi-s3cam-airobot` 编译确认无语法错误。）

- [ ] **Step 5: Commit**

```bash
git add main/boards/bread-compact-wifi-s3cam-airobot/compact_wifi_board_s3cam_airobot.cc \
        scripts/tests/test_base_route.py
git commit -m "feat: 主控增加底座路由层并支持 ESP-NOW 小车指令"
```

---

### Task 3: WS/REST 底座切换接口 + UnoWebApi 注入

**Files:**
- Modify: `main/boards/bread-compact-wifi-s3cam-airobot/http_upload_server.h`
- Modify: `main/boards/bread-compact-wifi-s3cam-airobot/http_upload_server.cc`
- Modify: `main/boards/bread-compact-wifi-s3cam-airobot/compact_wifi_board_s3cam_airobot.cc`
- Test: `scripts/tests/test_base_route.py`（追加断言）

**Interfaces:**
- Consumes: Task 2 的 `ActiveBase()`、`SetActiveBase(BaseKind)`、`UnoStatusJson()`（经 get_status）。
- Produces:
  - `UnoWebApi` 新增 `std::function<std::string()> get_base;` 与 `std::function<std::string(const std::string&)> set_base;`
  - WS action `base_get` → `{"ok":true,"base":"uno"|"car","online":bool}`；`base_set`（参数 `base` = `uno`|`car`）→ `{"ok":true,"base":...}` 或 `{"ok":false,"error":"..."}`。

- [ ] **Step 1: 追加失败断言到 `test_base_route.py`**

- 断言 `http_upload_server.h` 的 `UnoWebApi` 含 `get_base` 与 `set_base`；
- 断言 `http_upload_server.cc` 的 `WsHandleMessage` 处理 `"base_get"` 与 `"base_set"`，`base_set` 校验 `base` 取值 `"uno"`/`"car"`；
- 断言板级 `SetUnoWebApi({` 注入 `.get_base` 与 `.set_base`，且 `set_base` 调用 `SetActiveBase`；
- 断言 `get_base` 返回 JSON 含 `"base"` 与 `"online"`（`espnow_home_.IsOnline(kCarNodeId)`）。

- [ ] **Step 2: 运行测试确认失败**

Run: `PYTHONUTF8=1 python -m unittest discover -s scripts/tests -p "test_base_route.py" -v` → FAIL

- [ ] **Step 3: 实现**

`http_upload_server.h`：扩展 `UnoWebApi` 两字段（默认空 `std::function`，老注入不设时安全）。
`http_upload_server.cc`：在 `WsHandleMessage` 的 `uno_*` 分支附近新增：
- `base_get`：`resp = s_uno_api.get_base ? s_uno_api.get_base() : "{\"ok\":false,\"error\":\"unavailable\"}";`
- `base_set`：读取 `c_base = cJSON_GetObjectItem(root, "base")`；非 `"uno"`/`"car"` 返回 `{"ok":false,"error":"invalid base"}`；否则 `s_uno_api.set_base ? s_uno_api.set_base(c_base->valuestring) : ...`。
- REST `/uno` POST 增加 `base`/`base-set`（可选：`action=="base"` 读 `base` 字段调 `set_base`），保持现有 `uno_*` 不变。

板级 `SetUnoWebApi` 注入：
- `.get_base = [this]() { return BaseJson(); }`，`BaseJson()` 返回 `{"ok":true,"base":"uno|car","online":<car online or false>}`；
- `.set_base = [this](const std::string& b) { if (b=="uno") { SetActiveBase(BaseKind::kUno); return std::string("{\"ok\":true,\"base\":\"uno\"}"); } if (b=="car") { SetActiveBase(BaseKind::kCar); return std::string("{\"ok\":true,\"base\":\"car\"}"); } return std::string("{\"ok\":false,\"error\":\"invalid base\"}"); }`。
- 确保 WS 回调可能在 httpd 任务执行：`SetActiveBase` 里发送与 NVS 操作注意线程安全（用 `Application::Schedule` 或现有 `Schedule` 模式；状态推送已有 `WebNotifyUnoStatus`）。实现时：`set_base` 通过 `Application::GetInstance().Schedule([this, kind]{ SetActiveBase(kind); })` 切回主任务，并返回 `{"ok":true,"base":...}`。

- [ ] **Step 4: 运行测试**

Run: `PYTHONUTF8=1 python -m unittest discover -s scripts/tests -p "test_base_route.py" -v` → PASS

- [ ] **Step 5: Commit**

```bash
git add main/boards/bread-compact-wifi-s3cam-airobot/http_upload_server.h \
        main/boards/bread-compact-wifi-s3cam-airobot/http_upload_server.cc \
        main/boards/bread-compact-wifi-s3cam-airobot/compact_wifi_board_s3cam_airobot.cc \
        scripts/tests/test_base_route.py
git commit -m "feat: web 接口支持底座查询与切换"
```

---

### Task 4: web 机器人控制页底座切换

**Files:**
- Modify: `main/boards/bread-compact-wifi-s3cam-airobot/web/index.html`
- Test: `scripts/tests/test_web_base_switch.py`（新建）

**Interfaces:**
- Consumes: Task 3 的 WS `base_get` / `base_set`。
- Produces: `#baseSel` 下拉、`baseApplyUI()`、`loadBase()`；切到 car 时禁用 `#unoDiagPing`/`#unoDiagServo` 并显示 `#unoBaseHint`。

- [ ] **Step 1: 写失败测试** `scripts/tests/test_web_base_switch.py`

断言 `web/index.html`：
- 含元素 `id="baseSel"`，选项值 `uno` / `car`；
- 含 `wsSend({ action: 'base_get'` 与 `wsSend({ action: 'base_set'`；
- 切换回调调用 `unoStop()`（切换前停车）；
- 存在 `baseApplyUI`/等价函数在 car 时设置 `unoDiagPing`、`unoDiagServo` 为 `disabled = true`，`uno` 时恢复 `false`；
- 含小车上线状态提示元素 `id="unoBaseHint"`；
- 打开面板时调用 `loadBase()`（`panel-uno` 初始化分支）。

- [ ] **Step 2: 运行确认失败**

Run: `PYTHONUTF8=1 python -m unittest discover -s scripts/tests -p "test_web_base_switch.py" -v` → FAIL

- [ ] **Step 3: 实现**

在 `web/index.html` 的 `#panel-uno` 顶部（视频勾选前）加入：
```html
<div class="row" style="align-items:center;margin-bottom:8px">
  <span style="font-size:13px;color:#6b7280;min-width:60px">🦿 底座</span>
  <select id="baseSel" onchange="onBaseChange(this)" style="flex:1;height:36px">
    <option value="uno">Arduino UNO 底座（麦轮）</option>
    <option value="car">ESP-NOW 小车底座（两路电机 + 云台）</option>
  </select>
</div>
<div id="unoBaseHint" style="font-size:12.5px;color:#6b7280;margin:0 0 8px">ESP-NOW 小车：未连接</div>
```
JS：
- `let curBase = 'uno';`
- `function baseApplyUI()`：`curBase` 决定禁用/启用诊断按钮、`unoBaseHint` 文本（car：在线/离线 + 提示"特技/巡线不可用"；uno：隐藏/清空提示）。
- `function loadBase()`：`wsSend({action:'base_get'})` → `curBase = j.base || 'uno'; baseSel.value = curBase; baseApplyUI()`。
- `function onBaseChange(el)`：先 `unoStop()`，再 `wsSend({action:'base_set', base: el.value}).then(j => { if (!j.ok) throw ...; curBase = j.base; baseApplyUI(); }).catch(...重载 baseSel)`。
- `startUnoPolling()` 中调用 `loadBase()`。
- `renderUnoStatus(j)`：若 `j.base` 存在同步 `baseSel`/`curBase`；car 且 `j.online === false` 时 `unoBaseHint` 显示离线。
- 诊断按钮已有运行状态：`runUnoDiagnostic` 开头若 `curBase !== 'uno'` 直接返回并提示。

- [ ] **Step 4: 运行测试**

Run: `PYTHONUTF8=1 python -m unittest discover -s scripts/tests -p "test_web_*.py" -v` → PASS（含原有 web 测试回归）

- [ ] **Step 5: Commit**

```bash
git add main/boards/bread-compact-wifi-s3cam-airobot/web/index.html \
        scripts/tests/test_web_base_switch.py
git commit -m "feat: web 机器人控制页支持切换底座"
```

---

### Task 5: ESP8266 固件 `arduino/EspNowCar/EspNowCar.ino`

**Files:**
- Create: `main/boards/bread-compact-wifi-s3cam-airobot/arduino/EspNowCar/EspNowCar.ino`
- Test: `scripts/tests/test_espnow_car_firmware.py`（新建）

**Interfaces:**
- Consumes: 主控协议（`@beacon <ch>`、`@n<id>#<seq> do <cap> <action> [args]`、`@n<id> info …`、`@n<id> plain`、上行 `evt hb 1`）。
- Produces: 节点 5「小车底座」，能力 `drive` / `servo`，明文 ESP-NOW。

- [ ] **Step 1: 写失败测试** `scripts/tests/test_espnow_car_firmware.py`

对 `arduino/EspNowCar/EspNowCar.ino` 源码断言（文件不存在时 FAIL）：
- `#define NODE_ID 5`、设备名 `小车底座`；
- 无 `kLmk` / `esp_now_set_pmk` / `ESP_NOW_Peer`（纯明文，非 ESP32 类）；
- 含 `plain` 上行发送且 `info` 能力表含 `drive` 与 `servo` 两个能力；`info` 文本用 `snprintf` 且发送前检查长度 ≤200；
- 常量：`DRIVE_WATCHDOG_MS 1500`、`LOST_TIMEOUT_MS 3000`、`HB_PERIOD_MS 5000`、`EVENT_RESEND 3`、`RESEND_GAP_MS 150`；`HOP_STEP_MS 500`、`HOP_CHANNEL_MIN 1`、`HOP_CHANNEL_MAX 13`；
- 舵机默认回正角 `SERVO_HOME_DEG 82`；`servo` 动作包含 `set`、`home`、`home_set`；
- `drive` 动作包含 `forward`、`back`、`left`、`right`、`stop`、`speed`；`stop` 时调用停车函数；看门狗到期/失联调用停车函数（源码出现 `stopMotors()` 被 `driveTick` 与失联分支调用）；
- 收包按 len 补 `'\0'`（出现 `text[len] = '\0'`）；同 `seq` 去重（`last_seq` 比较，重复只重发回执）；
- 引脚常量：`PIN_IN1 5`、`PIN_IN2 4`、`PIN_IN3 14`、`PIN_IN4 12`、`PIN_ENA 13`、`PIN_ENB 15`、`PIN_SERVO 2`；
- 不含任何主控 `ESP_LOG` 要求（不适用，固件可用 `Serial` 日志）。

- [ ] **Step 2: 运行确认失败**

Run: `PYTHONUTF8=1 python -m unittest discover -s scripts/tests -p "test_espnow_car_firmware.py" -v` → FAIL（文件不存在）

- [ ] **Step 3: 安装 ESP8266 核心（若未安装；一次性）**

```bash
"/d/Program Files/Arduino CLI/arduino-cli.exe" config add board_manager.additional_urls https://arduino.esp8266.com/stable/package_esp8266com_index.json
"/d/Program Files/Arduino CLI/arduino-cli.exe" core update-index
"/d/Program Files/Arduino CLI/arduino-cli.exe" core install esp8266:esp8266
```
（若离线失败，记录报错并继续写固件，编译验证在具备环境时补做。）

- [ ] **Step 4: 实现固件**

`EspNowCar.ino` 结构（同 `EspNowNode.ino` 风格，中文注释）：
1. 头部宏/引脚常量（见测试）与 `NODE_ID 5`、`nodeName = "小车底座"`、`LOG_BAUD 115200`、`#define NODE_LOG 1`。
2. 状态：`cur_channel`、`locked`、`last_seen_ms`、`last_drive_ms`、`drive_dir`、`drive_speed`、`drive_end_ms`、`servo_angle`、`servo_home`、`last_seq`。
3. ESP-NOW（ESP8266 API）：`WiFi.mode(WIFI_STA)`、`WiFi.setAutoReconnect(false)`、`WiFi.disconnect(false, true)`、`WiFi.setSleep(false)`（若 core API 为 `WiFi.setSleepMode(WIFI_NONE_SLEEP)` 则用该 API，按编译结果调整）、`esp_now_init()`、`esp_now_set_self_role(ESP_NOW_ROLE_COMBO)`、广播 peer（`esp_now_add_peer(broadcast, ESP_NOW_ROLE_COMBO, WIFI_IF_STA, nullptr, 0)` 按其签名）、`esp_now_register_recv_cb`、`esp_now_register_send_cb`。
4. `hopTick()`：未锁定时每 500ms `wifi_set_channel` 1..13；收到 beacon 调用 `lockTo(ch)` 跟随信道并 `sendPlain()`+`sendInfo()`（限频，收到每条 beacon 触发 `info_due`）。`LOST_TIMEOUT_MS`（3000，失联即停车并 `locked=false`）。**注意**：与主控 spec 的 3000ms 失联停车一致；停车后仍可继续 hop 重锁。
5. 上行队列：6 槽 + 同键合并（`@n5 <kind> <name>` 形式键），临界区保护；`sendQueueTick()` 每条连发 3 次 150ms（在 `loop()` 非阻塞状态机发送）。广播发送（`esp_now_send(nullptr /*或广播 MAC*/, ...)`，按 core 签名）。
6. 下行回调：按 len 补 `'\0'`；校验 `@n5`；解析可选 `#seq`；解析 `do <cap> <action> [args]`；`seq` 与 `last_seq` 相同且内容相同 → 只重发上次 `ok` 回执；调用 `capDrive`/`capServo`；结果入队 `@n5#seq ok <cap> <结果>` 或 `@n5#seq err ...`。
7. `capDrive(action, args, out, len)`：
   - `stop` → `stopMotors()`、`drive_end_ms=0`、`ok`；
   - `speed <spd>` → 更新速度并重应用当前方向（若运动中）；
   - `forward|back|left|right <spd> [duration_ms]` → 钳位速度 70-255、duration 0-10000；设置方向/速度，`last_drive_ms=millis()`、`drive_end_ms = duration_ms>0 ? millis()+duration_ms : 0`；`applyMotors()`；`ok` 回执返回 `"<action> <spd>"`。
   - 未知动作 `false`。
8. `applyMotors()`：L298N 四输入 + PWM（`analogWriteRange(255)`、`analogWriteFreq(1000)`）：
   - forward：IN1=H, IN2=L, IN3=H, IN4=L，ENA=ENB=speed；
   - back：方向全反；
   - left：左轮反转（IN3=L,IN4=H）、右轮正转（IN1=H,IN2=L）；
   - right：左轮正转、右轮反转；
   - stop：IN1..IN4=L，ENA=ENB=0。
9. `capServo(action, args, out, len)`：`set <deg>`（0-180 钳位，`servo.write`）、`home`（写 `servo_home`）、`home_set <deg>`（设置 `servo_home` 并转过去）、`read`（返回当前角）；结果 `ok` 返回角度值。
10. `servoSetup()`：`servo.attach(PIN_SERVO, 500, 2500)`（50Hz 默认），启动写 `SERVO_HOME_DEG`。
11. `driveTick()`（loop 内）：若 `drive_dir != stop` 且（`last_drive_ms` 超过 `DRIVE_WATCHDOG_MS` 或 `drive_end_ms != 0 && millis() >= drive_end_ms`）→ `stopMotors()` 并清状态；若 `millis() - last_seen_ms > LOST_TIMEOUT_MS` → 停车；`hbTick()` 每 5s 入队 `evt hb 1`。
12. 能力表 `sendInfo()`：`@n5 info 小车底座 drive(两路电机):forward(speed),back(speed),left(speed),right(speed),stop(),speed(0-255),read();servo(头部云台):set(0-180),home(),home_set(0-180),read()`（总长须 ≤200，超长则缩短中文描述，但能力与动作名不变）。
13. `sendPlain()`：`@n5 plain`（收到 beacon 时与 info 一起重报）。
14. 串口中文日志：`[启动]`/`[信道]`/`[收到]`/`[发送]`/`[驱动]`/`[舵机]`，限频。

- [ ] **Step 5: 编译验证**

Run:
```bash
"/d/Program Files/Arduino CLI/arduino-cli.exe" compile --fqbn esp8266:esp8266:nodemcuv2 \
  main/boards/bread-compact-wifi-s3cam-airobot/arduino/EspNowCar
```
Expected: `Sketch uses … bytes` 成功（无 error）。

- [ ] **Step 6: 运行测试并通过**

Run: `PYTHONUTF8=1 python -m unittest discover -s scripts/tests -p "test_espnow_car_firmware.py" -v` → PASS

- [ ] **Step 7: Commit**

```bash
git add main/boards/bread-compact-wifi-s3cam-airobot/arduino/EspNowCar/EspNowCar.ino \
        scripts/tests/test_espnow_car_firmware.py
git commit -m "feat: 新增 ESP8266 ESP-NOW 小车底座固件"
```

---

### Task 6: 文档与最终验证

**Files:**
- Create: `main/boards/bread-compact-wifi-s3cam-airobot/arduino/EspNowCar/README.md`
- Create: `main/boards/bread-compact-wifi-s3cam-airobot/arduino/EspNowCar/wiring-car.svg`
- Modify: `main/boards/bread-compact-wifi-s3cam-airobot/docs/06-espnow-and-network.md`
- Modify: `main/boards/bread-compact-wifi-s3cam-airobot/README.md`
- Modify: `main/boards/bread-compact-wifi-s3cam-airobot/arduino/EspNowNode/README.md`
- Modify: `docs/superpowers/specs/2026-12-19-espnow-car-base-design.md`（若有实现偏差则同步）

**Interfaces:**
- Consumes: Task 1~5 的全部实现。
- Produces: 完整用户文档与验证记录。

- [ ] **Step 1: 写文档**

- `EspNowCar/README.md`：硬件清单（NodeMCU + L298N + 舵机 + 电池）、引脚/供电表（含 D4 上拉 10kΩ 原因、L298N 3.3V 逻辑、共地）、能力表与协议（`@n5 plain`/`info`/`do`/`ok#seq`/`evt hb`）、看门狗/失联停车说明、编译烧录命令（`esp8266:esp8266:nodemcuv2`）、串口日志行、排错表、真机验证步骤。
- `wiring-car.svg`：NodeMCU D1/D2/D5/D6/D7/D8/D4/GND/VIN → L298N IN1~4/ENA/ENB/电源与 GND、舵机信号/5V/GND、电池与共地示意（含 D4 10k 上拉）。
- `docs/06-espnow-and-network.md`：补充「ESP-8266 明文节点」小节（`@n5 plain` 约定、明文限制、能力表）与「底座切换」小节（web 选择、AI `self.uno.*` 路由、未启用拦截、切换停车）。
- 板级 `README.md`：Arduino 侧文档表加 `arduino/EspNowCar/README.md`；常见问题加「底座切换/小车控制」一行。
- `EspNowNode/README.md`：协议表补充 `@n plain` 报文（说明 ESP32 加密节点不用发它，仅 ESP8266 明文节点需要）。

- [ ] **Step 2: 全量测试与构建验证**

Run:
```bash
PYTHONUTF8=1 python -m unittest discover -s scripts/tests -v
python scripts/build.py bread-compact-wifi-s3cam-airobot --name bread-compact-wifi-s3cam-airobot 2>&1 | tail -30
```
Expected: 所有 Python 测试 PASS；固件构建成功；记录 `idf.py size` 的 DRAM/.bss 前后差值（与本任务前的构建对比，写入提交说明；如本机没有基线则记录当前值并注明）。

- [ ] **Step 3: ESP8266 编译复验**

Run:
```bash
"/d/Program Files/Arduino CLI/arduino-cli.exe" compile --fqbn esp8266:esp8266:nodemcuv2 \
  main/boards/bread-compact-wifi-s3cam-airobot/arduino/EspNowCar
```
Expected: 编译成功。

- [ ] **Step 4: Commit**

```bash
git add main/boards/bread-compact-wifi-s3cam-airobot/arduino/EspNowCar \
        main/boards/bread-compact-wifi-s3cam-airobot/docs/06-espnow-and-network.md \
        main/boards/bread-compact-wifi-s3cam-airobot/README.md \
        main/boards/bread-compact-wifi-s3cam-airobot/arduino/EspNowNode/README.md \
        docs/superpowers/specs/2026-12-19-espnow-car-base-design.md
git commit -m "docs: 补充 ESP-NOW 小车底座与底座切换文档"
```

## 硬件验证清单（烧录后人工，不能自动化）

1. 小车节点上线：主控 `self.home.devices` 出现节点 5「小车底座」，`online:true`；
2. web 机器人控制页切到「ESP-NOW 小车」：摇杆前进/后退/左转/右转、速度、停止、舵机滑块/回正/回正设置、诊断按钮禁用；
3. 切换回 UNO：UNO 遥控/舵机/回正/诊断回归正常，切走瞬间小车停止；
4. AI：`self.uno.action` 1/2/3/4 与 `self.uno.speed`、`self.uno.servo` 在 car 模式生效；`self.uno.teji`/`line_follow` 与 `self.home.control` 未启用提示符合预期；
5. 松手/断连：web 心跳停 1.5s 内停车；拔主控电或远离 3s 内停车；上电默认不动；
6. 主控重启、路由器换信道后小车自动重锁并重报 `plain`+`info`；
7. 记录真机 `heap_caps_get_free_size(MALLOC_CAP_INTERNAL)` 改动前后差值，补入提交说明/文档。
