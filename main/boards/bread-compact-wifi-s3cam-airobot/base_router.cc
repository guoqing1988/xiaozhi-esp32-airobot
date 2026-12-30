#include "base_router.h"

#include <cstdio>
#include <cstring>

#include <cJSON.h>
#include <esp_timer.h>

#include "espnow_home.h"
#include "log_capture.h"
#include "settings.h"

void BaseRouter::Bind(SendUnoFn send_uno, HomeFn home, NotifyFn notify) {
    send_uno_ = std::move(send_uno);
    home_ = std::move(home);
    notify_ = std::move(notify);
}

void BaseRouter::Load() {
    Settings settings("base", false);
    active_.store((settings.GetInt("active", 0) == 1) ? BaseKind::kCar : BaseKind::kUno);
}

int BaseRouter::ServoHome() {
    Settings settings("servo", false);
    int v = settings.GetInt("home", 82);
    if (v < 0) v = 0;
    if (v > 180) v = 180;
    return v;
}

bool BaseRouter::TranslateCarCommand(const char* cmd, char* body, size_t body_len) {
    char dir[16] = {0};
    int val = 0;
    int n = 0;
    if (strcmp(cmd, "drive-stop") == 0) {
        n = snprintf(body, body_len, "do drive stop");
    } else if (strcmp(cmd, "servo-home") == 0) {
        n = snprintf(body, body_len, "do servo home");
    } else if (sscanf(cmd, "servo-home-set %d", &val) == 1 && val >= 0 && val <= 180) {
        n = snprintf(body, body_len, "do servo home_set %d", val);
    } else if (sscanf(cmd, "servo-%d", &val) == 1 && val >= 0 && val <= 180) {
        n = snprintf(body, body_len, "do servo set %d", val);
    } else if (sscanf(cmd, "speed-%d", &val) == 1 && val >= 0 && val <= 255) {
        n = snprintf(body, body_len, "do drive speed %d", val);
    } else if (sscanf(cmd, "drive-%15[a-z]-%d", dir, &val) == 2 && val >= 0 && val <= 255 &&
               (strcmp(dir, "forward") == 0 || strcmp(dir, "back") == 0 ||
                strcmp(dir, "left") == 0 || strcmp(dir, "right") == 0)) {
        n = snprintf(body, body_len, "do drive %s %d", dir, val);
    } else if (strncmp(cmd, "tj-", 3) == 0) {
        // 特技动作（UNO 固件同名）：5 个电机/舵机动作 → do stunt；开关灯 → do light
        const char* stunt = cmd + 3;
        if (strcmp(stunt, "yaotou") == 0 || strcmp(stunt, "shandian") == 0 ||
            strcmp(stunt, "zhuanquan") == 0 || strcmp(stunt, "sxzw") == 0 ||
            strcmp(stunt, "diaotou") == 0) {
            n = snprintf(body, body_len, "do stunt %s", stunt);
        } else if (strcmp(stunt, "ledon") == 0) {
            n = snprintf(body, body_len, "do light on");
        } else if (strcmp(stunt, "ledoff") == 0) {
            n = snprintf(body, body_len, "do light off");
        } else {
            return false;
        }
    } else {
        return false;
    }
    return n > 0 && n < static_cast<int>(body_len);
}

std::string BaseRouter::SendCar(const char* body, const std::string& reply_cmd) {
    EspNowHome* home = home_ ? home_() : nullptr;
    if (home == nullptr || !home->SendTo(kCarNodeId, body)) {
        return "指令发送失败，ESP-NOW 小车节点未登记: " + reply_cmd;
    }
    // 与 UNO 串口路径一致不做每条 TX 日志；限频 1s / 命令变化时记一行（避免 4Hz 心跳刷屏）
    static char s_last_log[64] = {};
    static int64_t s_last_log_us = 0;
    int64_t now_us = esp_timer_get_time();
    if (strcmp(s_last_log, body) != 0 || now_us - s_last_log_us >= 1000000) {
        snprintf(s_last_log, sizeof(s_last_log), "%s", body);
        s_last_log_us = now_us;
        LogCaptureAppend("[UNO] > %s\n", body);
    }
    return "指令已提交，无需等待、查询或再次调用: " + reply_cmd;
}

std::string BaseRouter::Send(const std::string& cmd, bool debounce) {
    if (active_.load() == BaseKind::kUno) {
        if (!send_uno_) {
            return "指令发送失败，串口不可用: " + cmd;
        }
        return send_uno_(cmd, debounce);
    }
    char body[64];
    if (!TranslateCarCommand(cmd.c_str(), body, sizeof(body))) {
        return "当前底座(ESP-NOW 小车)不支持该动作: " + cmd;
    }
    // 与 UNO 串口路径同语义的防抖（AI 可能反复调用同一工具）：动作类 3s、状态类 1s；
    // web 驾驶心跳 / 回正值同步等调用方显式传 debounce=false，不受影响。
    // 注意：下面两个 static 无锁，debounce=true 的调用必须都在主任务（当前：MCP 工具、底座切换）。
    if (debounce) {
        static char last_cmd[64] = {};
        static int64_t last_us = 0;
        int64_t now_us = esp_timer_get_time();
        const bool is_action = (cmd.rfind("tj-", 0) == 0);
        const int64_t window_us = is_action ? 3000000 : 1000000;
        if (strcmp(last_cmd, cmd.c_str()) == 0 && now_us - last_us < window_us) {
            last_us = now_us;
            LogCaptureAppend("[UNO] ! @%s （重复调用已忽略）\n", cmd.c_str());
            return "重复调用已忽略，之前的指令已提交，无需等待、查询或再次调用: " + cmd;
        }
        snprintf(last_cmd, sizeof(last_cmd), "%s", cmd.c_str());
        last_us = now_us;
    }
    return SendCar(body, cmd);
}

std::string BaseRouter::SendCarDrive(const char* action, int speed, int duration_ms) {
    if (active_.load() != BaseKind::kCar) {
        return std::string("当前底座(Arduino UNO)不支持该动作: drive ") + action;
    }
    char body[64];
    int n = snprintf(body, sizeof(body), "do drive %s %d %d", action, speed, duration_ms);
    if (n <= 0 || n >= static_cast<int>(sizeof(body))) {
        return std::string("指令发送失败，参数非法: drive ") + action;
    }
    return SendCar(body, body);
}

bool BaseRouter::SetActive(BaseKind kind) {
    BaseKind old = active_.load();
    if (kind == old) {
        return true;
    }
    // 先停旧底座，避免切换后旧底座仍在运动
    if (old == BaseKind::kUno) {
        if (send_uno_) {
            send_uno_("drive-stop", false);
        }
    } else if (EspNowHome* home = home_ ? home_() : nullptr) {
        home->SendTo(kCarNodeId, "do drive stop");
    }
    Settings settings("base", true);
    settings.SetInt("active", kind == BaseKind::kCar ? 1 : 0);
    active_.store(kind);
    // 切到小车且在线 / 切回 UNO：同步 NVS 保存的回正角
    EspNowHome* home = home_ ? home_() : nullptr;
    if ((kind == BaseKind::kCar && home != nullptr && home->IsOnline(kCarNodeId)) ||
        kind == BaseKind::kUno) {
        Send("servo-home-set " + std::to_string(ServoHome()), false);
    }
    if (notify_) {
        notify_();
    }
    return true;
}

std::string BaseRouter::Json() {
    EspNowHome* home = home_ ? home_() : nullptr;
    bool car_online = home != nullptr && home->IsOnline(kCarNodeId);
    const char* name = (active_.load() == BaseKind::kCar) ? "car" : "uno";
    return std::string("{\"ok\":true,\"base\":\"") + name + "\",\"online\":" +
           (car_online ? "true" : "false") + "}";
}

std::string BaseRouter::CarStatusJson() {
    EspNowHome* home = home_ ? home_() : nullptr;
    bool online = home != nullptr && home->IsOnline(kCarNodeId);
    char drive[32] = {0};
    char servo[16] = {0};
    bool has_drive = home != nullptr && home->StateValue(kCarNodeId, "drive", drive, sizeof(drive));
    bool has_servo = home != nullptr && home->StateValue(kCarNodeId, "servo", servo, sizeof(servo));
    bool moving = false;
    int speed = -1;
    if (has_drive) {
        char dir[16] = {0};
        if (sscanf(drive, "%15s %d", dir, &speed) >= 1) {
            moving = (strcmp(dir, "stop") != 0);
        }
    }
    auto root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "base", "car");
    cJSON_AddBoolToObject(root, "online", online);
    cJSON_AddStringToObject(root, "mode", (moving && online) ? "moving" : "idle");
    cJSON_AddStringToObject(root, "action", has_drive ? drive : "");
    if (speed >= 0) {
        cJSON_AddNumberToObject(root, "speed", speed);
    } else {
        cJSON_AddNullToObject(root, "speed");
    }
    int sdeg = has_servo ? atoi(servo) : -1;
    if (sdeg >= 0) {
        cJSON_AddNumberToObject(root, "servo", sdeg);
    } else {
        cJSON_AddNullToObject(root, "servo");
    }
    auto str = cJSON_PrintUnformatted(root);
    std::string result(str != nullptr ? str : "{}");
    if (str != nullptr) {
        cJSON_free(str);
    }
    cJSON_Delete(root);
    return result;
}
