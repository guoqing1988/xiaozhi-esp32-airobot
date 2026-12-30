"""ESP8266 ESP-NOW 小车底座固件源码约定测试。

对应实现：main/boards/bread-compact-wifi-s3cam-airobot/arduino/EspNowCar/EspNowCar.ino
设计文档：docs/superpowers/specs/2026-12-19-espnow-car-base-design.md
真机验证仍需烧录后手动测试（电机转向/舵机角度/看门狗停车等）。
"""

import os
import re
import unittest

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BOARD_DIR = os.path.join(REPO_ROOT, "main", "boards", "bread-compact-wifi-s3cam-airobot")
CAR_INO = os.path.join(BOARD_DIR, "arduino", "EspNowCar", "EspNowCar.ino")


def read(path: str) -> str:
    with open(path, encoding="utf-8") as f:
        return f.read()


class TestEspNowCarFirmware(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not os.path.exists(CAR_INO):
            raise AssertionError("缺少固件文件：%s" % CAR_INO)
        cls.ino = read(CAR_INO)

    def test_identity_and_plaintext_only(self):
        self.assertRegex(self.ino, r"#define\s+NODE_ID\s+5")
        self.assertIn("小车底座", self.ino)
        for bad in ("kLmk", "esp_now_set_pmk", "ESP_NOW_Peer", "ESP32_NOW.h"):
            self.assertNotIn(bad, self.ino, "ESP8266 明文节点不得引用加密/ESP32 专属 API：%s" % bad)
        self.assertRegex(self.ino, r"#define\s+NODE_NAME\s+\"小车底座\"")

    def test_constants(self):
        self.assertRegex(self.ino, r"#define\s+DRIVE_WATCHDOG_MS\s+1500")
        self.assertRegex(self.ino, r"#define\s+LOST_TIMEOUT_MS\s+3000")
        self.assertRegex(self.ino, r"#define\s+HB_PERIOD_MS\s+5000")
        self.assertRegex(self.ino, r"#define\s+EVENT_RESEND\s+3")
        self.assertRegex(self.ino, r"#define\s+RESEND_GAP_MS\s+150")
        self.assertRegex(self.ino, r"#define\s+HOP_INTERVAL_MS\s+500")
        self.assertRegex(self.ino, r"#define\s+HOP_CHANNEL_MIN\s+1")
        self.assertRegex(self.ino, r"#define\s+HOP_CHANNEL_MAX\s+13")
        self.assertRegex(self.ino, r"#define\s+SERVO_HOME_DEG\s+82")

    def test_pins(self):
        # 迷你 L298N 无 ENA/ENB：IN1..IN4 四线，PWM 直接写在 IN 口上
        for name, pin in (
            ("PIN_MOTOR_A_SPEED", 5), ("PIN_MOTOR_A_DIR", 4),
            ("PIN_MOTOR_B_SPEED", 14), ("PIN_MOTOR_B_DIR", 12),
            ("PIN_SERVO", 2), ("PIN_LIGHT", 13),
        ):
            self.assertRegex(self.ino, r"#define\s+%s\s+%d\b" % (name, pin))
        self.assertNotIn("PIN_ENA", self.ino)
        self.assertNotIn("PIN_ENB", self.ino)

    def test_setmotor_symmetric_pwm(self):
        """迷你 L298N 单路驱动：正/反转必须对称（左转/右转速度不一样的真机 bug）。

        旧实现反转用「方向脚 HIGH + 另一脚 255-|speed|」，非驱动期是刹车；
        正转是非驱动期悬空；两者电气行为不同 → 左/右转手感与速度不同。
        新实现：正转 IN1=PWM、IN2=0；反转 IN1=0、IN2=PWM。
        """
        self.assertIn("static void setMotor(int speedpin, int dirpin, int speed)", self.ino)
        idx = self.ino.find("static void setMotor(")
        seg = self.ino[idx:idx + 700]
        self.assertIn("analogWrite(speedpin, speed)", seg)
        self.assertIn("analogWrite(dirpin, mag)", seg)
        self.assertIn("analogWrite(speedpin, 0)", seg)
        self.assertIn("analogWrite(dirpin, 0)", seg)
        self.assertNotIn("255 + speed", seg, "旧的 255+speed 反转实现不对称，禁止回退")
        self.assertNotIn("digitalWrite(dirpin, HIGH)", seg)
        self.assertIn("setMotor(PIN_MOTOR_A_SPEED, PIN_MOTOR_A_DIR", self.ino)
        self.assertIn("setMotor(PIN_MOTOR_B_SPEED, PIN_MOTOR_B_DIR", self.ino)

    def test_protocol_plain_and_info(self):
        self.assertIn("@n%d plain", self.ino)
        # info 能力表包含 drive 与 servo
        self.assertIn('"drive', self.ino)
        self.assertIn('"servo', self.ino)
        self.assertIn("snprintf", self.ino)
        self.assertRegex(self.ino, r"200")
        # 收包必须补 '\0'
        self.assertIn("text[len] = '\\0'", self.ino)
        # 序号去重
        self.assertIn("last_seq", self.ino)
        self.assertIn("last_reply", self.ino)
        self.assertIn("ESP_NOW_ROLE_COMBO", self.ino)
        self.assertIn("esp_now_register_recv_cb", self.ino)

    def test_actions_and_watchdog(self):
        for act in ("forward", "back", "left", "right", "stop", "speed"):
            self.assertIn('"%s"' % act, self.ino)
        for act in ("set", "home", "home_set"):
            self.assertIn('"%s"' % act, self.ino)
        for act in ("yaotou", "shandian", "zhuanquan", "sxzw", "diaotou"):
            self.assertIn('"%s"' % act, self.ino, "缺少特技动作 %s" % act)
        self.assertIn('"stunt:', self.ino, "info 能力表必须自描述 stunt")
        self.assertIn("capStunt", self.ino)
        # 开灯/关灯（单针脚灯；AI self.uno.teji 的 6/7 映射到 light 能力）
        self.assertIn('"light:', self.ino, "info 能力表必须自描述 light")
        self.assertIn("capLight", self.ino)
        for act in ("on", "off", "read"):
            self.assertIn('"%s"' % act, self.ino)
        self.assertIn("PIN_LIGHT, OUTPUT", self.ino)
        self.assertIn("stopMotors", self.ino)
        # 看门狗与失联分支必须调用停车
        idx = self.ino.find("driveTick")
        self.assertGreater(idx, -1)
        seg = self.ino[idx:idx + 1500]
        self.assertIn("stopMotors()", seg)
        self.assertIn("LOST_TIMEOUT_MS", self.ino)
        self.assertIn("DRIVE_WATCHDOG_MS", self.ino)

    def test_stunt_is_nonblocking_and_cancelled(self):
        """车端特技必须是非阻塞时间轴（loop 推进），不能 delay 阻塞收包/心跳。"""
        idx = self.ino.find("static void stuntTick()")
        self.assertGreater(idx, -1, "缺少 stuntTick")
        seg = self.ino[idx:idx + 600]
        self.assertIn("millis()", seg)
        self.assertNotIn("delay(", seg)
        self.assertIn("stuntTick();", self.ino)
        # 新 drive 命令 / 失联 必须取消特技（否则特技时间轴会覆盖用户操作）
        self.assertIn("stuntCancel()", self.ino)
        drive_idx = self.ino.find("static bool capDrive(")
        self.assertIn("stuntCancel()", self.ino[drive_idx:drive_idx + 500])

    def test_servo_home_eeprom_write_deferred_to_loop(self):
        """回正值要存到车端本地(EEPROM)，且 flash 写入必须在 loop，不在 ESP-NOW 回调里。"""
        idx = self.ino.find('if (strcmp(action, "home_set") == 0)')
        self.assertGreater(idx, -1)
        seg = self.ino[idx:idx + 400]
        self.assertIn("servo_home_dirty = true", seg)
        self.assertNotIn("saveServoHome()", seg, "回调在 WiFi 任务，禁直接写 EEPROM")
        loop_idx = self.ino.find("void loop()")
        self.assertGreater(loop_idx, -1)
        loop_seg = self.ino[loop_idx:loop_idx + 400]
        self.assertIn("servo_home_dirty", loop_seg)
        self.assertIn("saveServoHome()", loop_seg)


if __name__ == "__main__":
    unittest.main()
