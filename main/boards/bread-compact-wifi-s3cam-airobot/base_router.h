#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

class EspNowHome;

// 当前启用的机器人底座：同一时刻只控制一个（选择持久化到 NVS: base/active）。
enum class BaseKind : uint8_t { kUno = 0, kCar = 1 };

// 板级底座路由：现有 web/AI 指令（drive-forward-180 / servo-90 / ...）按当前底座分发：
//   kUno → 串口队列回调（Arduino UNO 麦轮底座）；
//   kCar → 翻译成 ESP-NOW `do ...` 正文发给节点 5（ESP8266 小车底座，见 arduino/EspNowCar）。
// 依赖（串口发送 / EspNowHome 获取 / web 状态推送）由 Bind 注入，板级只保留薄调用。
class BaseRouter {
public:
    static constexpr int kCarNodeId = 5;  // ESP-NOW 小车底座节点号

    // send_uno(cmd, debounce) → 串口发送结果文本
    // home() → 当前 EspNowHome（可能尚未创建）
    // notify() → 状态变化后推送 web（UnoStatusJson）
    using SendUnoFn = std::function<std::string(const std::string&, bool)>;
    using HomeFn = std::function<EspNowHome*()>;
    using NotifyFn = std::function<void()>;

    void Bind(SendUnoFn send_uno, HomeFn home, NotifyFn notify);
    void Load();
    BaseKind Active() const { return active_.load(); }

    // 统一发送入口：UNO 走串口；小车翻译为 ESP-NOW do 指令。
    std::string Send(const std::string& cmd, bool debounce = true);
    // 直接给小车发带时长(ms, 0=持续)的驱动命令（AI 用，不经过 UNO 指令翻译）。
    std::string SendCarDrive(const char* action, int speed, int duration_ms);
    // 切换启用底座：先停旧底座，再写 NVS；切到小车且在线时同步回正角。
    bool SetActive(BaseKind kind);
    // {"ok":true,"base":"uno|car","online":<小车是否在线>}
    std::string Json();
    // car 底座状态（从节点 5 的状态缓存拼 JSON，供 web /uno 状态查询）
    std::string CarStatusJson();

    // UNO 指令 → 小车 do 正文（不含 "@n5#seq " 前缀）；不支持返回 false。
    static bool TranslateCarCommand(const char* cmd, char* body, size_t body_len);
    // NVS 保存的头部回正角度（默认 82，钳位 0..180）。
    static int ServoHome();

private:
    std::string SendCar(const char* body, const std::string& reply_cmd);

    SendUnoFn send_uno_;
    HomeFn home_;
    NotifyFn notify_;
    std::atomic<BaseKind> active_{BaseKind::kUno};
};
