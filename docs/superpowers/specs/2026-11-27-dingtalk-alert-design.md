# 钉钉报警推送设计（bread-compact-wifi-s3cam-airobot）

日期：2026-11-27

## 目标

居家节点（ESP-NOW）上报的报警类事件、以及 AI 闹钟到点，通过**钉钉自定义机器人 Webhook**
（`https://oapi.dingtalk.com/robot/send?access_token=...`）推送到手机。

Web 页面（`http://<设备IP>/`）可配置：

- 启用/关闭总开关
- Webhook 地址（留空，必须由用户填写；代码里不内置 token）
- 启用开关（默认关，配好地址再手动打开）
- 关键词（钉钉安全设置里的自定义关键词，默认 `监控报警`）
- 推哪些事件（按事件名勾选，事件列表由设备动态收集）
- 是否推送 AI 闹钟到点
- 同一事件最短发送间隔（节流，防 `motion` 刷屏）
- 「发送测试消息」按钮，直接显示钉钉返回的 `errcode/errmsg`

## 非目标

- 不做钉钉加签（`sign`/`timestamp`）模式：默认用「自定义关键词」安全设置。
- 不做云端中转、不做离线补发（关机期间的事件不补推）。
- 不动节点固件（`arduino/EspNowNode`），事件名仍由节点自描述。
- 事件名到中文只做一张**固定小映射表**（常用 8 项，零动态分配），未收录的事件名原样显示。

## 触发点（板级，均在主任务上下文）

| 来源 | 位置 | 行为 |
|---|---|---|
| 节点播报请求 `@nN say <名字>` | `OnHomeEvent()`（kind == "say"） | 记录事件到事件目录；若开关开且该事件被勾选 → 入队推送 |
| AI 闹钟到点 | `alarm_manager_->SetTriggerCallback(...)` | 若开关开且「闹钟推送」勾选 → 入队推送 |

`evt`（纯状态上报，如 `dist`/`hb`）**不推送**：高频、无报警语义。

## 组件：`DingTalkNotifier`（新文件 `dingtalk_notifier.h/.cc`）

板级目录下新增，板级 CMake 自动 glob 收编。

```cpp
class DingTalkNotifier {
public:
    DingTalkNotifier();
    ~DingTalkNotifier();

    bool Begin();                    // 读 NVS、建队列与发送任务（幂等）；无 WiFi 也可先调用

    // 事件推送（不阻塞：只入队，队列满则丢弃并计数）
    void NotifyEvent(const char* node_name, const char* event);
    // 闹钟推送（同上）
    void NotifyAlarm(const char* label);
    // 记入事件目录（不做推送判断），供 Web 列出可勾选项
    void RecordEvent(const char* event);

    // Web 接口（http_upload_server 通过回调注入，风格对齐 AlarmWebApi）
    std::string ConfigJson();                       // 当前配置 + 事件列表 + 上次错误
    std::string SaveFromJson(const cJSON* root);    // 保存配置
    std::string SendTest();                         // 同步发测试消息，返回钉钉结果
    static constexpr const char* kDefaultKeyword = "监控报警";  // 仅关键词有默认值
};
```

发送任务：**按需创建**（真有一条消息要发时才建，空闲 30 秒自毁），栈 8192，优先级 3，阻塞在队列上；`esp_http_client` 同步 POST（HTTPS，
`crt_bundle_attach = esp_crt_bundle_attach`）。任何失败**不写 ESP_LOG**（本板 UART0 与下位机共用），
结果通过 `ConfigJson()` 的 `last_error` 字段回给页面。

## 配置存储（NVS，命名空间 `dingtalk`）

| key | 类型 | 默认 | 说明 |
|---|---|---|---|
| `url` | string | 空（未配置） | 只能由网页填写，代码/固件不内置任何 token |
| `kw` | string | `监控报警` | 关键词，插在每条消息首行 |
| `en` | bool | false | 总开关（地址为空时强制关） |
| `gap` | int | 30 | 同一事件最短发送间隔（秒） |
| `alarm` | bool | true | 是否推送 AI 闹钟 |
| `ev` | string | 不存在 | 勾选的事件名 CSV；**键不存在 = 全推**（含未见过的新事件）；用户保存空勾选时存哨兵 `-`，表示一个都不推 |
| `seen` | string | 空 | 见过的事件名 CSV（目录，最多 12 个），重启后仍可列 |

## 事件目录（动态，数据驱动）

`RecordEvent()` 维护内存去重表（上限 12 个，固定 `char[12][24]`，不做堆分配），
新事件首次出现时写 NVS `seen`。页面 GET 拿到后渲染勾选框：

- `ev` 键不存在 → 全部勾选（新事件也推）
- 否则按 CSV 中是否包含决定勾选状态

## REST 接口（`http_upload_server.cc`）

新增 `/notify`，不依赖 TF 卡（与 `/alarm` 不同，后者依赖存储）：

- `GET /notify` →
  ```json
  {"enabled":true,"url":"...","keyword":"监控报警","gap":30,"alarm":true,
   "events":[{"name":"motion","on":true},{"name":"smoke","on":false}],
   "last_error":"","last_ok_ms":0}
  ```
- `POST /notify`
  - `{"action":"save","url":"...","keyword":"...","enabled":true,"gap":30,"alarm":true,"events":["motion","hot"]}`
  - `{"action":"test"}` → `{"ok":true,"errcode":0,"errmsg":"ok"}`
  - `{"action":"save"}` 校验：`enabled=true` 但 `url` 为空 → 拒绝保存（页面也会先拦）

同时登记 `OPTIONS /notify`（CORS）。`httpd_config.max_uri_handlers` 24 → 28。

URL 校验：必须 `http://` 或 `https://` 开头且长度 < 256，否则返回错误文本，不写入 NVS。

## 钉钉消息格式

`msgtype = "markdown"`（钉钉手机端分层更清楚），`title` 与 `text` 里**必须包含关键词**
（否则钉钉返回 310000 错误）；关键词取配置项，用户改词后文案自动跟着变。

事件推送（示例为 `smoke`）：

```
### 监控报警 · 疑似燃气泄漏
- 位置：2号 厨房
- 时间：11-27 14:03:05
- 设备：192.168.1.50

请及时确认现场情况。
```

闹钟：

```
### 监控报警 · AI 闹钟
- 提醒：喝水
- 时间：11-27 14:03:05
```

事件名 → 中文映射（固定表，未收录原样显示事件名）：

| 事件名 | 文案 |
|---|---|
| `smoke` / `gas` | 疑似燃气泄漏 |
| `fire` | 检测到明火 |
| `motion` | 检测到有人活动 |
| `hot` | 温度过高 |
| `beam` | 检测到障碍物 |
| `door` | 门被打开 |
| `water` | 检测到漏水 |

时间在设备未对时（未同步 SNTP / OTA）时省略该行；设备 IP 从 `esp_netif` 取，取不到则用 `-`。

## 任务/内存约束

- 入队元素固定长度（`struct {bool is_alarm; char key[24]; char title[80]; char text[256];}`），
  队列深度 3 → 约 1.1 KB（常驻）；发送任务 8KB 栈只在真有消息时临时存在。
- TLS 会话结构走 PSRAM（本板 `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y`），不抢内部 SRAM；
  HTTP 收发缓冲各 512 B。
- `NotifyEvent/NotifyAlarm` 只做 `xQueueSend(..., 0)`，绝不阻塞主任务或音频任务。
- 节流表固定数组（12 项 × 事件名 + 上次发送 ms），无动态分配。
- 测试消息同步走 httpd 任务（点按钮时才会发生，TLS 握手约 1~2 s）：httpd 栈保持原值
  8192（与官方 `esp_http_client` 示例一致），不为它额外加栈。

## 依赖变更

`main/CMakeLists.txt`：`PRIV_REQUIRES` 增加 `esp_http_client`（IDF 内置组件）。
证书校验复用 `CONFIG_MBEDTLS_CERTIFICATE_BUNDLE`（默认开启，`sdkconfig.defaults` 已启用交叉签名校验）。

## Web 页面

新增 tab「📢 告警推送」（`.tabs` 已支持窄屏横向滑动），内容：

- 总开关（checkbox）
- Webhook 地址（input，留空；必须先填地址才能开启）
- 关键词 input
- 节流间隔 input（秒）
- 「推送 AI 闹钟到点」checkbox
- 事件勾选列表（由 GET 动态渲染，无事件时显示「设备还没收到过节点报警事件」）
- 「保存」「发送测试消息」按钮 + 结果/错误提示区
- 底部小字：提示 webhook 里的 `access_token` 等同于密码，别把页面截图外发

## 验证

1. 宿主侧：`python3 -m unittest discover -s scripts/tests -v`（不受影响，回归）
2. 编译：`python3 scripts/build.py bread-compact-wifi-s3cam-airobot --name bread-compact-wifi-s3cam-airobot`
3. 真机：
   - 页面保存/刷新配置回显正确，断电重启后配置仍在
   - 「发送测试消息」手机钉钉收到（关键词命中）
   - 节点触发 `smoke`/`motion` 收到推送；未勾选的事件不推
   - 关掉总开关后不再推送
   - 节流生效（30 秒内同事件只推一条）
   - AI 闹钟到点推送一条
