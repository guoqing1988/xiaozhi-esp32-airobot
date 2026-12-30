"""测试主控「当前启用底座」路由：指令翻译、切换停车、AI 工具映射、未启用拦截。

对应实现：
  - C++ main/boards/bread-compact-wifi-s3cam-airobot/base_router.h/.cc
        的 BaseRouter（TranslateCarCommand/Send/SetActive/SendCarDrive/Json/CarStatusJson）
  - C++ main/boards/bread-compact-wifi-s3cam-airobot/compact_wifi_board_s3cam_airobot.cc
        的薄调用（base_.Bind/Load/Send/Active）与 AI 工具映射
  - C++ main/boards/bread-compact-wifi-s3cam-airobot/http_upload_server.h/.cc
        的 UnoWebApi.get_base/set_base 与 WS base_get/base_set

设计文档：docs/superpowers/specs/2026-12-19-espnow-car-base-design.md
真机验证仍需烧录后手动测试（见实现计划末尾的硬件验证清单）。
"""

import os
import re
import unittest

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BOARD_DIR = os.path.join(REPO_ROOT, "main", "boards", "bread-compact-wifi-s3cam-airobot")
BOARD_CC = os.path.join(BOARD_DIR, "compact_wifi_board_s3cam_airobot.cc")
ROUTER_H = os.path.join(BOARD_DIR, "base_router.h")
ROUTER_CC = os.path.join(BOARD_DIR, "base_router.cc")
UPLOAD_CC = os.path.join(BOARD_DIR, "http_upload_server.cc")
UPLOAD_H = os.path.join(BOARD_DIR, "http_upload_server.h")
WEB_INDEX = os.path.join(BOARD_DIR, "web", "index.html")
ESPNOW_CC = os.path.join(BOARD_DIR, "espnow_home.cc")


def read(path: str) -> str:
    with open(path, encoding="utf-8") as f:
        return f.read()


# 与板级 TranslateCarCommand 一致的规则复刻（用于固化翻译表）
CAR_TRANSLATIONS = {
    "drive-forward-180": "do drive forward 180",
    "drive-back-120": "do drive back 120",
    "drive-left-70": "do drive left 70",
    "drive-right-255": "do drive right 255",
    "drive-stop": "do drive stop",
    "speed-200": "do drive speed 200",
    "servo-90": "do servo set 90",
    "servo-home": "do servo home",
    "servo-home-set 90": "do servo home_set 90",
    "tj-yaotou": "do stunt yaotou",
    "tj-shandian": "do stunt shandian",
    "tj-zhuanquan": "do stunt zhuanquan",
    "tj-sxzw": "do stunt sxzw",
    "tj-diaotou": "do stunt diaotou",
    "tj-ledon": "do light on",
    "tj-ledoff": "do light off",
}

UNSUPPORTED = (
    "go-forward-10",
    "tj-unknown",
    "line-start",
    "diag 1 ping",
    "w2",
    "drive-forward",          # 缺少速度字段
    "servo-181",              # 角度越界（由前端/工具钳位，翻译层保守拒绝或钳位）
)


class TestCarTranslationTable(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.board = read(BOARD_CC) + "\n" + read(ROUTER_CC) + "\n" + read(ROUTER_H)
        cls.espnow = read(ESPNOW_CC)

    def test_translation_table_documented_in_source(self):
        """翻译表必须真的在板级实现里（逐条源码断言，避免只改测试不改实现）。"""
        # 方向映射：drive-<dir>-<spd> → do drive <dir> <spd>
        for direction in ("forward", "back", "left", "right"):
            self.assertIn('"%s"' % direction, self.board)
        for needle in (
            "TranslateCarCommand",
            "do drive ",
            "do servo ",
            "do stunt ",
            "drive-stop",
            "servo-home-set",
        ):
            self.assertIn(needle, self.board, "缺少小车指令翻译片段：%s" % needle)
        for act in ("yaotou", "shandian", "zhuanquan", "sxzw", "diaotou"):
            self.assertIn('"%s"' % act, self.board, "小车特技翻译缺少 %s" % act)
        for needle in ("do light on", "do light off", 'action_str = "ledon"', 'action_str = "ledoff"'):
            self.assertIn(needle, self.board, "小车开关灯翻译缺少 %s" % needle)

    def test_unsupported_actions_are_rejected(self):
        """巡线/诊断/旧 UNO 指令不能翻译成小车命令；特技只放行 5 个电机/舵机动作。"""
        idx = self.board.find("TranslateCarCommand(const char*")
        self.assertGreater(idx, -1)
        end = self.board.find("\n}", idx)
        seg = self.board[idx:end]
        for bad in ('go-', 'line-', 'diag'):
            self.assertNotIn('"%s' % bad, seg, "翻译函数不得支持 %s 前缀" % bad)
        self.assertIn('strncmp(cmd, "tj-", 3)', seg)
        # 开关灯（单针脚灯）：映射到 light 能力而不是未知动作
        self.assertIn('"ledon"', seg)
        self.assertIn('"ledoff"', seg)

    def test_servo_home_sync_and_online_replay(self):
        """回正值存 NVS 后：car 下发要回主任务（httpd 任务不能碰 ESP-NOW）；
        节点上线（online 事件）补发 NVS 值，避免车端 EEPROM 一直是旧值。"""
        idx = self.board.find("std::string SetServoHome")
        self.assertGreater(idx, -1)
        seg = self.board[idx:idx + 1400]
        self.assertIn('Settings settings("servo", true)', seg)
        self.assertIn('settings.SetInt("home", value)', seg)
        self.assertIn("base_.Active() == BaseKind::kCar", seg)
        self.assertIn("HasNode(BaseRouter::kCarNodeId)", seg)
        self.assertIn("Schedule(", seg)
        # 节点首次上线/离线重上：online 回调补发 NVS 回正角
        idx = self.board.find("void OnHomeEvent(")
        self.assertGreater(idx, -1)
        seg = self.board[idx:idx + 3000]
        self.assertIn('kind == "online"', seg)
        self.assertIn("servo-home-set", seg)
        # 传输层：info 报文在首次/离线重上时才能回调 online
        self.assertIn('callback_(node_id, "online"', self.espnow)
        self.assertIn("kOfflineMs", self.espnow)

    def test_car_debounce_matches_uno_semantics(self):
        """car 防抖：动作类 3s / 状态类 1s，命中续期并写网页日志（与 UNO 踩坑 15 一致）。"""
        idx = self.board.find("std::string BaseRouter::Send")
        self.assertGreater(idx, -1)
        seg = self.board[idx:idx + 1800]
        self.assertIn("if (debounce)", seg)
        self.assertIn('cmd.rfind("tj-", 0) == 0', seg)
        self.assertIn("3000000 : 1000000", seg)
        self.assertIn("last_us = now_us;", seg)
        self.assertIn('LogCaptureAppend("[UNO] ! @%s （重复调用已忽略）', seg)

    def test_ai_servo_home_uses_stored_value(self):
        """AI 说「回正」要按已存储的回正角，而不是写死 82°；设置回正角要写 NVS。"""
        self.assertIn('"self.uno.servo_home"', self.board)
        self.assertIn('"self.uno.servo_home_set"', self.board)
        idx = self.board.find('"self.uno.servo_home"')
        seg = self.board[idx:idx + 700]
        self.assertIn('"servo-home"', seg)
        self.assertIn("servo-home-set ", seg)
        idx = self.board.find('"self.uno.servo_home_set"')
        seg = self.board[idx:idx + 900]
        self.assertIn("SetServoHome(", seg, "设置回正角必须走 SetServoHome（写 NVS + 下发）")
        # 原 self.uno.servo 描述不得再引导 AI 写死 82° 回正
        self.assertIn("不要用本工具写死 82 度", self.board)


class TestBaseSwitchContracts(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.board = read(BOARD_CC)
        cls.router = read(ROUTER_CC)
        cls.route = cls.board + "\n" + cls.router + "\n" + read(ROUTER_H)
        cls.upload = read(UPLOAD_CC)
        cls.upload_h = read(UPLOAD_H)
        cls.espnow = read(ESPNOW_CC)

    def test_base_kind_and_nvs(self):
        self.assertIn("enum class BaseKind", self.route)
        self.assertRegex(self.route, r"kUno\s*=\s*0")
        self.assertRegex(self.route, r"kCar\s*=\s*1")
        self.assertIn("kCarNodeId = 5", self.route)
        self.assertIn('Settings settings("base"', self.route)
        self.assertIn('"active"', self.route)

    def test_board_stays_thin_and_uses_base_router(self):
        """板级主文件只做薄调用，大段路由/翻译逻辑在 base_router.cc。"""
        self.assertIn('#include "base_router.h"', self.board)
        self.assertIn("BaseRouter base_;", self.board)
        self.assertIn("return base_.Send(cmd, debounce);", self.board)
        self.assertIn("return base_.SetActive(kind);", self.board)
        self.assertIn("return base_.CarStatusJson();", self.board)
        self.assertIn("base_.Bind(", self.board)
        self.assertIn("base_.Load();", self.board)
        self.assertNotIn("bool BaseRouter::", self.board)
        self.assertIn("bool BaseRouter::TranslateCarCommand", self.router)
        self.assertIn("bool BaseRouter::SetActive", self.router)

    def test_send_base_command_routes_by_base(self):
        self.assertIn("std::string SendBaseCommand", self.board)
        self.assertIn("TranslateCarCommand", self.route)
        self.assertIn("SendTo(kCarNodeId, body)", self.router)
        self.assertIn("base_.Active()", self.board)
        # car 模式失败文本含“失败”（UnoSendResultJson 以是否含“失败”判 ok）
        self.assertIn("指令发送失败", self.router)

    def test_switch_stops_old_base(self):
        self.assertIn("bool SetActiveBase", self.board)
        idx = self.router.find("bool BaseRouter::SetActive(BaseKind kind)")
        self.assertGreater(idx, -1, "缺少 BaseRouter::SetActive")
        seg = self.router[idx:idx + 1500]
        self.assertIn('send_uno_("drive-stop", false)', seg, "切换前必须停旧底座(UNO)")
        self.assertIn('SendTo(kCarNodeId, "do drive stop")', seg, "切换前必须停旧底座(小车)")

    def test_ai_tool_mapping_in_car_mode(self):
        idx = self.board.find('"self.uno.action"')
        self.assertGreater(idx, -1)
        seg = self.board[idx:idx + 3500]
        for d in ("forward", "back", "left", "right", "stop"):
            self.assertIn('"%s"' % d, seg)
        self.assertIn("steps * 100", seg, "AI steps 需换算 duration_ms")
        self.assertIn("10000", seg, "duration_ms 上限 10000")
        # 平移/斜移与 line_follow 在 car 模式返回不支持（特技 1-5 与开关灯 6/7 已支持）
        self.assertIn("当前底座(ESP-NOW 小车)不支持", self.board)
        self.assertIn("当前底座(Arduino UNO)不支持开灯/关灯", self.board)

    def test_home_control_blocks_disabled_car_base(self):
        idx = self.board.find('"self.home.control"')
        self.assertGreater(idx, -1)
        seg = self.board[idx:idx + 3000]
        self.assertIn("BaseRouter::kCarNodeId", seg)
        self.assertIn("未启用小车底座", seg)

    def test_status_json_has_base_and_online(self):
        idx = self.board.find("std::string UnoStatusJson")
        self.assertGreater(idx, -1)
        seg = self.board[idx:idx + 1500]
        self.assertIn("base_.CarStatusJson()", seg)
        idx = self.router.find("std::string BaseRouter::CarStatusJson")
        self.assertGreater(idx, -1)
        seg = self.router[idx:idx + 2000]
        self.assertIn('"base"', seg)
        self.assertIn('"online"', seg)
        self.assertIn('"drive"', seg)
        self.assertIn('"servo"', seg)
        self.assertIn("kCarNodeId", seg)

    def test_ack_seq_matching_unchanged(self):
        """4Hz 目标态覆盖 pending：只有最新 seq 的 ok 才销账，旧 seq 不得误报成功。"""
        self.assertIn("seq == 0 || pend->seq == seq", self.espnow)

    def test_uno_web_api_has_base_switching(self):
        self.assertIn("get_base", self.upload_h)
        self.assertIn("set_base", self.upload_h)
        self.assertIn('strcmp(action, "base_get")', self.upload)
        self.assertIn('strcmp(action, "base_set")', self.upload)
        self.assertIn("invalid base", self.upload)
        self.assertIn(".get_base", self.board)
        self.assertIn(".set_base", self.board)
        self.assertIn("SetActiveBase", self.board)

    def test_web_drive_in_car_mode_uses_main_task(self):
        """web 回调在 httpd 任务：car 发送必须 Schedule 回主任务（ESP-NOW 传输层非线程安全）。"""
        idx = self.board.find(".send_drive = ");
        self.assertGreater(idx, -1)
        end = self.board.find(".get_status = ", idx)
        seg = self.board[idx:end]
        self.assertIn("base_.Active() == BaseKind::kCar", seg)
        self.assertIn("Schedule(", seg)
        self.assertIn("base_.Send(cmd, !is_drive_pulse)", seg)
        # active_ 为原子变量（httpd 任务读、主任务写）
        self.assertIn("std::atomic<BaseKind> active_", read(ROUTER_H))

    def test_no_new_esp_log_in_board_diff_guard(self):
        """主控 UART0 与下位机共用：新增路由代码不得用 ESP_LOG 打指令日志。"""
        # 允许现有 ESP_LOGI(TAG_ESPNOW...) 等，禁止在 SendBaseCommand 与 base_router.cc 中使用 ESP_LOG
        idx = self.board.find("std::string SendBaseCommand")
        self.assertGreater(idx, -1)
        end = self.board.find("\n    }", idx)
        seg = self.board[idx:end]
        self.assertNotIn("ESP_LOG", seg)
        self.assertNotIn("ESP_LOG", self.router)


if __name__ == "__main__":
    unittest.main()
