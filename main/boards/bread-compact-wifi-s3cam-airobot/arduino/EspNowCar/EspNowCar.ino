/*
 * EspNowCar — XiaoZhi ESP-NOW 小车底座（ESP8266，Arduino）
 *
 * 硬件：ESP8266(NodeMCU/D1 mini) + 迷你 L298N（无 ENA/ENB，IN 口直接 PWM）+ 两路直流电机 + 头部云台舵机
 * 通信：纯明文 ESP-NOW（ESP8266 不支持 PMK/LMK 加密），协议与主控 espnow_home.cc 同构：
 *   - 节点开机在信道 1..13 之间 hop（500ms/信道），收到主控 @beacon <信道> 后锁定并跟随；
 *   - 首包/每次收到 beacon 重报 `@n5 plain`（主控据此登记为明文对端）+ `@n5 info ...` 能力自描述；
 *   - 下行 `@n5#<seq> do <能力> <动作> [参数...]`，执行后回 `@n5#<seq> ok <能力> <结果>`；
 *   - 上行一律广播明文（主控只收到后才登记本节点，避免双方互等）；
 *   - 每 5 秒心跳 `@n5 evt hb 1`。
 *
 * 能力表（info 里每项 spec 需 ≤47B，主控 kCapSpecLen=48 会截断超长文案）：
 *   drive: forward(spd),back,left,right,stop,speed,read
 *   servo: set(0-180),home,home_set,read
 *   stunt: yaotou,shandian,zhuanquan,sxzw,diaotou
 *   light: on,off,read（单针脚灯，高电平点亮）
 *
 * 安全：
 *   - 非 stop 驱动命令 1500ms 内无新命令 → 自动停车（web 4Hz 心跳保持；AI 命令带 duration_ms）；
 *   - 3000ms 未收到主控任何报文（含 beacon）→ 立即停车并回到 hop 重扫；
 *   - 上电默认停车。
 *
 * 接线见同目录 README.md 与 wiring-car.png / wiring-car.svg。
 */

#define NODE_ID 5
#define NODE_NAME "小车底座"
#define LOG_BAUD 115200
#define NODE_LOG 1

// ---------------- 引脚（NodeMCU / Wemos D1 mini） ----------------
// 迷你 L298N 没有 ENA/ENB：IN1/IN2 直接控制右轮（IN1=PWM 调速, IN2=方向），
// IN3/IN4 控制左轮（IN3=PWM 调速, IN4=方向），analogWrite 直接调速。
#define PIN_MOTOR_A_SPEED 5   // D1 → L298N IN1（右轮 PWM）
#define PIN_MOTOR_A_DIR 4     // D2 → L298N IN2（右轮方向）
#define PIN_MOTOR_B_SPEED 14  // D5 → L298N IN3（左轮 PWM）
#define PIN_MOTOR_B_DIR 12    // D6 → L298N IN4（左轮方向）
#define PIN_SERVO 2           // D4 → 舵机信号（需 10k 上拉到 3.3V，见 README）
#define PIN_LIGHT 13          // D7 → 灯（单针脚，高电平点亮）

// ---------------- 时间常量 ----------------
#define HOP_INTERVAL_MS 500
#define HOP_CHANNEL_MIN 1
#define HOP_CHANNEL_MAX 13
#define LOST_TIMEOUT_MS 3000      // 失联：立即停车并回 hop
#define HB_PERIOD_MS 5000         // 心跳周期
#define EVENT_RESEND 3            // 每条上行连发次数
#define RESEND_GAP_MS 150         // 连发间隔
#define INFO_REPORT_MIN_MS 900    // plain+info 重报限频
#define DRIVE_WATCHDOG_MS 1500    // 非 stop 驱动命令看门狗

// ---------------- 舵机/电机参数 ----------------
#define SERVO_HOME_DEG 82
#define SPEED_MIN 70
#define SPEED_MAX 255
#define DURATION_MAX_MS 10000

#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <user_interface.h>
#include <Servo.h>
#include <EEPROM.h>

extern "C" {
#include <espnow.h>
}

// ---------------- 运行状态 ----------------
static bool locked = false;
static uint8_t cur_channel = 1;
static uint32_t last_hop_ms = 0;
static uint32_t last_seen_ms = 0;
static uint32_t last_report_ms = 0;
static bool report_due = false;
static uint32_t hb_ms = 0;

static char drive_dir[10] = "stop";
static int drive_speed = 200;
static uint32_t last_drive_ms = 0;
static uint32_t drive_end_ms = 0;

static bool light_on = false;
static int servo_angle = SERVO_HOME_DEG;
static int servo_home = SERVO_HOME_DEG;
static volatile bool servo_home_dirty = false;   // 回调里只置位，EEPROM 写入留到 loop（WiFi 任务写 flash 不安全）
static Servo servo;

// 序号去重：同 seq + 同正文只重发上次回执，不重复执行
static uint16_t last_seq = 0;
static char last_body[64] = {0};
static char last_reply[96] = {0};

// ---------------- 日志 ----------------
#if NODE_LOG
#define LOGF(...) Serial.printf(__VA_ARGS__)
#else
#define LOGF(...)
#endif

// ---------------- 上行队列（6 槽 + 同键合并；回调只入队，loop 里发送） ----------------
#define TXQ_SIZE 6

struct TxItem {
    bool used;
    char key[20];
    char text[200];
    uint8_t remaining;
    uint32_t next_ms;
};

static TxItem txq[TXQ_SIZE];

static void txqPush(const char* key, const char* text) {
    if (text == nullptr || text[0] == '\0') {
        return;
    }
    noInterrupts();
    // 同键合并：只保留最新内容（如 evt drive / evt servo / ok drive）
    for (int i = 0; i < TXQ_SIZE; i++) {
        if (txq[i].used && strncmp(txq[i].key, key, sizeof(txq[i].key)) == 0) {
            snprintf(txq[i].text, sizeof(txq[i].text), "%s", text);
            txq[i].remaining = EVENT_RESEND;
            txq[i].next_ms = millis();
            interrupts();
            return;
        }
    }
    int slot = -1;
    uint32_t oldest = 0xFFFFFFFFUL;
    for (int i = 0; i < TXQ_SIZE; i++) {
        if (!txq[i].used) {
            slot = i;
            break;
        }
        if (txq[i].next_ms < oldest) {
            oldest = txq[i].next_ms;
            slot = i;
        }
    }
    if (slot < 0) {
        slot = 0;
    }
    txq[slot].used = true;
    snprintf(txq[slot].key, sizeof(txq[slot].key), "%s", key);
    snprintf(txq[slot].text, sizeof(txq[slot].text), "%s", text);
    txq[slot].remaining = EVENT_RESEND;
    txq[slot].next_ms = millis();
    interrupts();
}

// ESP8266 的 esp_now_send 只能发给“已注册的对端”：对端表为空时（或 da=NULL 时无对端）
// 上行 plain/info/ok 全部发不出去。所以登记广播 peer（明文），上行统一发
// FF:FF:FF:FF:FF:FF（主控已注册广播 peer，信道跟随当前信道）。
static const uint8_t kBroadcastMac[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
static bool bcast_known = false;

static void ensureBroadcastPeer() {
    if (bcast_known && esp_now_is_peer_exist((u8*)kBroadcastMac)) {
        return;
    }
    if (esp_now_is_peer_exist((u8*)kBroadcastMac)) {
        esp_now_del_peer((u8*)kBroadcastMac);
    }
    bcast_known =
            esp_now_add_peer((u8*)kBroadcastMac, ESP_NOW_ROLE_COMBO, cur_channel, nullptr, 0) == 0;
}

static bool sendRaw(const char* text) {
    ensureBroadcastPeer();
    return esp_now_send((u8*)kBroadcastMac, reinterpret_cast<uint8_t*>(const_cast<char*>(text)),
                        strlen(text)) == 0;
}

static void txTick() {
    uint32_t now = millis();
    for (int i = 0; i < TXQ_SIZE; i++) {
        noInterrupts();
        bool due = txq[i].used && (int32_t)(now - txq[i].next_ms) >= 0;
        char out[200];
        if (due) {
            snprintf(out, sizeof(out), "%s", txq[i].text);
        }
        interrupts();
        if (!due) {
            continue;
        }
        sendRaw(out);
        noInterrupts();
        if (txq[i].remaining > 0) {
            txq[i].remaining--;
        }
        if (txq[i].remaining == 0) {
            txq[i].used = false;
        } else {
            txq[i].next_ms = now + RESEND_GAP_MS;
        }
        interrupts();
    }
}

static void queueEvt(const char* name, const char* value) {
    char key[20];
    char text[200];
    snprintf(key, sizeof(key), "evt %s", name);
    snprintf(text, sizeof(text), "@n%d evt %s %s", NODE_ID, name, value);
    txqPush(key, text);
}

static void queueReply(const char* cap, uint16_t seq, const char* result) {
    char key[20];
    char text[200];
    snprintf(key, sizeof(key), "ok %s", cap);
    if (seq != 0) {
        snprintf(text, sizeof(text), "@n%d#%u ok %s %s", NODE_ID, (unsigned)seq, cap, result);
    } else {
        snprintf(text, sizeof(text), "@n%d ok %s %s", NODE_ID, cap, result);
    }
    snprintf(last_reply, sizeof(last_reply), "%s", text);
    txqPush(key, text);
}

static void queueErr(const char* cap, uint16_t seq, const char* reason) {
    char key[20];
    char text[200];
    snprintf(key, sizeof(key), "err %s", cap);
    if (seq != 0) {
        snprintf(text, sizeof(text), "@n%d#%u err %s %s", NODE_ID, (unsigned)seq, reason, cap);
    } else {
        snprintf(text, sizeof(text), "@n%d err %s %s", NODE_ID, reason, cap);
    }
    txqPush(key, text);
}

static void sendPlain() {
    char text[32];
    snprintf(text, sizeof(text), "@n%d plain", NODE_ID);
    txqPush("plain", text);
}

static void sendInfo() {
    char buf[200];
    int n = snprintf(buf, sizeof(buf),
        "@n%d info %s "
        "drive:forward(spd),back,left,right,stop,speed,read;"
        "servo:set(0-180),home,home_set,read;"
        "stunt:yaotou,shandian,zhuanquan,sxzw,diaotou;"
        "light:on,off,read",
        NODE_ID, NODE_NAME);
    if (n > 0 && n < (int)sizeof(buf) && n <= 200) {
        txqPush("info", buf);
    }
}

// ---------------- 电机 / 舵机 ----------------
// 单路电机：speed > 0 正转，< 0 反转，0 停（迷你 L298N：两根 IN 都能 PWM）。
// 正转 IN1=PWM、IN2=LOW；反转 IN1=LOW、IN2=PWM —— 两个方向都是
// 「驱动占空比 D + 其余时间悬空」完全对称。旧实现反转时「方向脚 HIGH + 另一脚 255-D」
// 的非驱动期实际是刹车（IN1=IN2=HIGH），与正转的悬空不对称，实测左转/右转速度不一样。
static void setMotor(int speedpin, int dirpin, int speed) {
    if (speed == 0) {
        analogWrite(speedpin, 0);
        analogWrite(dirpin, 0);
    } else if (speed > 0) {
        analogWrite(dirpin, 0);
        analogWrite(speedpin, speed);
    } else {
        int mag = (speed < -255) ? 255 : -speed;
        analogWrite(speedpin, 0);
        analogWrite(dirpin, mag);
    }
}

static void stopMotors() {
    setMotor(PIN_MOTOR_A_SPEED, PIN_MOTOR_A_DIR, 0);
    setMotor(PIN_MOTOR_B_SPEED, PIN_MOTOR_B_DIR, 0);
}

static void applyMotors(const char* dir, int speed) {
    int spd = constrain(speed, 0, SPEED_MAX);
    // A 轮接线极性与约定相反（实测前进变后退），统一取反修正
    if (strcmp(dir, "forward") == 0) {
        setMotor(PIN_MOTOR_A_SPEED, PIN_MOTOR_A_DIR, -spd);
        setMotor(PIN_MOTOR_B_SPEED, PIN_MOTOR_B_DIR, spd);
    } else if (strcmp(dir, "back") == 0) {
        setMotor(PIN_MOTOR_A_SPEED, PIN_MOTOR_A_DIR, spd);
        setMotor(PIN_MOTOR_B_SPEED, PIN_MOTOR_B_DIR, -spd);
    } else if (strcmp(dir, "left") == 0) {
        // 原地左转：右轮前进、左轮后退
        setMotor(PIN_MOTOR_A_SPEED, PIN_MOTOR_A_DIR, -spd);
        setMotor(PIN_MOTOR_B_SPEED, PIN_MOTOR_B_DIR, -spd);
    } else if (strcmp(dir, "right") == 0) {
        // 原地右转：右轮后退、左轮前进
        setMotor(PIN_MOTOR_A_SPEED, PIN_MOTOR_A_DIR, spd);
        setMotor(PIN_MOTOR_B_SPEED, PIN_MOTOR_B_DIR, spd);
    } else {
        stopMotors();
    }
}

// ---------------- 特技动作（非阻塞时间轴） ----------------
// 每步: dir=drive 方向或 nullptr(只动舵机); ms=持续; servo=-1 不动 / -2 回正 / 0-180 指定角度。
// 特技期间不阻塞 loop（照常收 ESP-NOW、发回执/心跳），新命令/失联/看门狗结束会取消特技。
struct StuntStep {
    const char* dir;
    uint16_t ms;
    int16_t servo;
};
#define STUNT_SPEED 200

static const StuntStep kStuntYaotou[] = {
    {nullptr, 1000, 180}, {nullptr, 1000, 90}, {nullptr, 1000, 0}, {nullptr, 500, -2},
};
static const StuntStep kStuntShandian[] = {
    {"forward", 400, -1}, {"back", 400, -1}, {"forward", 500, -1}, {"left", 400, -1}, {"right", 400, -1},
};
static const StuntStep kStuntZhuanquan[] = {
    {"left", 1500, -1}, {"right", 1500, -1},
};
static const StuntStep kStuntSxzw[] = {
    {"forward", 600, -1}, {"left", 300, -1}, {"forward", 600, -1}, {"right", 300, -1},
    {"forward", 600, -1}, {"left", 300, -1}, {"forward", 400, -1},
};
static const StuntStep kStuntDiaotou[] = {
    {"left", 900, -1},
};

// 特技状态：stuntTick 在 loop() 推进，capStunt/capDrive/stuntCancel 在 WiFi 回调置位；
// ESP8266 非 OS SDK 为协作式调度，无 yield 点，简单标量读写不需要额外锁。
static bool stunt_active = false;
static const StuntStep* stunt_steps = nullptr;
static uint8_t stunt_count = 0;
static uint8_t stunt_index = 0;
static uint32_t stunt_step_end_ms = 0;

static void stuntCancel() {
    if (!stunt_active) return;
    stunt_active = false;
    stunt_steps = nullptr;
    stunt_count = 0;
    stunt_index = 0;
    stopMotors();
}

static void stuntStepBegin(uint32_t now) {
    const StuntStep& st = stunt_steps[stunt_index];
    if (st.servo >= 0) {
        servo_angle = constrain(st.servo, 0, 180);
        servo.write(servo_angle);
    } else if (st.servo == -2) {
        servo_angle = servo_home;
        servo.write(servo_angle);
    }
    if (st.dir != nullptr) {
        applyMotors(st.dir, STUNT_SPEED);
    } else {
        stopMotors();
    }
    stunt_step_end_ms = now + st.ms;
}

static bool capStunt(const char* action, char* out, size_t out_len) {
    const StuntStep* steps = nullptr;
    uint8_t count = 0;
    if (strcmp(action, "yaotou") == 0) {
        steps = kStuntYaotou;
        count = sizeof(kStuntYaotou) / sizeof(kStuntYaotou[0]);
    } else if (strcmp(action, "shandian") == 0) {
        steps = kStuntShandian;
        count = sizeof(kStuntShandian) / sizeof(kStuntShandian[0]);
    } else if (strcmp(action, "zhuanquan") == 0) {
        steps = kStuntZhuanquan;
        count = sizeof(kStuntZhuanquan) / sizeof(kStuntZhuanquan[0]);
    } else if (strcmp(action, "sxzw") == 0) {
        steps = kStuntSxzw;
        count = sizeof(kStuntSxzw) / sizeof(kStuntSxzw[0]);
    } else if (strcmp(action, "diaotou") == 0) {
        steps = kStuntDiaotou;
        count = sizeof(kStuntDiaotou) / sizeof(kStuntDiaotou[0]);
    } else {
        return false;
    }
    stuntCancel();
    strncpy(drive_dir, "stop", sizeof(drive_dir) - 1);
    drive_dir[sizeof(drive_dir) - 1] = '\0';
    drive_end_ms = 0;
    last_drive_ms = millis();
    stunt_steps = steps;
    stunt_count = count;
    stunt_index = 0;
    stunt_active = true;
    stuntStepBegin(millis());
    snprintf(out, out_len, "%s", action);
    return true;
}

static void stuntTick() {
    if (!stunt_active) return;
    uint32_t now = millis();
    if ((int32_t)(now - stunt_step_end_ms) < 0) return;
    stunt_index++;
    if (stunt_index >= stunt_count) {
        stuntCancel();
        last_drive_ms = now;
        queueEvt("stunt", "done");
        return;
    }
    stuntStepBegin(now);
}

static void driveSnapshot(char* out, size_t out_len) {
    if (strcmp(drive_dir, "stop") == 0) {
        snprintf(out, out_len, "stop");
    } else {
        snprintf(out, out_len, "%s %d", drive_dir, drive_speed);
    }
}

static void loadServoHome() {
    EEPROM.begin(16);
    uint8_t magic = EEPROM.read(0);
    int v = EEPROM.read(1);
    if (magic == 0x5A && v >= 0 && v <= 180) {
        servo_home = v;
    }
}

static void saveServoHome() {
    EEPROM.write(0, 0x5A);
    EEPROM.write(1, (uint8_t)servo_home);
    EEPROM.commit();
}

static bool capDrive(const char* action, const char* args, char* out, size_t out_len) {
    uint32_t now = millis();
    // 方向/停车命令打断特技；speed 调速、read 查询不影响正在执行的特技
    if (stunt_active && strcmp(action, "read") != 0 && strcmp(action, "speed") != 0) {
        stuntCancel();
    }
    if (strcmp(action, "stop") == 0) {
        stopMotors();
        strncpy(drive_dir, "stop", sizeof(drive_dir) - 1);
        drive_dir[sizeof(drive_dir) - 1] = '\0';
        drive_end_ms = 0;
        last_drive_ms = now;
        driveSnapshot(out, out_len);
        return true;
    }
    if (strcmp(action, "read") == 0) {
        driveSnapshot(out, out_len);
        return true;
    }
    if (strcmp(action, "speed") == 0) {
        int spd = atoi(args);
        drive_speed = constrain(spd, SPEED_MIN, SPEED_MAX);
        if (strcmp(drive_dir, "stop") != 0) {
            applyMotors(drive_dir, drive_speed);
            last_drive_ms = now;
        }
        driveSnapshot(out, out_len);
        return true;
    }
    if (strcmp(action, "forward") == 0 || strcmp(action, "back") == 0 ||
            strcmp(action, "left") == 0 || strcmp(action, "right") == 0) {
        int spd = drive_speed;
        int duration = 0;
        int spd_arg = 0;
        int dur_arg = 0;
        int parsed = sscanf(args, "%d %d", &spd_arg, &dur_arg);
        if (parsed >= 1) {
            spd = constrain(spd_arg, SPEED_MIN, SPEED_MAX);
        } else {
            spd = constrain(spd, SPEED_MIN, SPEED_MAX);
        }
        if (parsed >= 2) {
            duration = constrain(dur_arg, 0, DURATION_MAX_MS);
        }
        drive_speed = spd;
        strncpy(drive_dir, action, sizeof(drive_dir) - 1);
        drive_dir[sizeof(drive_dir) - 1] = '\0';
        last_drive_ms = now;
        drive_end_ms = (duration > 0) ? (now + (uint32_t)duration) : 0;
        applyMotors(drive_dir, drive_speed);
        driveSnapshot(out, out_len);
        return true;
    }
    return false;
}

static bool capLight(const char* action, char* out, size_t out_len) {
    if (strcmp(action, "on") == 0) {
        light_on = true;
    } else if (strcmp(action, "off") == 0) {
        light_on = false;
    } else if (strcmp(action, "read") != 0) {
        return false;
    }
    digitalWrite(PIN_LIGHT, light_on ? HIGH : LOW);
    snprintf(out, out_len, "%s", light_on ? "on" : "off");
    return true;
}

static bool capServo(const char* action, const char* args, char* out, size_t out_len) {
    if (strcmp(action, "read") == 0) {
        snprintf(out, out_len, "%d", servo_angle);
        return true;
    }
    if (strcmp(action, "set") == 0) {
        int deg = constrain(atoi(args), 0, 180);
        servo_angle = deg;
        servo.write(deg);
        snprintf(out, out_len, "%d", deg);
        return true;
    }
    if (strcmp(action, "home") == 0) {
        servo_angle = servo_home;
        servo.write(servo_angle);
        snprintf(out, out_len, "%d", servo_angle);
        return true;
    }
    if (strcmp(action, "home_set") == 0) {
        int prev = servo_home;
        servo_home = constrain(atoi(args), 0, 180);
        if (servo_home != prev) {
            servo_home_dirty = true;   // 回调在 WiFi 任务：EEPROM 写入交给 loop（值不变不写 flash）
        }
        servo_angle = servo_home;
        servo.write(servo_angle);
        snprintf(out, out_len, "%d", servo_angle);
        return true;
    }
    return false;
}

// ---------------- ESP-NOW 收包（WiFi 任务回调：只解析 + 入队，不直接 send） ----------------
static void onRecvCb(uint8_t* mac, uint8_t* data, uint8_t len) {
    (void)mac;
    if (data == nullptr || len < 4 || len >= 250) {
        return;
    }
    last_seen_ms = millis();
    char text[256];
    memcpy(text, data, len);
    text[len] = '\0';

    // 主控 beacon：锁定 / 跟随信道 / 重报 plain+info
    if (strncmp(text, "@beacon", 7) == 0) {
        if (!locked) {
            locked = true;
            LOGF("[信道] 已锁定主控，当前信道 %u\n", cur_channel);
        }
        int host_ch = atoi(text + 7);
        if (host_ch >= HOP_CHANNEL_MIN && host_ch <= HOP_CHANNEL_MAX &&
                host_ch != (int)cur_channel) {
            // 换信道前先摘掉旧广播 peer，再按新信道重新登记
            if (bcast_known && esp_now_is_peer_exist((u8*)kBroadcastMac)) {
                esp_now_del_peer((u8*)kBroadcastMac);
            }
            bcast_known = false;
            wifi_set_channel((uint8_t)host_ch);
            cur_channel = (uint8_t)host_ch;
            LOGF("[信道] 跟随主控切到 %d\n", host_ch);
        }
        ensureBroadcastPeer();
        report_due = true;
        return;
    }

    // 下行：@n5[#seq] do <cap> <action> [args]
    char prefix[8];
    snprintf(prefix, sizeof(prefix), "@n%d", NODE_ID);
    if (strncmp(text, prefix, strlen(prefix)) != 0) {
        return;
    }
    const char* p = text + strlen(prefix);
    uint16_t seq = 0;
    if (*p == '#') {
        p++;
        char* endp = nullptr;
        seq = (uint16_t)strtoul(p, &endp, 10);
        p = endp;
    }
    if (*p != ' ') {
        return;
    }
    p++;
    if (strncmp(p, "do ", 3) != 0) {
        return;
    }
    p += 3;

    // 解析 cap / action / args（空格分隔）
    char cap[12] = {0};
    char action[16] = {0};
    char args[48] = {0};
    const char* sp = strchr(p, ' ');
    if (sp == nullptr) {
        return;
    }
    int cap_len = (int)(sp - p);
    if (cap_len <= 0 || cap_len >= (int)sizeof(cap)) {
        return;
    }
    memcpy(cap, p, cap_len);
    p = sp + 1;
    while (*p == ' ') {
        p++;
    }
    sp = strchr(p, ' ');
    if (sp == nullptr) {
        snprintf(action, sizeof(action), "%s", p);
        args[0] = '\0';
    } else {
        int act_len = (int)(sp - p);
        if (act_len <= 0 || act_len >= (int)sizeof(action)) {
            return;
        }
        memcpy(action, p, act_len);
        snprintf(args, sizeof(args), "%s", sp + 1);
    }

    const char* body_key = p;
    // 同序号重复命令：只重发上次回执，不重复执行
    if (seq != 0 && seq == last_seq && strncmp(last_body, body_key, sizeof(last_body)) == 0) {
        if (last_reply[0] != '\0') {
            char key[20];
            snprintf(key, sizeof(key), "ok %s", cap);
            txqPush(key, last_reply);
        }
        return;
    }

    char result[40] = {0};
    bool ok = false;
    bool readonly = false;
    if (strcmp(cap, "drive") == 0) {
        ok = capDrive(action, args, result, sizeof(result));
        readonly = false;
    } else if (strcmp(cap, "servo") == 0) {
        ok = capServo(action, args, result, sizeof(result));
        readonly = false;
    } else if (strcmp(cap, "stunt") == 0) {
        ok = capStunt(action, result, sizeof(result));
        readonly = false;
    } else if (strcmp(cap, "light") == 0) {
        ok = capLight(action, result, sizeof(result));
        readonly = false;
    } else {
        char unknown[8];
        snprintf(unknown, sizeof(unknown), "%s", cap);
        queueErr("unknown-cap", seq, unknown);
        return;
    }
    (void)readonly;

    if (!ok) {
        queueErr(cap, seq, "unknown-action");
        return;
    }

    if (seq != 0) {
        last_seq = seq;
        snprintf(last_body, sizeof(last_body), "%s", body_key);
    }
    queueReply(cap, seq, result);
    // 状态事件：让主控更新 state 并推送 web（drive=forward 200 / servo=90）
    if (strcmp(cap, "drive") == 0) {
        queueEvt("drive", result);
    } else if (strcmp(cap, "stunt") == 0) {
        queueEvt("stunt", result);
    } else if (strcmp(cap, "light") == 0) {
        queueEvt("light", result);
    } else {
        queueEvt("servo", result);
    }
    LOGF("[收到] %s %s -> ok %s\n", cap, action, result);
}

// ---------------- 定时任务 ----------------
static void hopTick() {
    uint32_t now = millis();
    if (!locked) {
        if ((uint32_t)(now - last_hop_ms) >= HOP_INTERVAL_MS) {
            last_hop_ms = now;
            cur_channel = (cur_channel >= HOP_CHANNEL_MAX) ? HOP_CHANNEL_MIN : cur_channel + 1;
            wifi_set_channel(cur_channel);
        }
        return;
    }
    if ((uint32_t)(now - last_seen_ms) > LOST_TIMEOUT_MS) {
        stuntCancel();
        stopMotors();
        strncpy(drive_dir, "stop", sizeof(drive_dir) - 1);
        drive_dir[sizeof(drive_dir) - 1] = '\0';
        drive_end_ms = 0;
        locked = false;
        last_hop_ms = now - HOP_INTERVAL_MS;
        LOGF("[信道] 与主控失联（>%ums），已停车并重新扫描\n", (unsigned)LOST_TIMEOUT_MS);
    }
}

static void driveTick() {
    uint32_t now = millis();
    if (!stunt_active && strcmp(drive_dir, "stop") != 0) {
        bool expired = drive_end_ms != 0 && (int32_t)(now - drive_end_ms) >= 0;
        bool watchdog = (uint32_t)(now - last_drive_ms) > DRIVE_WATCHDOG_MS;
        if (expired || watchdog) {
            stopMotors();
            strncpy(drive_dir, "stop", sizeof(drive_dir) - 1);
            drive_dir[sizeof(drive_dir) - 1] = '\0';
            drive_end_ms = 0;
            LOGF("[驱动] 自动停车（%s）\n", expired ? "duration 到期" : "看门狗超时");
            queueEvt("drive", "stop");
        }
    }
    if ((uint32_t)(now - last_seen_ms) > LOST_TIMEOUT_MS) {
        stuntCancel();
        stopMotors();
        strncpy(drive_dir, "stop", sizeof(drive_dir) - 1);
        drive_dir[sizeof(drive_dir) - 1] = '\0';
        drive_end_ms = 0;
    }
}

static void reportTick() {
    uint32_t now = millis();
    if (!locked) {
        return;
    }
    if (report_due && (uint32_t)(now - last_report_ms) >= INFO_REPORT_MIN_MS) {
        report_due = false;
        last_report_ms = now;
        sendPlain();
        sendInfo();
    }
}

static void hbTick() {
    uint32_t now = millis();
    if (locked && (uint32_t)(now - hb_ms) >= HB_PERIOD_MS) {
        hb_ms = now;
        queueEvt("hb", "1");
    }
}

void setup() {
    Serial.begin(LOG_BAUD);
    Serial.setDebugOutput(false);
    LOGF("\n[启动] ==== 节点 %d（%s）上电 ====\n", NODE_ID, NODE_NAME);

    pinMode(PIN_MOTOR_A_SPEED, OUTPUT);
    pinMode(PIN_MOTOR_A_DIR, OUTPUT);
    pinMode(PIN_MOTOR_B_SPEED, OUTPUT);
    pinMode(PIN_MOTOR_B_DIR, OUTPUT);
    pinMode(PIN_LIGHT, OUTPUT);
    digitalWrite(PIN_LIGHT, LOW);
    analogWriteRange(255);
    analogWriteFreq(1000);
    stopMotors();

    loadServoHome();
    servo.attach(PIN_SERVO, 500, 2500);
    servo.write(servo_home);
    servo_angle = servo_home;
    LOGF("[启动] 舵机回正=%d 当前=%d\n", servo_home, servo_angle);

    WiFi.persistent(false);
    WiFi.mode(WIFI_STA);
    WiFi.disconnect();
    WiFi.setAutoConnect(false);
    WiFi.setAutoReconnect(false);
    WiFi.setSleepMode(WIFI_NONE_SLEEP);
    wifi_set_channel(cur_channel);
    LOGF("[信道] 本机MAC=%s 扫描信道 %d..%d 已连路由器=%d 当前信道=%u\n",
        WiFi.macAddress().c_str(), HOP_CHANNEL_MIN, HOP_CHANNEL_MAX,
        WiFi.isConnected() ? 1 : 0, cur_channel);

    if (esp_now_init() != 0) {
        LOGF("[信道] ESP-NOW 初始化失败，重启\n");
        delay(1000);
        ESP.restart();
    }
    esp_now_set_self_role(ESP_NOW_ROLE_COMBO);
    esp_now_register_recv_cb(onRecvCb);

    for (int i = 0; i < TXQ_SIZE; i++) {
        txq[i].used = false;
    }
    last_seen_ms = millis();
    last_hop_ms = millis();
    hb_ms = millis();
}

void loop() {
    if (servo_home_dirty) {
        servo_home_dirty = false;
        saveServoHome();
    }
    hopTick();
    txTick();
    reportTick();
    hbTick();
    stuntTick();
    driveTick();
}
