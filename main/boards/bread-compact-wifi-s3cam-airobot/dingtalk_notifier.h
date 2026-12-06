#pragma once

#include <cstdint>
#include <mutex>
#include <string>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

// 钉钉自定义机器人（Webhook）报警推送。
//
// 设计要点（详见 docs/superpowers/specs/2026-11-27-dingtalk-alert-design.md）：
//   - 只负责"把已经拼好的 markdown 消息发出去"：业务文案在 NotifyEvent/NotifyAlarm 里按
//     节点名 + 事件名拼好再入队，发送任务不碰业务语义。
//   - Notify* 只做 xQueueSend(..., 0)，**绝不阻塞**主任务/音频任务；队列满即丢弃并计数。
//   - 任务**按需创建**：平时不占栈；只有真的要发消息时才建发送任务，空闲 30 秒后自毁。
//   - 任务栈（8KB）与消息队列均分配在 **PSRAM**（xTaskCreateWithCaps / xQueueCreateWithCaps）：
//     本板内部 SRAM 空载只剩 20~25KB，旁路功能不得占用内部 RAM（AGENTS.md 底线）。
//   - 发送失败后固定退避（5s），避免连续 TLS 握手与主链路抢 socket/内存。
//   - 失败不写 ESP_LOG（本板 UART0 与 Arduino 下位机共用，见 AGENTS.md），错误通过
//     ConfigJson() 的 last_error 回给网页显示。
//   - 配置与事件目录存 NVS（命名空间 dingtalk），断电重启保留。
class DingTalkNotifier {
public:
    // 默认关键词（非敏感，可改）；Webhook 地址不在代码里内置任何默认值——
    // 必须由用户在网页里填写后手动开启总开关，避免 token 随固件分发。
    static constexpr const char* kDefaultKeyword = "监控报警";

    // 默认消息模板（正文）。可用占位符：
    //   {keyword} 钉钉关键词（防 310000 拒收，固件另外还强制把它拼进 title）
    //   {label}   事件中文名（如“疑似燃气泄漏”/“疑似燃气泄漏已恢复”）
    //   {value}   该节点该事件最近一次上报的数值（没有则为 -）
    //   {where}   节点名（如“4号 厨房”）
    //   {time}    本地时间（未对时则为 -）
    //   {ip}      设备 IP
    //   {count}   本次上电以来该事件累计触发次数
    // 未知占位符原样保留（不报错，方便用户写 { 注释 } 之类）。
    static constexpr const char* kDefaultTemplate =
        "### {keyword} · {label}\n\n- 位置：{where}\n- 时间：{time}\n- 设备：{ip}\n\n"
        "请及时确认现场情况。";
    static constexpr int kMaxTemplateLen = 256;   // NVS 值上限远大于此，限制只为页面体验

    static constexpr int kMaxEvents = 12;    // 事件目录/节流表槽位（够本板 4 个节点用了）
    static constexpr int kEventLen = 24;     // 单个事件名长度（UTF-8，中文约 7 字）
    static constexpr int kQueueDepth = 3;    // 待发消息队列深度（≈1.5KB，报警突发 3 条够用）

    DingTalkNotifier() = default;
    ~DingTalkNotifier();
    DingTalkNotifier(const DingTalkNotifier&) = delete;
    DingTalkNotifier& operator=(const DingTalkNotifier&) = delete;

    // 读 NVS + 建队列与发送任务；幂等。返回 false 表示任务创建失败（内存不足），
    // 此时所有 Notify* 都是安全的空操作。
    bool Begin();

    // ---- 业务入口（均非阻塞）----
    // 记入"见过的事件"目录（供网页列出可勾选项），不影响推送判断
    void RecordEvent(const char* event);
    // 节点报警：node_name 如 "2号 厨房"，event 如 "smoke"（解除事件为 "clear_smoke"）
    // value 可选：该事件当前的数值（如浓度 "87"），填进模板的 {value}
    void NotifyEvent(const char* node_name, const char* event, const char* value = nullptr);
    // AI 闹钟到点：label 为提醒内容（如 "喝水"）
    void NotifyAlarm(const char* label);

    // ---- 网页接口（JSON 字符串，风格对齐 /alarm 等 REST 接口）----
    std::string ConfigJson() const;
    // 返回 {"ok":true} 或 {"ok":false,"error":...}
    std::string SaveFromJson(const std::string& json);
    // 同步发一条测试消息（httpd 任务里执行，TLS 握手约 1~2 秒）
    std::string SendTest();

private:
    struct Config {
        std::string url;
        std::string keyword;
        bool enabled = false;     // 总开关（默认关：先在网页填好 Webhook 再开）
        bool alarm = true;        // 是否推送 AI 闹钟
        int gap_s = 30;           // 同一事件最短发送间隔
        bool events_all = true;   // NVS 里没有 ev 键 => 全推（含以后新增的事件）
        std::string events_csv;   // 勾选的事件名 CSV（events_all=false 时生效）
        std::string tpl;          // 消息模板；空 = 用 kDefaultTemplate
    };

    struct Pending {
        bool is_alarm = false;
        char throttle_key[kEventLen] = {0};  // 事件名（节流键）；闹钟用 "alarm"
        char title[80] = {0};                // markdown title（含关键词）
        // 正文：模板上限 256 字节 + 占位符替换后的膨胀（值、时间、IP），留足余量避免被截断。
        // 队列、消息都在 PSRAM，加上这 128 字节不占内部 RAM。
        char text[384] = {0};                // markdown 正文（含关键词）
    };

    struct Stamp {
        char key[kEventLen] = {0};
        int64_t ms = 0;
    };

    bool EnsureTask();                // 按需创建发送任务（已有则直接返回 true）
    void LoadConfigLocked();          // 需持有 mtx_
    static void SaveConfigToNvs(const Config& cfg);
    void LoadSeenLocked();            // 需持有 mtx_
    void FlushSeenIfDirty();          // 在发送任务里落盘事件目录（不阻塞主任务）
    Config Snapshot() const;
    static bool EventEnabled(const Config& cfg, const char* event);
    bool ThrottlePass(const char* key, int gap_s);
    static void TaskEntry(void* arg);
    void TaskLoop();
    static bool PostMarkdown(const std::string& url, const std::string& title,
                             const std::string& text, std::string* error);
    void MarkResult(bool ok, const std::string& message);
    static const char* EventLabel(const char* event);
    // 占位符替换（未知占位符原样保留）
    static std::string RenderTemplate(const std::string& tpl, const char* keyword,
                                      const char* label, const char* value, const char* where,
                                      const char* time, const char* ip, int count);
    // 事件累计次数自增（{count} 用）；需持有 mtx_
    int BumpCountLocked(const char* event);

    mutable std::mutex mtx_;
    Config cfg_;
    // 本次上电以来各事件的触发次数（{count} 用）。键长 16 字节足够（最长事件名 clear_smoke=11）：
    // 本板内部 SRAM 只剩 20~25KB，这类旁路数据只占 204 字节，不能按 kEventLen 浪费。
    static constexpr int kCountKeyLen = 16;
    char count_keys_[kMaxEvents][kCountKeyLen] = {};
    uint8_t count_vals_[kMaxEvents] = {};
    int count_count_ = 0;
    char seen_[kMaxEvents][kEventLen] = {};
    int seen_count_ = 0;
    bool seen_dirty_ = false;
    std::string last_error_;      // 最近一次失败原因（成功时清空）
    int64_t last_ok_ms_ = 0;      // 最近一次成功时刻（单调毫秒）
    bool started_ = false;
    QueueHandle_t queue_ = nullptr;
    TaskHandle_t task_ = nullptr;
    Stamp stamps_[kMaxEvents] = {};  // 仅发送任务访问，无需加锁
    int stamp_pos_ = 0;
};
