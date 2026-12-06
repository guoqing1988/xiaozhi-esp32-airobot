#include "dingtalk_notifier.h"

#include <cJSON.h>
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_netif.h>
#include <esp_timer.h>
#include <freertos/idf_additions.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <time.h>

#include "application.h"

#include "settings.h"

// 本文件刻意不使用 ESP_LOG：本板 UART0 与 Arduino 下位机共用（见 AGENTS.md），
// 且日志会拖慢/打断控制指令。失败原因一律通过 ConfigJson() 的 last_error 回给网页。

namespace {

// 失败退避（毫秒）：钉钉是旁路，连续失败时不要反复新建 TLS 连接与主链路抢资源。
constexpr int kFailBackoffMs = 5000;

constexpr int64_t NowMs() {
    return esp_timer_get_time() / 1000;
}

// 定长拷贝（等价 strlcpy，避免依赖 newlib 是否导出）
void CopyStr(char* dst, const char* src, size_t n) {
    if (dst == nullptr || n == 0) {
        return;
    }
    size_t i = 0;
    if (src != nullptr) {
        for (; i + 1 < n && src[i] != '\0'; ++i) {
            dst[i] = src[i];
        }
    }
    dst[i] = '\0';
}

// 设备本地时间；未对时（1970）返回 false，调用方据此省略时间行
bool FormatLocalTime(char* out, size_t n) {
    time_t now = time(nullptr);
    struct tm t = {};
    localtime_r(&now, &t);
    if (t.tm_year + 1900 < 2024) {
        return false;
    }
    snprintf(out, n, "%02d-%02d %02d:%02d:%02d", t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min,
             t.tm_sec);
    return true;
}

std::string LocalIp() {
    esp_netif_t* netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (netif == nullptr) {
        return "";
    }
    esp_netif_ip_info_t ip = {};
    if (esp_netif_get_ip_info(netif, &ip) != ESP_OK || ip.ip.addr == 0) {
        return "";
    }
    char buf[16];
    snprintf(buf, sizeof(buf), "%d.%d.%d.%d", (int)((ip.ip.addr >> 0) & 0xff),
             (int)((ip.ip.addr >> 8) & 0xff), (int)((ip.ip.addr >> 16) & 0xff),
             (int)((ip.ip.addr >> 24) & 0xff));
    return buf;
}

std::string ErrorJson(const std::string& message) {
    cJSON* root = cJSON_CreateObject();
    if (root == nullptr) {
        return "{\"ok\":false,\"error\":\"内存不足\"}";
    }
    cJSON_AddBoolToObject(root, "ok", false);
    cJSON_AddStringToObject(root, "error", message.c_str());
    char* out = cJSON_PrintUnformatted(root);
    std::string result = (out != nullptr) ? out : "{\"ok\":false}";
    if (out != nullptr) {
        free(out);
    }
    cJSON_Delete(root);
    return result;
}

// 事件名 -> 中文文案（固定表；未收录的事件名原样显示）
struct EventLabelEntry {
    const char* name;
    const char* text;
};
const EventLabelEntry kEventLabels[] = {
    {"smoke", "疑似燃气泄漏"}, {"gas", "疑似燃气泄漏"}, {"fire", "检测到明火"},
    {"flame", "检测到明火"},
    {"motion", "检测到有门口人活动"}, {"hot", "温度过高"},   {"beam", "检测到有门口人活动"},
    {"door", "门被打开"},        {"water", "检测到漏水"},
};

// 把模板里的占位符换掉（未知占位符原样保留）
void ReplaceAll(std::string& s, const char* key, const std::string& value) {
    const size_t key_len = strlen(key);
    size_t pos = 0;
    while ((pos = s.find(key, pos)) != std::string::npos) {
        s.replace(pos, key_len, value);
        pos += value.size();   // 跳过刚插入的内容，避免值里又带占位符时无限循环
    }
}

}  // namespace

DingTalkNotifier::~DingTalkNotifier() {
    // Board 对象生命周期到进程结束，正常不会析构。真走到这里时先投停止哨兵让任务自己退出
    // （避免在 TLS 调用中途被强删导致堆泄漏）；超时再强删，最后释放队列。
    if (queue_ != nullptr) {
        Pending stop;
        xQueueSend(queue_, &stop, 0);
    }
    if (task_ != nullptr) {
        vTaskDelay(pdMS_TO_TICKS(200));
        if (task_ != nullptr) {
            vTaskDeleteWithCaps(task_);  // 与 xTaskCreateWithCaps 配对（释 PSRAM 栈）
            task_ = nullptr;
        }
    }
    if (queue_ != nullptr) {
        vQueueDeleteWithCaps(queue_);  // 与 xQueueCreateWithCaps 配对
        queue_ = nullptr;
    }
}

bool DingTalkNotifier::Begin() {
    if (started_) {
        return true;
    }
    if (queue_ == nullptr) {
        // 队列放 PSRAM：本板内部 SRAM 只剩 20~25KB，旁路功能不得占用 1.1KB（AGENTS.md 底线）。
        queue_ = xQueueCreateWithCaps(kQueueDepth, sizeof(Pending),
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (queue_ == nullptr) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mtx_);
        LoadConfigLocked();
        LoadSeenLocked();
    }
    // 这里刻意不建任务：本板内部 SRAM 只剩 20~25KB，8KB 常驻栈太贵。
    // 真正要发消息时由 EnsureTask() 按需创建（见 NotifyEvent/NotifyAlarm）。
    started_ = true;
    return true;
}

bool DingTalkNotifier::EnsureTask() {
    std::lock_guard<std::mutex> lock(mtx_);
    if (task_ != nullptr) {
        return true;
    }
    if (queue_ == nullptr) {
        return false;
    }
    // 栈 8192：esp_http_client 的 TLS 握手在本任务里跑，8192 是官方示例的推荐下限。
    // 栈放 **PSRAM**（xTaskCreateWithCaps）：旁路功能绝不能吃内部 RAM（AGENTS.md 底线）；
    // TLS 的大头（mbedtls 会话结构）也走 PSRAM：CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y。
    if (xTaskCreateWithCaps(&DingTalkNotifier::TaskEntry, "dingtalk", 8192, this, 3, &task_,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        task_ = nullptr;
        return false;
    }
    return true;
}

void DingTalkNotifier::TaskEntry(void* arg) {
    static_cast<DingTalkNotifier*>(arg)->TaskLoop();
    // 与 xTaskCreateWithCaps 配对：释放 PSRAM 栈
    vTaskDeleteWithCaps(nullptr);
}

void DingTalkNotifier::TaskLoop() {
    int idle_ticks = 0;
    for (;;) {
        Pending msg;
        if (xQueueReceive(queue_, &msg, pdMS_TO_TICKS(1000)) != pdTRUE) {
            FlushSeenIfDirty();  // 用 1 秒超时空档把事件目录落盘，避免占主任务
            // 连续空闲 30 秒且队列真为空 → 自毁，把 8KB 栈还给系统（下次有消息再按需建）。
            // 必须确认队列为空：否则刚好在“超时返回”与“退出”之间入队的消息会没人处理。
            if (++idle_ticks >= 30 && uxQueueMessagesWaiting(queue_) == 0) {
                break;
            }
            continue;
        }
        idle_ticks = 0;
        // 停止哨兵：析构时用全零元素唤醒（正常生命周期不会走到）
        if (msg.throttle_key[0] == '\0' && msg.title[0] == '\0') {
            break;
        }
        Config cfg = Snapshot();
        if (!cfg.enabled) {
            continue;
        }
        if (msg.is_alarm) {
            if (!cfg.alarm) {
                continue;
            }
        } else if (!EventEnabled(cfg, msg.throttle_key)) {
            continue;
        }
        if (!msg.is_alarm && !ThrottlePass(msg.throttle_key, cfg.gap_s)) {
            continue;
        }
        std::string error;
        bool ok = PostMarkdown(cfg.url, msg.title, msg.text, &error);
        MarkResult(ok, error);
        FlushSeenIfDirty();
        // 失败退避：TLS 失败通常意味着网络/服务器不可达，立刻发下一条只会白占连接和内存。
        // 钉钉是旁路，宁可晚发，也不与主链路争抢（AGENTS.md 底线）。
        if (!ok) {
            vTaskDelay(pdMS_TO_TICKS(kFailBackoffMs));
        }
    }
    {
        // 退出前清掉句柄（在锁内）：EnsureTask 看到 nullptr 才会为下一条消息新建任务
        std::lock_guard<std::mutex> lock(mtx_);
        task_ = nullptr;
    }
}

void DingTalkNotifier::RecordEvent(const char* event) {
    if (event == nullptr || event[0] == '\0') {
        return;
    }
    std::lock_guard<std::mutex> lock(mtx_);
    for (int i = 0; i < seen_count_; ++i) {
        if (strcmp(seen_[i], event) == 0) {
            return;
        }
    }
    if (seen_count_ >= kMaxEvents) {
        return;
    }
    CopyStr(seen_[seen_count_], event, kEventLen);
    ++seen_count_;
    seen_dirty_ = true;  // 由发送任务在空档落盘（NVS 写会短暂阻塞，不放在主任务里）
}

void DingTalkNotifier::NotifyEvent(const char* node_name, const char* event, const char* value) {
    if (!started_ || queue_ == nullptr || event == nullptr || event[0] == '\0') {
        return;
    }
    Config cfg = Snapshot();
    if (!cfg.enabled || !EventEnabled(cfg, event)) {
        return;
    }
    const char* label = EventLabel(event);
    const char* where = (node_name != nullptr && node_name[0] != '\0') ? node_name : "未知节点";
    const char* val = (value != nullptr && value[0] != '\0') ? value : "-";

    Pending msg;
    msg.is_alarm = false;
    CopyStr(msg.throttle_key, event, sizeof(msg.throttle_key));

    // title（通知栏文字）固定拼入关键词：钉钉自定义机器人开启“自定义关键词”后，
    // 消息里不含关键词会被直接拒收（errcode 310000）。用户改模板时很可能把
    // {keyword} 删掉，所以正文不依赖它，title 这一层是硬保障。
    std::string title = cfg.keyword + " · " + label;
    CopyStr(msg.title, title.c_str(), sizeof(msg.title));

    char time_buf[32];
    bool has_time = FormatLocalTime(time_buf, sizeof(time_buf));
    std::string ip = LocalIp();
    const char* tpl = cfg.tpl.empty() ? kDefaultTemplate : cfg.tpl.c_str();
    int count = 0;
    {
        std::lock_guard<std::mutex> lock(mtx_);   // 计数表由多个上报方共享
        count = BumpCountLocked(event);
    }
    std::string text = RenderTemplate(tpl, cfg.keyword.c_str(), label, val, where,
                                      has_time ? time_buf : "-", ip.empty() ? "-" : ip.c_str(),
                                      count);
    CopyStr(msg.text, text.c_str(), sizeof(msg.text));

    if (xQueueSend(queue_, &msg, 0) != pdTRUE) {  // 队列满即丢弃：宁可少一条，也不阻塞主任务
        return;
    }
    if (!EnsureTask()) {
        MarkResult(false, "内存不足，无法启动钉钉发送任务");
    }
}

void DingTalkNotifier::NotifyAlarm(const char* label) {
    if (!started_ || queue_ == nullptr) {
        return;
    }
    Config cfg = Snapshot();
    if (!cfg.enabled || !cfg.alarm) {
        return;
    }
    const char* what = (label != nullptr && label[0] != '\0') ? label : "时间到了";

    Pending msg;
    msg.is_alarm = true;
    CopyStr(msg.throttle_key, "alarm", sizeof(msg.throttle_key));

    std::string title = cfg.keyword + " · AI 闹钟";
    CopyStr(msg.title, title.c_str(), sizeof(msg.title));

    std::string text = "### " + cfg.keyword + " · AI 闹钟\n";
    text += std::string("- 提醒：") + what + "\n";
    char time_buf[32];
    if (FormatLocalTime(time_buf, sizeof(time_buf))) {
        text += std::string("- 时间：") + time_buf + "\n";
    }
    CopyStr(msg.text, text.c_str(), sizeof(msg.text));

    if (xQueueSend(queue_, &msg, 0) != pdTRUE) {
        return;
    }
    if (!EnsureTask()) {
        MarkResult(false, "内存不足，无法启动钉钉发送任务");
    }
}

const char* DingTalkNotifier::EventLabel(const char* event) {
    if (event == nullptr) {
        return "未知事件";
    }
    // 解除事件名统一是 clear_<原事件>（如 clear_smoke）：“已恢复”的中文名由原事件派生，
    // 新增传感器时只改 kEventLabels 一处，不必再维护一套“解除文案”映射。
    if (strncmp(event, "clear_", 6) == 0) {
        static char cleared[48];
        char base[32];
        // 先拷出来：递归调用会用同一个静态缓冲，直接 snprintf 会被自己覆盖
        CopyStr(base, EventLabel(event + 6), sizeof(base));
        snprintf(cleared, sizeof(cleared), "%s已恢复", base);
        return cleared;
    }
    for (const auto& entry : kEventLabels) {
        if (strcmp(entry.name, event) == 0) {
            return entry.text;
        }
    }
    return event;  // 未收录：原样显示事件名（数据驱动，新事件也能看懂是哪条）
}

std::string DingTalkNotifier::RenderTemplate(const std::string& tpl, const char* keyword,
                                             const char* label, const char* value,
                                             const char* where, const char* time, const char* ip,
                                             int count) {
    std::string out = tpl;
    char count_buf[8];
    snprintf(count_buf, sizeof(count_buf), "%d", count);
    ReplaceAll(out, "{keyword}", keyword != nullptr ? keyword : "");
    ReplaceAll(out, "{label}", label != nullptr ? label : "");
    ReplaceAll(out, "{value}", value != nullptr ? value : "-");
    ReplaceAll(out, "{where}", where != nullptr ? where : "-");
    ReplaceAll(out, "{time}", time != nullptr ? time : "-");
    ReplaceAll(out, "{ip}", ip != nullptr ? ip : "-");
    ReplaceAll(out, "{count}", count_buf);
    return out;
}

int DingTalkNotifier::BumpCountLocked(const char* event) {
    for (int i = 0; i < count_count_; ++i) {
        if (strcmp(count_keys_[i], event) == 0) {
            return ++count_vals_[i];
        }
    }
    if (count_count_ >= kMaxEvents) {
        // 表满：不再新增（事件种类本来就少，满了也不影响推送）
        return 1;
    }
    CopyStr(count_keys_[count_count_], event, kCountKeyLen);
    count_vals_[count_count_] = 1;
    ++count_count_;
    return 1;
}

DingTalkNotifier::Config DingTalkNotifier::Snapshot() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return cfg_;
}

bool DingTalkNotifier::EventEnabled(const Config& cfg, const char* event) {
    if (cfg.events_all) {
        return true;
    }
    if (cfg.events_csv.empty() || event == nullptr) {
        return false;
    }
    // 两端补逗号做整词匹配，避免 "hot" 命中 "hotwater"
    std::string needle = std::string(",") + event + ",";
    std::string haystack = "," + cfg.events_csv + ",";
    return haystack.find(needle) != std::string::npos;
}

bool DingTalkNotifier::ThrottlePass(const char* key, int gap_s) {
    if (gap_s <= 0 || key == nullptr) {
        return true;
    }
    const int64_t now = NowMs();
    for (auto& stamp : stamps_) {
        if (stamp.key[0] != '\0' && strcmp(stamp.key, key) == 0) {
            if (now - stamp.ms < static_cast<int64_t>(gap_s) * 1000) {
                return false;
            }
            stamp.ms = now;
            return true;
        }
    }
    Stamp& slot = stamps_[stamp_pos_];
    stamp_pos_ = (stamp_pos_ + 1) % kMaxEvents;
    CopyStr(slot.key, key, sizeof(slot.key));
    slot.ms = now;
    return true;
}

void DingTalkNotifier::MarkResult(bool ok, const std::string& message) {
    std::lock_guard<std::mutex> lock(mtx_);
    if (ok) {
        last_error_.clear();
        last_ok_ms_ = NowMs();
    } else {
        last_error_ = message;
    }
}

bool DingTalkNotifier::PostMarkdown(const std::string& url, const std::string& title,
                                    const std::string& text, std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    cJSON* root = cJSON_CreateObject();
    if (root == nullptr) {
        if (error) *error = "内存不足，无法构造消息";
        return false;
    }
    cJSON_AddStringToObject(root, "msgtype", "markdown");
    cJSON* markdown = cJSON_AddObjectToObject(root, "markdown");
    if (markdown != nullptr) {
        cJSON_AddStringToObject(markdown, "title", title.c_str());
        cJSON_AddStringToObject(markdown, "text", text.c_str());
    }
    char* body = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (body == nullptr) {
        if (error) *error = "消息体构造失败";
        return false;
    }

    esp_http_client_config_t cfg = {};
    cfg.url = url.c_str();
    cfg.method = HTTP_METHOD_POST;
    cfg.timeout_ms = 8000;
    // 响应只有几十字节、请求头也就两百字节：512 够用，省内部 RAM
    cfg.buffer_size = 512;
    cfg.buffer_size_tx = 512;
    // 只在 https 时挂证书校验（http 的自建内网 webhook 也能用）
    if (url.rfind("https://", 0) == 0) {
        cfg.crt_bundle_attach = esp_crt_bundle_attach;
    }

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == nullptr) {
        free(body);
        if (error) *error = "HTTP 客户端初始化失败";
        return false;
    }
    // 钉钉自定义机器人强制要求 Content-Type: application/json；不设会返回
    // 43004「无效的HTTP HEADER Content-Type」。注意不能带 charset，钉钉只认裸的 application/json。
    esp_http_client_set_header(client, "Content-Type", "application/json");

    bool ok = false;
    const size_t body_len = strlen(body);
    esp_err_t err = esp_http_client_open(client, body_len);
    if (err != ESP_OK) {
        if (error) *error = std::string("连接失败：") + esp_err_to_name(err);
    } else if (esp_http_client_write(client, body, body_len) < 0) {
        if (error) *error = "请求发送失败";
    } else {
        esp_http_client_fetch_headers(client);
        const int status = esp_http_client_get_status_code(client);
        char resp[512] = {0};
        int read = esp_http_client_read(client, resp, static_cast<int>(sizeof(resp)) - 1);
        if (read < 0) {
            resp[0] = '\0';
        }
        esp_http_client_close(client);

        // 钉钉成功返回 {"errcode":0,"errmsg":"ok"}；错误码见官方文档
        int errcode = -1;
        const char* errmsg = "";
        cJSON* parsed = cJSON_Parse(resp);
        if (parsed != nullptr) {
            cJSON* c_code = cJSON_GetObjectItem(parsed, "errcode");
            cJSON* c_msg = cJSON_GetObjectItem(parsed, "errmsg");
            if (c_code != nullptr && cJSON_IsNumber(c_code)) {
                errcode = c_code->valueint;
            }
            if (c_msg != nullptr && cJSON_IsString(c_msg)) {
                errmsg = c_msg->valuestring;
            }
        }
        if (status == 200 && errcode == 0) {
            ok = true;
        } else if (status != 200) {
            if (error) {
                *error = "HTTP " + std::to_string(status) +
                         (resp[0] != '\0' ? (std::string(" ") + resp) : std::string());
            }
        } else {
            if (error) {
                *error = "钉钉返回 " + std::to_string(errcode) + " " +
                         ((errmsg != nullptr) ? errmsg : "");
            }
        }
        if (parsed != nullptr) {
            cJSON_Delete(parsed);
        }
    }

    esp_http_client_cleanup(client);
    free(body);
    return ok;
}

std::string DingTalkNotifier::ConfigJson() const {
    std::lock_guard<std::mutex> lock(mtx_);

    // 事件列表 = 设备见过的事件 + 已勾选但目录里没有的事件
    // （后者防止 NVS seen 丢失后，页面回显不出已保存的勾选项）
    char names[kMaxEvents][kEventLen] = {};
    int count = 0;
    for (int i = 0; i < seen_count_ && count < kMaxEvents; ++i) {
        CopyStr(names[count], seen_[i], kEventLen);
        ++count;
    }
    if (!cfg_.events_all && !cfg_.events_csv.empty()) {
        size_t start = 0;
        while (start < cfg_.events_csv.size() && count < kMaxEvents) {
            size_t comma = cfg_.events_csv.find(',', start);
            if (comma == std::string::npos) {
                comma = cfg_.events_csv.size();
            }
            std::string name = cfg_.events_csv.substr(start, comma - start);
            if (!name.empty() && name != "-") {
                bool exists = false;
                for (int i = 0; i < count; ++i) {
                    if (name == names[i]) {
                        exists = true;
                        break;
                    }
                }
                if (!exists) {
                    CopyStr(names[count], name.c_str(), kEventLen);
                    ++count;
                }
            }
            start = comma + 1;
        }
    }

    cJSON* root = cJSON_CreateObject();
    if (root == nullptr) {
        return "{}";
    }
    cJSON_AddBoolToObject(root, "enabled", cfg_.enabled);
    cJSON_AddStringToObject(root, "url", cfg_.url.c_str());
    cJSON_AddStringToObject(root, "keyword", cfg_.keyword.c_str());
    cJSON_AddNumberToObject(root, "gap", cfg_.gap_s);
    cJSON_AddBoolToObject(root, "alarm", cfg_.alarm);
    cJSON_AddBoolToObject(root, "events_all", cfg_.events_all);
    // 模板：tpl 是实际生效的（空 = 用内置默认），tpl_default 给页面“恢复默认”按钮用
    cJSON_AddStringToObject(root, "tpl", cfg_.tpl.c_str());
    cJSON_AddStringToObject(root, "tpl_default", kDefaultTemplate);
    cJSON_AddNumberToObject(root, "tpl_max", kMaxTemplateLen);
    cJSON* events = cJSON_AddArrayToObject(root, "events");
    for (int i = 0; i < count; ++i) {
        cJSON* item = cJSON_CreateObject();
        if (item == nullptr) {
            break;
        }
        cJSON_AddStringToObject(item, "name", names[i]);
        cJSON_AddBoolToObject(item, "on", EventEnabled(cfg_, names[i]));
        cJSON_AddItemToArray(events, item);
    }
    cJSON_AddStringToObject(root, "last_error", last_error_.c_str());
    cJSON_AddNumberToObject(root, "last_ok_ms", static_cast<double>(last_ok_ms_));

    char* out = cJSON_PrintUnformatted(root);
    std::string result = (out != nullptr) ? out : "{}";
    if (out != nullptr) {
        free(out);
    }
    cJSON_Delete(root);
    return result;
}

std::string DingTalkNotifier::SaveFromJson(const std::string& json) {
    cJSON* root = cJSON_Parse(json.c_str());
    if (root == nullptr) {
        return ErrorJson("配置解析失败");
    }

    Config cfg = Snapshot();

    cJSON* c_url = cJSON_GetObjectItem(root, "url");
    if (c_url != nullptr && cJSON_IsString(c_url)) {
        std::string url = c_url->valuestring;
        // 去掉首尾空白：手机粘贴常带空格/换行，不 trim 会连接失败且难排查
        const char* kSpace = " \t\r\n";
        size_t begin = url.find_first_not_of(kSpace);
        size_t end = url.find_last_not_of(kSpace);
        url = (begin == std::string::npos) ? "" : url.substr(begin, end - begin + 1);
        if (!url.empty() && url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) {
            cJSON_Delete(root);
            return ErrorJson("Webhook 地址必须以 http:// 或 https:// 开头");
        }
        if (url.size() > 255) {
            cJSON_Delete(root);
            return ErrorJson("Webhook 地址过长（上限 255 字节）");
        }
        cfg.url = url;
    }

    cJSON* c_kw = cJSON_GetObjectItem(root, "keyword");
    if (c_kw != nullptr && cJSON_IsString(c_kw)) {
        cfg.keyword = c_kw->valuestring;
    }
    if (cfg.keyword.empty()) {
        cJSON_Delete(root);
        return ErrorJson("关键词不能为空（钉钉安全设置里的自定义关键词）");
    }
    if (cfg.keyword.size() > 32) {
        cJSON_Delete(root);
        return ErrorJson("关键词过长（上限 32 字节）");
    }

    cJSON* c_en = cJSON_GetObjectItem(root, "enabled");
    if (c_en != nullptr && cJSON_IsBool(c_en)) {
        cfg.enabled = cJSON_IsTrue(c_en);
    }
    cJSON* c_alarm = cJSON_GetObjectItem(root, "alarm");
    if (c_alarm != nullptr && cJSON_IsBool(c_alarm)) {
        cfg.alarm = cJSON_IsTrue(c_alarm);
    }
    // 消息模板：空字符串 = 用内置默认（页面「恢复默认」就是提交空串）
    cJSON* c_tpl = cJSON_GetObjectItem(root, "tpl");
    if (c_tpl != nullptr && cJSON_IsString(c_tpl)) {
        std::string tpl = c_tpl->valuestring;
        if (tpl.size() > static_cast<size_t>(kMaxTemplateLen)) {
            cJSON_Delete(root);
            return ErrorJson("消息模板过长（上限 256 字节，中文约 85 字）");
        }
        cfg.tpl = tpl;
    }
    cJSON* c_gap = cJSON_GetObjectItem(root, "gap");
    if (c_gap != nullptr && cJSON_IsNumber(c_gap)) {
        int gap = c_gap->valueint;
        cfg.gap_s = (gap < 5) ? 5 : (gap > 3600 ? 3600 : gap);  // 夹紧到 5~3600 秒
    }
    // 没地址就不能开：页面也会拦，这里是后端兜底，避免存下“开着但发不出去”的配置
    if (cfg.enabled && cfg.url.empty()) {
        cJSON_Delete(root);
        return ErrorJson("请先填写 Webhook 地址再开启钉钉提醒");
    }

    // 事件勾选：传了数组就按数组保存（空数组存 "-" 表示一个都不推）
    cJSON* c_events = cJSON_GetObjectItem(root, "events");
    char added[kMaxEvents][kEventLen] = {};
    int added_count = 0;
    if (c_events != nullptr && cJSON_IsArray(c_events)) {
        std::string csv;
        cJSON* item = nullptr;
        cJSON_ArrayForEach(item, c_events) {
            if (!cJSON_IsString(item)) {
                continue;
            }
            std::string name = item->valuestring;
            if (name.empty() || name == "-" || name.size() >= kEventLen) {
                continue;
            }
            if (!csv.empty()) {
                csv += ",";
            }
            csv += name;
            if (added_count < kMaxEvents) {
                CopyStr(added[added_count], name.c_str(), kEventLen);
                ++added_count;
            }
        }
        cfg.events_all = false;
        cfg.events_csv = csv.empty() ? "-" : csv;
    }
    cJSON_Delete(root);

    SaveConfigToNvs(cfg);
    {
        std::lock_guard<std::mutex> lock(mtx_);
        cfg_ = cfg;
        // 勾选过的事件也并入目录：用户勾了但设备还没收到过，页面下次也要能显示这一项
        for (int i = 0; i < added_count && seen_count_ < kMaxEvents; ++i) {
            bool exists = false;
            for (int j = 0; j < seen_count_; ++j) {
                if (strcmp(seen_[j], added[i]) == 0) {
                    exists = true;
                    break;
                }
            }
            if (!exists) {
                CopyStr(seen_[seen_count_], added[i], kEventLen);
                ++seen_count_;
                seen_dirty_ = true;
            }
        }
    }
    FlushSeenIfDirty();

    cJSON* resp = cJSON_CreateObject();
    if (resp == nullptr) {
        return "{\"ok\":true}";
    }
    cJSON_AddBoolToObject(resp, "ok", true);
    char* out = cJSON_PrintUnformatted(resp);
    std::string result = (out != nullptr) ? out : "{\"ok\":true}";
    if (out != nullptr) {
        free(out);
    }
    cJSON_Delete(resp);
    return result;
}

std::string DingTalkNotifier::SendTest() {
    Config cfg = Snapshot();
    if (cfg.url.empty()) {
        return ErrorJson("Webhook 地址为空");
    }
    std::string title = cfg.keyword + " · 测试消息";
    std::string text = "### " + cfg.keyword + " · 测试消息\n\n";
    text += "收到这条说明 Webhook 地址和关键词都配通了。\n\n";
    std::string ip = LocalIp();
    text += std::string("- 设备：") + (ip.empty() ? "-" : ip) + "\n";
    char time_buf[32];
    if (FormatLocalTime(time_buf, sizeof(time_buf))) {
        text += std::string("- 时间：") + time_buf + "\n";
    }

    std::string error;
    bool ok = PostMarkdown(cfg.url, title, text, &error);
    MarkResult(ok, error);
    if (!ok) {
        return ErrorJson(error.empty() ? "发送失败" : error);
    }
    return "{\"ok\":true,\"errcode\":0,\"errmsg\":\"ok\"}";
}

void DingTalkNotifier::LoadConfigLocked() {
    Settings settings("dingtalk", false);
    // 不内置默认 Webhook：地址只能由用户在网页填写（避免 access_token 随固件分发）
    cfg_.url = settings.GetString("url", "");
    cfg_.keyword = settings.GetString("kw", kDefaultKeyword);
    cfg_.enabled = settings.GetBool("en", false);  // 默认关：配好地址再手动开
    cfg_.alarm = settings.GetBool("alarm", true);
    cfg_.gap_s = settings.GetInt("gap", 30);

    std::string ev = settings.GetString("ev", "__all__");
    if (ev == "__all__" || ev.empty()) {
        cfg_.events_all = true;
        cfg_.events_csv.clear();
    } else {
        cfg_.events_all = false;
        cfg_.events_csv = ev;
    }
    cfg_.tpl = settings.GetString("tpl", "");
    if (cfg_.tpl.size() > static_cast<size_t>(kMaxTemplateLen)) {
        cfg_.tpl.clear();   // NVS 里被改坏：回退内置模板，不让推送整体失败
    }

    // 兜底：NVS 里存的可能是手工改坏的旧值，别让它把功能整体打死
    if (cfg_.keyword.empty()) {
        cfg_.keyword = kDefaultKeyword;
    }
    if (cfg_.gap_s < 5 || cfg_.gap_s > 3600) {
        cfg_.gap_s = 30;
    }
    // 地址为空或非法：清掉并强制关闭总开关，避免后台每条消息都白试一次
    if (cfg_.url.rfind("http://", 0) != 0 && cfg_.url.rfind("https://", 0) != 0) {
        cfg_.url.clear();
        cfg_.enabled = false;
    }
}

void DingTalkNotifier::SaveConfigToNvs(const Config& cfg) {
    Settings settings("dingtalk", true);
    settings.SetString("url", cfg.url);
    settings.SetString("kw", cfg.keyword);
    settings.SetBool("en", cfg.enabled);
    settings.SetBool("alarm", cfg.alarm);
    settings.SetInt("gap", cfg.gap_s);
    settings.SetString("ev", cfg.events_all ? "__all__" : cfg.events_csv);
    settings.SetString("tpl", cfg.tpl);
}

void DingTalkNotifier::LoadSeenLocked() {
    seen_count_ = 0;
    seen_dirty_ = false;
    Settings settings("dingtalk", false);
    std::string csv = settings.GetString("seen", "");
    size_t start = 0;
    while (start < csv.size() && seen_count_ < kMaxEvents) {
        size_t comma = csv.find(',', start);
        if (comma == std::string::npos) {
            comma = csv.size();
        }
        std::string name = csv.substr(start, comma - start);
        if (!name.empty() && name.size() < kEventLen) {
            CopyStr(seen_[seen_count_], name.c_str(), kEventLen);
            ++seen_count_;
        }
        start = comma + 1;
    }
}

void DingTalkNotifier::FlushSeenIfDirty() {
    char csv[kMaxEvents * (kEventLen + 1)] = {0};
    {
        std::lock_guard<std::mutex> lock(mtx_);
        if (!seen_dirty_) {
            return;
        }
        seen_dirty_ = false;
        size_t used = 0;
        for (int i = 0; i < seen_count_; ++i) {
            int written = snprintf(csv + used, sizeof(csv) - used, "%s%s", (i == 0) ? "" : ",",
                                   seen_[i]);
            if (written <= 0) {
                break;
            }
            used += static_cast<size_t>(written);
            if (used >= sizeof(csv)) {
                break;
            }
        }
    }
    // ⚠️ 本任务（dingtalk_task）的栈分配在 PSRAM（为了不占内部 RAM）。
    // NVS 写会关闭 flash cache，此时 PSRAM 不可访问，直接写会死在
    // assert(esp_task_stack_is_sane_cache_disabled())（现象：一推送就 PANIC，
    // 因为播报/报警同时会触发钉钉推送）。
    // 所以必须把落盘投递到主任务（内部 RAM 栈）执行。
    std::string snapshot(csv);
    Application::GetInstance().Schedule([snapshot]() {
        Settings settings("dingtalk", true);
        settings.SetString("seen", snapshot);
    });
}
