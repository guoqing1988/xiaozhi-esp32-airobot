"""钉钉推送模板（占位符方案）的源码契约测试。

固件侧的模板渲染跑在 ESP-IDF 环境里，host 测试无法直接编译执行，所以这里沿用
本仓库既有的做法：对源码做**契约断言**——只锁"规则本身"（占位符集合、默认模板、
解除事件派生、网页字段名），不锁具体文案措辞，避免一改文案就红一片。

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


class TemplateRenderTest(unittest.TestCase):
    """占位符集合与替换顺序。"""

    def setUp(self):
        self.cc = read(CC)
        self.hdr = read(HDR)

    def test_all_placeholders_are_replaced(self):
        """7 个占位符一个都不能漏：漏掉的会原样出现在推送里（用户会以为是变量名）。"""
        for ph in ("{keyword}", "{label}", "{value}", "{where}", "{time}", "{ip}", "{count}"):
            self.assertIn('ReplaceAll(out, "%s"' % ph, self.cc, "缺少占位符替换：%s" % ph)

    def test_unknown_placeholder_kept_as_is(self):
        """未知占位符原样保留：用户写错不该让整条消息失败，也不该被清成空白。"""
        self.assertIn("std::string out = tpl;", self.cc)
        self.assertNotIn("erase(", self.cc.split("RenderTemplate")[1][:800])

    def test_default_template_has_core_fields(self):
        """内置默认模板必须含关键词/事件名/位置：这三项缺一项，手机上看不出是哪台设备的什么事。"""
        tpl = self.hdr.split("kDefaultTemplate")[1].split(";")[0]
        for ph in ("{keyword}", "{label}", "{where}", "{time}", "{ip}"):
            self.assertIn(ph, tpl, "默认模板缺少 %s" % ph)

    def test_title_always_contains_keyword(self):
        """title 固定拼关键词（钉钉 310000 拒收的硬保障），不能交给用户模板决定。"""
        body = self.cc.split("void DingTalkNotifier::NotifyEvent")[1].split("DingTalkNotifier::")[0]
        self.assertIn('std::string title = cfg.keyword + " · " + label;', body)
        self.assertIn("310000", body, "必须在注释里写明为什么 title 要带关键词")

    def test_text_buffer_is_larger_than_template_limit(self):
        """正文缓冲必须大于模板上限：否则替换后的消息被悄悄截断（最长的那条总是报警那条）。"""
        hdr = self.hdr
        limit = int(hdr.split("kMaxTemplateLen =")[1].split(";")[0].strip())
        text_size = int(hdr.split("char text[")[1].split("]")[0])
        self.assertGreater(limit, 0)
        self.assertGreater(text_size, limit, "Pending::text 必须大于模板上限")


class ClearEventTest(unittest.TestCase):
    """解除（恢复）通知：节点发 evt clear，主控只推钉钉不播报。"""

    def setUp(self):
        self.cc = read(CC)
        self.node4 = read(NODE4)
        self.board = read(BOARD_CC)

    def test_label_derived_from_base_event(self):
        """clear_smoke → 「疑似燃气泄漏已恢复」由原事件派生，不再维护第二套映射表。"""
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


class WebTemplateUiTest(unittest.TestCase):
    """网页编辑区：字段名与固件 JSON 必须一一对应。"""

    def setUp(self):
        self.web = read(WEB)
        self.cc = read(CC)

    def test_config_json_exposes_template_and_default(self):
        for field in ('"tpl"', '"tpl_default"', '"tpl_max"'):
            self.assertIn(field, self.cc, "ConfigJson 缺少字段 %s" % field)

    def test_page_loads_and_saves_template(self):
        self.assertIn("id=\"dtTpl\"", self.web)
        self.assertIn("cfg.tpl_default", self.web)
        self.assertIn("payload.tpl", self.web)

    def test_page_counts_utf8_bytes(self):
        """固件按字节校验（中文 1 字 3 字节），页面用 s.length 会显示得比上限小。"""
        self.assertIn("TextEncoder", self.web)
        self.assertIn("dtTplByteLen", self.web)

    def test_save_rejects_overlong_template(self):
        body = self.web.split("function saveNotify()")[1].split("\n    }")[0]
        self.assertIn("dtTplMax", body, "保存前必须在页面拦截超长模板")

    def test_restore_default_button(self):
        self.assertIn("restoreDtTpl()", self.web)


if __name__ == "__main__":
    unittest.main()
