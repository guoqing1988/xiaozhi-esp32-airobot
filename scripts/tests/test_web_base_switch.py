"""测试 web 机器人控制页的底座切换 UI（源文件约定断言）。

对应实现：main/boards/bread-compact-wifi-s3cam-airobot/web/index.html
母本测试：
  - 新增 #baseSel（uno/car）、#unoBaseHint
  - base_get / base_set WS 交互；切换前先 unoStop()
  - 切到 car 时禁用 UNO 诊断按钮
"""

import os
import unittest

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BOARD_DIR = os.path.join(REPO_ROOT, "main", "boards", "bread-compact-wifi-s3cam-airobot")
WEB_INDEX = os.path.join(BOARD_DIR, "web", "index.html")


def read(path: str) -> str:
    with open(path, encoding="utf-8") as f:
        return f.read()


class TestWebBaseSwitch(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.web = read(WEB_INDEX)

    def test_base_selector_elements(self):
        self.assertIn('id="baseSel"', self.web)
        self.assertIn('value="uno"', self.web)
        self.assertIn('value="car"', self.web)
        self.assertIn('id="unoBaseHint"', self.web)
        self.assertIn("onBaseChange", self.web)

    def test_base_ws_actions(self):
        self.assertIn("action: 'base_get'", self.web)
        self.assertIn("action: 'base_set'", self.web)
        self.assertIn("loadBase()", self.web)

    def test_switch_stops_current_base_first(self):
        idx = self.web.find("function onBaseChange")
        self.assertGreater(idx, -1, "缺少 onBaseChange")
        seg = self.web[idx:idx + 900]
        self.assertIn("unoStop()", seg, "切换底座前必须先停车")
        self.assertLess(seg.find("unoStop()"), seg.find("base_set"),
                        "unoStop 必须在 base_set 之前")

    def test_car_mode_disables_uno_diagnostics(self):
        self.assertIn("function baseApplyUI", self.web)
        seg = self.web[self.web.find("function baseApplyUI"):][:900]
        self.assertIn("unoDiagPing", seg)
        self.assertIn("unoDiagServo", seg)
        self.assertIn(".disabled = true", seg)
        self.assertIn(".disabled = false", seg)

    def test_panel_open_loads_base(self):
        idx = self.web.find("function startUnoPolling")
        self.assertGreater(idx, -1)
        seg = self.web[idx:idx + 300]
        self.assertIn("loadBase()", seg)


if __name__ == "__main__":
    unittest.main()
