"""钉钉推送文案（按事件等级自动分档）的源码契约测试。

历史：曾做过「用户可编辑模板 + 占位符」方案，后来发现它解决不了真实问题——一条报警和
一条“有人经过”用同一套措辞本来就矛盾，能改的只是排版。于是改成**不可配置的三档文案**：
安全（带数值+行动提示）/ 恢复（只告知）/ 日常（一行带过）。

渲染跑在 ESP-IDF 环境里，host 测试无法直接编译执行，所以沿用本仓库做法：对源码做
**契约断言**——锁规则（分档依据、每档必含/必不含的要素、不再保留模板机制），不锁具体措辞。

真实链路（推送是否真的到手机）由 docs/07 的「真机验证要点」手工确认。
"""

import pathlib
import unittest

REPO = pathlib.Path(__file__).resolve().parents[2]
BOARD = REPO / "main/boards/bread-compact-wifi-s3cam-airobot"
HDR = BOARD / "dingtalk_notifier.h"
CC = BOARD / "dingtalk_notifier.cc"
BOARD_CC = BOARD / "compact_wifi_board_s3cam_airobot.cc"
NODE4 = BOARD / "arduino/EspNowNode/node4_kitchen.h"
WEB = BOARD / "web/index.html"


def read(path):
    return path.read_text(encoding="utf-8")


class EventClassTest(unittest.TestCase):
    """分档规则：决定文案详略的唯一依据。"""

    def setUp(self):
        self.cc = read(CC)
        self.hdr = read(HDR)

    def test_three_classes_declared(self):
        for name in ("kSafety", "kRecovery", "kDaily"):
            self.assertIn(name, self.hdr, "缺少事件档位 %s" % name)

    def test_recovery_detected_by_prefix(self):
        """clear_<原事件> 一律算恢复：新增传感器不用再往名单里加。"""
        body = self.cc.split("DingTalkNotifier::ClassifyEvent")[1].split("\n}")[0]
        self.assertIn('strncmp(event, "clear_", 6)', body)
        self.assertIn("EventClass::kRecovery", body)

    def test_safety_names_cover_kitchen(self):
        """smoke/flame 必须算安全事件（厨房节点的两个真实事件名）。"""
        blob = self.cc.split("kSafetyNames[]")[1].split("};")[0]
        for name in ('"smoke"', '"flame"'):
            self.assertIn(name, blob)
        self.assertIn("EventClass::kSafety", self.cc)

    def test_unknown_event_falls_back_to_daily(self):
        """未知事件按日常档：宁可少说，也别对一条普通事件喊“请立即撤离”。"""
        body = self.cc.split("DingTalkNotifier::ClassifyEvent")[1].split("\n}")[0]
        self.assertIn("return EventClass::kDaily;", body)


class MessageBodyTest(unittest.TestCase):
    """每档正文的必含 / 必不含要素。"""

    def setUp(self):
        body = read(CC).split("void DingTalkNotifier::NotifyEvent")[1]
        self.body = body.split("void DingTalkNotifier::NotifyAlarm")[0]

    def test_safety_includes_value_and_action(self):
        self.assertIn('"- 数值："', self.body, "安全事件必须带传感器数值")
        self.assertIn("请立即确认现场情况并撤离", self.body, "安全事件必须给行动提示")

    def test_recovery_has_no_alarm_wording(self):
        """恢复档不能出现“撤离/立即确认”这类词，否则半夜收到会被吓到。"""
        seg = self.body.split("EventClass::kRecovery")[1].split("}")[0]
        self.assertIn("已恢复正常", seg)
        self.assertNotIn("撤离", seg)
        self.assertNotIn("立即确认", seg)

    def test_daily_is_short(self):
        """日常档不拼设备 IP、不加提示语：一条“有人经过”不该长成一条告警。"""
        daily_seg = self.body.split("if (cls == EventClass::kSafety)")[0]
        self.assertNotIn("请立即", daily_seg)
        # 设备行只在安全档拼接
        self.assertEqual(self.body.count('"- 设备："'), 1)

    def test_value_only_for_safety(self):
        self.assertIn("cls == EventClass::kSafety && value != nullptr", self.body)

    def test_title_always_contains_keyword(self):
        """title 固定拼关键词（钉钉 310000 拒收的硬保障）。"""
        self.assertIn('std::string title = cfg.keyword + " · " + label;', self.body)
        self.assertIn("310000", self.body)


class NoTemplateMachineryTest(unittest.TestCase):
    """模板/占位符机制已移除：防止以后又加回一套“能改排版”的配置。"""

    def test_firmware_has_no_template_code(self):
        for src in (read(CC), read(HDR)):
            for token in ("kDefaultTemplate", "RenderTemplate", "kMaxTemplateLen", "ReplaceAll",
                          "{keyword}", "{count}"):
                self.assertNotIn(token, src, "模板机制残留：%s" % token)

    def test_json_has_no_template_field(self):
        self.assertNotIn('"tpl"', read(CC))
        self.assertNotIn('"tpl_default"', read(CC))

    def test_web_has_no_template_editor(self):
        web = read(WEB)
        for token in ("dtTpl", "payload.tpl", "TextEncoder", "占位符"):
            self.assertNotIn(token, web, "网页仍残留模板编辑：%s" % token)

    def test_web_explains_auto_classification(self):
        """页面上要有一句说明，否则用户会去找“模板在哪改”。"""
        web = read(WEB)
        self.assertIn("按事件等级自动分档", web)


class ClearEventTest(unittest.TestCase):
    """解除（恢复）通知：节点发 evt clear，主控只推钉钉不播报。"""

    def setUp(self):
        self.cc = read(CC)
        self.node4 = read(NODE4)
        self.board = read(BOARD_CC)

    def test_label_derived_from_base_event(self):
        body = self.cc.split("const char* DingTalkNotifier::EventLabel")[1].split("\n}")[0]
        self.assertIn('strncmp(event, "clear_", 6)', body)
        self.assertIn("已恢复", body)

    def test_node_reports_clear_on_recovery(self):
        """两个传感器都必须有解除上报：只报不解除 = 手机永远停在“正在漏气”。"""
        self.assertIn('queueEvt("clear", "smoke")', self.node4)
        self.assertIn('queueEvt("clear", "flame")', self.node4)

    def test_master_routes_clear_to_notify_only(self):
        """主控特判 evt clear：只 NotifyEvent（钉钉），绝不能走 Announce（半夜被自己吓醒）。"""
        body = self.board.split('kind == "evt" && name == "clear"')[1].split(
            "const char* EventValue")[0]
        self.assertIn('"clear_" + arg', body)
        self.assertIn("NotifyEvent", body)
        self.assertNotIn("Announce", body, "解除事件不得播报")
        self.assertNotIn("PlaySound", body, "解除事件不得播报")


if __name__ == "__main__":
    unittest.main()
