# 钉钉报警推送实施计划

设计：`docs/superpowers/specs/2026-11-27-dingtalk-alert-design.md`

## 步骤

1. **新增 `dingtalk_notifier.h/.cc`**（板级目录，CMake glob 自动收编）
   - NVS 命名空间 `dingtalk`：`url` / `kw` / `en` / `gap` / `alarm` / `ev` / `seen`
   - 常驻发送任务（栈 8192，prio 4）+ 6 深固定长度队列；`NotifyEvent/NotifyAlarm` 只入队
   - `esp_http_client` POST markdown；`crt_bundle_attach` 校验证书
   - 事件名→中文映射表；节流表（12 槽）；事件目录（12 槽）+ 延迟落盘
   - 失败不写 ESP_LOG，结果经 `ConfigJson()` 的 `last_error` 回给页面
2. **`http_upload_server.h/.cc`**：新增 `DingTalkWebApi` + `SetDingTalkWebApi()`；
   `GET/POST /notify`；`OPTIONS /notify`；`max_uri_handlers` 24→28；httpd 栈 8192→12288
3. **板级接线** `compact_wifi_board_s3cam_airobot.cc`
   - 成员 `std::unique_ptr<DingTalkNotifier> dingtalk_`，构造里 `InitializeDingTalk()`（早于闹钟/上传服务）
   - `OnHomeEvent()`：`RecordEvent` + `NotifyEvent`（`say` 事件才推）
   - `InitializeAlarmTools()` 到点回调：`NotifyAlarm`
   - 注入 `SetDingTalkWebApi`
4. **`main/CMakeLists.txt`**：`PRIV_REQUIRES` 加 `esp_http_client`
5. **`web/index.html`**：新增「📢 告警推送」tab + 表单 + JS（保存/测试消息/事件勾选；默认关闭，填好 Webhook 才能开启）
6. **文档**：board `README.md` 新增「钉钉报警推送」章节
7. **验证**：host 单测回归 + `scripts/build.py` 编译两个变体；真机项见设计文档

## 验证记录

- [x] `python3 -m unittest discover -s scripts/tests -v`（440 tests, OK / skipped=1）
- [x] `python3 scripts/build.py bread-compact-wifi-s3cam-airobot --name bread-compact-wifi-s3cam-airobot`（0 warning，app 分区余 10%）
- [x] `python3 scripts/build.py bread-compact-wifi-s3cam-airobot --name bread-compact-wifi-s3cam-airobot-no-tfcard`（0 warning，余 24%）
