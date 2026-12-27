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
            ("PIN_SERVO", 2),
        ):
            self.assertRegex(self.ino, r"#define\s+%s\s+%d\b" % (name, pin))
        self.assertNotIn("PIN_ENA", self.ino)
        self.assertNotIn("PIN_ENB", self.ino)

    def test_setmotor_direct_pwm(self):
        """迷你 L298N 单路驱动：speed>0 正转 / <0 反转（255+speed）/ 0 停。"""
        self.assertIn("static void setMotor(int speedpin, int dirpin, int speed)", self.ino)
        idx = self.ino.find("static void setMotor(")
        seg = self.ino[idx:idx + 600]
        self.assertIn("digitalWrite(dirpin, LOW)", seg)
        self.assertIn("analogWrite(speedpin, speed)", seg)
        self.assertIn("digitalWrite(dirpin, HIGH)", seg)
        self.assertIn("analogWrite(speedpin, 255 + speed)", seg)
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
        self.assertIn("stopMotors", self.ino)
        # 看门狗与失联分支必须调用停车
        idx = self.ino.find("driveTick")
        self.assertGreater(idx, -1)
        seg = self.ino[idx:idx + 1500]
        self.assertIn("stopMotors()", seg)
        self.assertIn("LOST_TIMEOUT_MS", self.ino)
        self.assertIn("DRIVE_WATCHDOG_MS", self.ino)


if __name__ == "__main__":
    unittest.main()
