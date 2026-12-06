/*
 * 节点 4「厨房」：MQ-2 烟雾/可燃气 + 火焰传感器（只监测、只播报）
 *
 * 这个文件是节点 4 的全部硬件相关代码：引脚、阈值、状态、采样 tick。
 * 主文件 EspNowNode.ino 只在 NODE_ID == 4 时 #include 它，并保留两处钩子调用：
 *   setup()  → kitchenSetup()   （引脚/ADC 初始化）
 *   loop()   → kitchenTick()    （燃气 + 火焰采样）
 * 能力表（smoke / flame）仍在主文件里 —— 那是"节点自描述"的统一入口。
 *
 * 依赖主文件已经提供的符号（本文件不重复实现）：
 *   NODE_ID、LOGF()、queueEvt()、queueSay()
 * queueEvt / queueSay 在主文件里定义得比本文件晚（在「上行发送」段），
 * 所以这里先声明它们的原型。
 *
 * 硬件要点（详见 README「节点 4」一节）：
 *   - MQ-2 必须用 5V 供电（加热丝按 5V 标定），DO/AO 都是 5V 域，
 *     必须各自串 1kΩ + 对地 2kΩ 分压后再进 GPIO（≈3.33V）；
 *   - 火焰模块用 3.3V 供电，DO/AO 直连，省掉分压；
 *   - 模拟量只能用 ADC1（GPIO1~GPIO10）：S3 的 ADC2 在 WiFi 打开时不可用，
 *     而本节点全程跑 ESP-NOW（射频常开）。
 */

#ifndef NODE4_KITCHEN_H
#define NODE4_KITCHEN_H

#include <Arduino.h>

// ============================ 现场可调参数 ============================

// 采样周期：燃气看趋势（200ms 足够，MQ-2 响应本身以秒计）；火焰要抓边沿（50ms）
#define GAS_PERIOD_MS 200
#define FLAME_PERIOD_MS 50

// 极性（两个模块都是 LM393 比较器输出）：1 = 低电平 = 超阈值 / 检测到火焰。
// 现象相反（干净空气也报警、没火也说有火）时把对应的一行取反。
#define GAS_ACTIVE_LOW 1
#define FLAME_ACTIVE_LOW 1

// MQ-2 必须预热：上电后读数会一路往下漂，约 3 分钟才稳。
// 预热期只上报不告警，否则每次上电都误报一次。
#define GAS_WARMUP_MS 180000

// 告警迟滞（浓度 0=清洁空气 100=浓）：≥GAS_TRIGGER 报警，≤GAS_RELEASE 才解除
#define GAS_TRIGGER 60
#define GAS_RELEASE 40

// 满量程标定：干净空气基线之上再升高多少 mV 记作浓度 100。
// AO 经 1k/2k 分压后引脚电压是模块输出的 2/3；打火机放气靠近时升幅约 1~2V（分压后 0.7~1.3V），
// 取 1500mV 既够灵敏，又不至于一点扰动就顶到 100。
#define GAS_FULL_SCALE_MV 1500

// 浓度上报降频：变化 ≥5 或 10 秒保活（同 dist 的思路，避免占满 2.4G）
#define SMOKE_REPORT_DELTA 5
#define SMOKE_REPORT_KEEPALIVE_MS 10000

// 告警持续存在时的重复提醒周期。安全事件不能"喊一次就再也不吭声"：
// 第一次的 say 可能丢包、主控可能正在说话/重启，一直有烟一直有火却静默是最危险的。
// 必须大于主控 Announce 的 10 秒同节点同音频冷却，否则会被主控直接丢掉。
#define ALARM_REPEAT_MS 30000
// 火焰状态保活：只在边沿上报的话，那条报文一丢主控就永远以为"没火"
#define FLAME_REPORT_KEEPALIVE_MS 10000

// ---- 引脚（全部用 ESP32-S3 开发板右排；AO 仍必须 ADC1）----
// GAS_DO / FLAME_DO 用右排数字脚 39/38；GAS_AO / FLAME_AO 用右排的 ADC1 脚 1/2。
#define PIN_GAS_DO 39
#define PIN_GAS_AO 1
#define PIN_FLAME_DO 38
#define PIN_FLAME_AO 2   // 火焰强度模拟量（预留：固件只用 DO 判有无明火）

// ---- 本地报警硬件（可选，不插也不影响传感器）----
// 两个轻触按钮：另一端接 GND，按下 = 拉低（内部上拉）。模拟与传感器检测完全同一条报警链路。
// 蜂鸣器：2 脚，VCC 接 3V3、另一脚接 GPIO42。
#define PIN_BTN_SMOKE 40      // 轻触按钮：模拟烟雾异常
#define PIN_BTN_FLAME 41      // 轻触按钮：模拟火焰异常
#define PIN_BUZZER 42         // 2 脚蜂鸣器（必须经 NPN 三极管驱动，见 README）
#define BUZZER_ACTIVE 1       // 1 = 有源蜂鸣器（高电平就响）；0 = 无源（用 tone() 输出 2kHz）
#define BTN_DEBOUNCE_MS 50    // 按钮去抖（松开后才能再次触发）
// 报警音用**断续节拍**（“滴 滴 滴”）而不是一声长鸣：
// ① 长鸣在嘈杂厨房里容易被当成抽油烟机/故障音，断续声辨识度高得多；
// ② 有源蜂鸣器长鸣会把电流和温升一直挂着；
// 10 声 ×（响 180ms + 停 120ms）≈ 3 秒后自停，不持续扰民。
#define BUZZER_BEEP_ON_MS 180
#define BUZZER_BEEP_OFF_MS 120
#define BUZZER_BEEP_COUNT 10

// ============================== 运行状态 ==============================

static int smoke_level = 0;           // 0..100：相对干净空气基线的浓度（EMA 平滑后）
static int last_smoke = -1;           // 上次上报的浓度（-1 = 还没报过）
static uint32_t last_smoke_ms = 0;    // 上次上报时刻（保活周期用）
static bool smoke_alarm = false;      // 告警迟滞状态（true = 已报警）
static int gas_base_mv = 0;           // 预热期建立的干净空气基线（mV，预热结束后冻结）
static bool smoke_ema_ready = false;  // 浓度 EMA 是否已用首个样本初始化
static bool gas_warmed = false;       // 预热是否已结束（用标记而非 millis() < GAS_WARMUP_MS：
                                      // 后者在 millis 回绕（约 49 天）后会重新“预热”一次）
static uint32_t gas_ms = 0;
static uint32_t gas_warm_log_ms = 0;  // “预热中”日志限频
static int last_flame = -1;           // 上次火焰状态（-1 = 上电首帧还没读到）
static uint32_t flame_ms = 0;
static uint32_t last_flame_report_ms = 0;   // 上次上报火焰状态（保活用）
static uint32_t gas_do_warn_ms = 0;         // “DO 异常”提示限频
static uint32_t last_smoke_alarm_ms = 0;    // 上次“烟雾告警”提醒时刻（重复提醒用）
static uint32_t last_flame_alarm_ms = 0;    // 上次“火焰告警”提醒时刻

// 本地报警硬件状态
static bool buzzer_on = false;        // 蜂鸣器此刻是否在响
static int buzzer_left = 0;           // 本轮还剩几声没叫
static uint32_t buzzer_next_ms = 0;   // 下一次开/关的时刻（节拍由 buzzerTick 推）
static bool btn_smoke_down = false;   // 按钮当前是否按住（用于只取下降沿）
static bool btn_flame_down = false;
static uint32_t btn_smoke_ms = 0;     // 上次触发时刻（去抖）
static uint32_t btn_flame_ms = 0;

// 依赖主文件（定义在本文件之后，先声明原型）
static void queueEvt(const char* name, const char* arg);
static void queueSay(const char* name);

// ===================== 本地报警（蜂鸣器 + 两个模拟按钮）=====================

static void buzzerSound() {
#if BUZZER_ACTIVE
    digitalWrite(PIN_BUZZER, HIGH);   // 有源：给高电平就响（经 NPN 低边开关驱动）
#else
    tone(PIN_BUZZER, 2000);           // 无源：靠方波驱动
#endif
    buzzer_on = true;
}

static void buzzerSilence() {
#if BUZZER_ACTIVE
    digitalWrite(PIN_BUZZER, LOW);
#else
    noTone(PIN_BUZZER);
#endif
    buzzer_on = false;
}

// 触发一轮报警音：只登记“要叫几声”，真正的开关节奏交给 buzzerTick。
// 报警期间再次触发（如 30 秒重复提醒）会重新从第一声开始，不会叠加。
static void buzzerBeep() {
    buzzer_left = BUZZER_BEEP_COUNT;
    buzzer_next_ms = millis();   // 立刻叫第一声
}

static void buzzerTick() {
    if (buzzer_left <= 0) {
        return;
    }
    if ((int32_t)(millis() - buzzer_next_ms) < 0) {
        return;   // 没到下一个翻转点
    }
    if (buzzer_on) {
        buzzerSilence();
        buzzer_left--;                                  // 一声叫完
        buzzer_next_ms = millis() + BUZZER_BEEP_OFF_MS;
    } else {
        buzzerSound();
        buzzer_next_ms = millis() + BUZZER_BEEP_ON_MS;
    }
}

// 模拟按钮：与真实传感器走完全相同的链路（queueEvt 上报 + queueSay 播报 + 蜂鸣器），
// 只多一步“假装检测到了”。用于没接传感器时演示/验证主控的报警与钉钉推送。
static void fireSimulatedAlarm(const char* evt_name, const char* evt_value) {
    LOGF("[按钮] 模拟 %s 报警\n", evt_name);
    queueEvt(evt_name, evt_value);
    queueSay(evt_name);
    buzzerBeep();
}

static void buttonTick() {
    uint32_t now = millis();
    bool smoke_down = (digitalRead(PIN_BTN_SMOKE) == LOW);   // 按下 = 拉低（INPUT_PULLUP）
    if (smoke_down && !btn_smoke_down && (now - btn_smoke_ms) >= BTN_DEBOUNCE_MS) {
        btn_smoke_ms = now;
        fireSimulatedAlarm("smoke", "99");   // 浓度报 99（满量程），与真实告警的语义一致
    }
    btn_smoke_down = smoke_down;

    bool flame_down = (digitalRead(PIN_BTN_FLAME) == LOW);
    if (flame_down && !btn_flame_down && (now - btn_flame_ms) >= BTN_DEBOUNCE_MS) {
        btn_flame_ms = now;
        fireSimulatedAlarm("flame", "1");
    }
    btn_flame_down = flame_down;
}

// ===================== 能力处理函数（动作 → 结果文本）=====================

// 只返回缓存值、不在 handler 里重新采样：AI 追问时要立刻回答，不能阻塞命令回执
static bool capSmokeRead(const char* action, const char* args, char* out, size_t out_len) {
    (void)args;
    if (strcmp(action, "read") != 0) {
        return false;
    }
    snprintf(out, out_len, "%d", smoke_level);
    return true;
}

static bool capFlameRead(const char* action, const char* args, char* out, size_t out_len) {
    (void)args;
    if (strcmp(action, "read") != 0 || last_flame < 0) {
        return false;
    }
    snprintf(out, out_len, "%d", last_flame);
    return true;
}

// ============================== 传感器 tick ==============================

// 读一次引脚真实电平（HIGH/LOW），仅用于日志：能一眼看出分压/接线是否正常
static int readGasDoRaw() {
    return digitalRead(PIN_GAS_DO);
}

static void gasTick() {
    if (millis() - gas_ms < GAS_PERIOD_MS) {
        return;
    }
    gas_ms = millis();

    const int mv = static_cast<int>(analogReadMilliVolts(PIN_GAS_AO));
    if (!gas_warmed && millis() >= GAS_WARMUP_MS) {
        gas_warmed = true;
    }
    const bool warm = !gas_warmed;
    const int do_raw = readGasDoRaw();
#if GAS_ACTIVE_LOW
    const bool do_triggered = (do_raw == LOW);
#else
    const bool do_triggered = (do_raw == HIGH);
#endif

    // 基线：AO 的绝对电压会随温湿度/老化/供电漂移，“浓度”只能相对干净空气看。
    // 预热期读数本身还在一路往下漂，所以用很慢的 EMA（64 拍 ≈ 13 秒）跟着它走；
    // 预热一结束就冻结 —— 否则真报警时基线被抬高，浓度会被自己抹平。
    if (warm) {
        gas_base_mv = (gas_base_mv == 0) ? mv : (gas_base_mv * 63 + mv) / 64;
    }

    // 相对浓度 0..100，再用 EMA 平滑（原始信号有毛刺，直接上报会让 AI 看到锯齿）
    int conc = 0;
    if (gas_base_mv > 0) {
        int delta = mv - gas_base_mv;
        if (delta < 0) {
            delta = 0;
        }
        conc = delta * 100 / GAS_FULL_SCALE_MV;
        if (conc > 100) {
            conc = 100;
        }
    }
    if (!smoke_ema_ready) {
        smoke_level = conc;
        smoke_ema_ready = true;
    } else {
        smoke_level = (smoke_level * 3 + conc) / 4;
    }

    // 预热进度（限频 30 秒）：现场据此知道“没报警不是坏了，是还没热稳”
    if (warm && (gas_warm_log_ms == 0 || millis() - gas_warm_log_ms >= 30000)) {
        gas_warm_log_ms = millis();
        LOGF("[燃气] 预热中（剩 %u 秒），只上报不告警\n",
             (unsigned)((GAS_WARMUP_MS - millis()) / 1000));
    }

    // 上报：预热期也报（只是不告警）；变化 ≥5 或 10 秒保活才发，避免占满 2.4G
    if (last_smoke < 0 || abs(smoke_level - last_smoke) >= SMOKE_REPORT_DELTA ||
        millis() - last_smoke_ms >= SMOKE_REPORT_KEEPALIVE_MS) {
        char arg[8];
        snprintf(arg, sizeof(arg), "%d", smoke_level);
        queueEvt("smoke", arg);
        last_smoke = smoke_level;
        last_smoke_ms = millis();
        if (!warm) {
            LOGF("[燃气] 浓度 %d（DO=%s）\n", smoke_level, do_raw ? "HIGH" : "LOW");
        }
    }

    // 报警：DO（电位器阈值）与浓度阈值是两套判据，取“或”，但 DO 必须和浓度互相印证。
    // 真漏气时 AO 一定跟着涨；如果 DO 一直是 LOW 而浓度几乎为 0，那不是漏气，而是
    // 电位器拧太灵敏 / DO 没接到模块 / 模块没供电（悬空或常低）。仅凭 DO 就报警的话，
    // 现象就是“浓度 0 却每 30 秒播一次厨房燃气泄漏”，而且怎么换模块都停不下来。
    // 所以只在浓度已经上来（>= 触发线的一半）时才采纳 DO 的“超标”判定。
    int eff = smoke_level;
    const bool do_trusted = do_triggered && smoke_level >= (GAS_TRIGGER / 2);
    if (do_trusted && eff < GAS_TRIGGER) {
        eff = GAS_TRIGGER;   // 电位器已报、浓度还不够：按触发线算，避免绕过告警
    }
    // DO 触发但浓度极低 → 限频提示一次，指明是接线/电位器问题（不是漏气）
    if (do_triggered && !do_trusted && (millis() - gas_do_warn_ms >= 30000)) {
        gas_do_warn_ms = millis();
        LOGF("[燃气] DO 持续为低但浓度仅 %d（AO=%d mV 基线=%d mV），已忽略 —— 查电位器是否过灵敏/DO 是否接到 GPIO%d\n",
             smoke_level, mv, gas_base_mv, PIN_GAS_DO);
    }
    if (!warm) {
        if (!smoke_alarm && eff >= GAS_TRIGGER) {
            smoke_alarm = true;
            last_smoke_alarm_ms = millis();
            LOGF("[燃气] 浓度 %d（DO=%s）超过阈值，报警\n", smoke_level, do_raw ? "HIGH" : "LOW");
            buzzerBeep();
            queueSay("smoke");   // 主控播 smoke.mp3；同一 (节点,名字) 有 10 秒冷却
        } else if (smoke_alarm && eff <= GAS_RELEASE) {
            smoke_alarm = false;
            LOGF("[燃气] 浓度回落到 %d（DO=%s），告警解除\n", smoke_level,
                 do_raw ? "HIGH" : "LOW");
            // 解除要上报：钉钉那边“报警后一直没下文”最难受，恢复通知能让家人放心。
            // 走 evt 通道（主控只推钉钉、不播报），见主控 OnHomeEvent 的 clear 特判。
            queueEvt("clear", "smoke");
        } else if (smoke_alarm && (millis() - last_smoke_alarm_ms) >= ALARM_REPEAT_MS) {
            // 一直超标就一直提醒：第一次的播报可能丢包或主控正忙，静默才是最危险的
            last_smoke_alarm_ms = millis();
            LOGF("[燃气] 仍在报警（浓度 %d），重复提醒\n", smoke_level);
            buzzerBeep();
            queueSay("smoke");
        }
    }
}

static int readFlameDoRaw() {
    return digitalRead(PIN_FLAME_DO);
}

// 归一化：1 = 检测到火焰；极性由 FLAME_ACTIVE_LOW 决定
static int readFlame() {
#if FLAME_ACTIVE_LOW
    return (readFlameDoRaw() == LOW) ? 1 : 0;
#else
    return (readFlameDoRaw() == HIGH) ? 1 : 0;
#endif
}

// 与主文件的 laserTick 同一套写法：去抖 + 只在边沿上报/播报 + 上电首帧只记录
static void flameTick() {
    if (millis() - flame_ms < FLAME_PERIOD_MS) {
        return;
    }
    flame_ms = millis();
    int v = readFlame();
    if (v == last_flame) {
        // 状态没变：明火还在就一直每 FLAME_REPORT_KEEPALIVE_MS 重报状态（丢一条不等于没火），
        // 并且每 ALARM_REPEAT_MS 再喊一次，不能只喊一声就静默。
        if (v == 1) {
            if ((millis() - last_flame_report_ms) >= FLAME_REPORT_KEEPALIVE_MS) {
                last_flame_report_ms = millis();
                queueEvt("flame", "1");
            }
            if ((millis() - last_flame_alarm_ms) >= ALARM_REPEAT_MS) {
                last_flame_alarm_ms = millis();
                LOGF("[火焰] 仍有明火，重复提醒\n");
                buzzerBeep();
                queueSay("flame");
            }
        }
        return;
    }
    delay(2);
    if (readFlame() != v) {
        return;   // 两次读数不一致：当作抖动，丢弃
    }

    // 上电首帧只记录不播报：否则模块前本来就点着火/有阳光直射时会误播一次
    bool first_read = (last_flame < 0);
    last_flame = v;
    if (first_read) {
        last_flame_report_ms = millis();   // 首帧只记录不播，但计时起点要设置，避免立刻触发保活重报
        LOGF("[火焰] 上电首帧：%s（引脚=%s）\n", v ? "检测到火焰" : "无火焰",
             readFlameDoRaw() ? "HIGH" : "LOW");
        return;
    }
    LOGF("[火焰] %s（引脚=%s）\n", v ? "检测到火焰" : "无火焰",
         readFlameDoRaw() ? "HIGH" : "LOW");
    queueEvt("flame", v ? "1" : "0");
    last_flame_report_ms = millis();
    if (v == 0) {
        queueEvt("clear", "flame");   // 明火熄灭：发恢复通知（只推钉钉，不播报）
    }
    if (v == 1) {
        last_flame_alarm_ms = millis();
        buzzerBeep();
        queueSay("flame");   // “检测到明火”这个边沿播报一次，之后靠周期重复提醒
    }
}

// ===================== 主文件 setup() / loop() 的钩子 =====================

static void kitchenSetup() {
    // 两个模块的 DO 都是数字输出；模拟量只用 MQ-2 那一路（火焰只用 DO 判有无）。
    // AO 显式指定 11db 衰减（约 0~3.1V 量程，与默认值一致，写出来是为了让看接线的人一眼看到量程）。
    // 必须开内部上拉：MQ-2 / 火焰模块都是"低电平 = 触发"，
    // 一旦 DO 没接好/模块没供电，悬空引脚会被读成 LOW → 固件直接当成"一直有燃气/明火"，
    // 于是每 30 秒重复报警（现象：没触发却一直播厨房燃气泄漏）。
    // 模块 DO 是推挽输出，接好时上拉不起作用，不影响正常读数。
    pinMode(PIN_GAS_DO, INPUT_PULLUP);
    pinMode(PIN_FLAME_DO, INPUT_PULLUP);
    analogSetPinAttenuation(PIN_GAS_AO, ADC_11db);

    // 本地报警硬件：两个按钮接 GND（内部上拉，按下为低），蜂鸣器默认静音
    pinMode(PIN_BTN_SMOKE, INPUT_PULLUP);
    pinMode(PIN_BTN_FLAME, INPUT_PULLUP);
    pinMode(PIN_BUZZER, OUTPUT);
    buzzerSilence();
}

static void kitchenTick() {
    gasTick();
    flameTick();
    buttonTick();   // 模拟按钮：点一下就报警（与传感器同一条链路）
    buzzerTick();   // 报警声响够时间后自停
}

#endif   // NODE4_KITCHEN_H
