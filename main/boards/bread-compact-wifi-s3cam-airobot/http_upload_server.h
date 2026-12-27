#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

// 启动 WiFi 网页上传服务：浏览器打开 http://<设备IP>/ 即可上传 MP3 到 TF 卡 /sdcard/music。
// on_uploaded：每次成功上传后回调（可选），用于刷新歌曲列表缓存。
void StartUploadServer(bool storage_available, std::function<void()> on_uploaded = nullptr);

// 闹钟管理回调：由板级注入，供 web 页面读写闹钟。
// get_alarms_json: 返回闹钟 JSON 数组字符串（供列表渲染）。
// add_alarm: 添加闹钟(type, value_sec, label, song)，song 为指定铃声歌曲名(空=随机)，返回新闹钟 id。
// remove_alarm: 按 id 删除闹钟，返回是否成功。
struct AlarmWebApi {
    std::function<std::string()> get_alarms_json;
    std::function<int(const std::string& type, int value_sec, const std::string& label,
                      const std::string& song)> add_alarm;
    std::function<bool(int id)> remove_alarm;
};

// 注入闹钟管理回调；之后 /alarm REST 接口（GET list / POST add/remove/clear）即可读写闹钟。
void SetAlarmWebApi(const AlarmWebApi& api);

// 钉钉报警推送回调：由板级注入（实现见 dingtalk_notifier.h），供 web「告警推送」页读写配置。
// get_config: 返回配置 + 事件列表 JSON。
// save: 入参为整段请求 JSON（action="save"），返回 {ok} / {ok:false,error}。
// send_test: 同步发一条测试消息，返回钉钉结果（httpd 任务里执行，TLS 握手约 1~2 秒）。
struct DingTalkWebApi {
    std::function<std::string()> get_config;
    std::function<std::string(const std::string& json)> save;
    std::function<std::string()> send_test;
};

// 注入钉钉回调；之后 GET/POST /notify 即可读写。
void SetDingTalkWebApi(const DingTalkWebApi& api);

// 机器人(Arduino 下位机)控制回调：由板级注入，供 web 摇杆页面连续控制。
// send_drive: 发送一条驾驶指令(cmd 如 "drive-forward-180"/"drive-stop")，返回描述性文本(成功/失败)。
// get_status: 返回下位机状态 JSON 字符串(供前端查询 mode/action/speed/servo)。
// on_client_change: web 控制页 WS 连接数变化时回调(0=无连接)，板级据此在遥控期间保持
//                   WiFi 性能模式，避免待机态省电导致 WS 帧等 DTIM beacon(几百毫秒延迟)。
struct UnoWebApi {
    std::function<std::string(const std::string& cmd)> send_drive;
    std::function<std::string()> get_status;
    std::function<std::string(int)> start_diagnostic;  // -1=连接检测，0..180=舵机测试
    std::function<std::string(uint32_t)> get_diagnostic;
    std::function<std::string(int value)> set_servo_home;   // 存 NVS + 下发回正角度, 返回说明
    std::function<std::string()> get_servo_home;            // 返回当前回正角度 JSON
    std::function<void(int count)> on_client_change;        // WS 连接数变化通知(可空)
    std::function<std::string()> get_base;                   // 当前启用底座 JSON(uno/car)
    std::function<std::string(const std::string&)> set_base; // 切换启用底座(base=uno|car)
};

// 注入机器人控制回调；之后 /uno REST 接口（GET status / POST drive/stop/speed）即可控制下位机。
void SetUnoWebApi(const UnoWebApi& api);

// 网页拍照回调：由板级注入（实现见 local_photo.h）。
// take_photo: 抓一帧并编码成 JPEG（阻塞约 200ms，在 httpd 任务里执行）
// data/size: 最近一次成功的 JPEG（PSRAM 常驻，未拍过时返回 nullptr/0）
struct CameraWebApi {
    std::function<bool()> take_photo;
    std::function<const uint8_t*()> data;
    std::function<size_t()> size;
};

// 注入拍照回调；之后 GET /photo.jpg 取图、POST /photo/take 触发拍照。
void SetCameraWebApi(const CameraWebApi& api);

// 下位机状态变化时调用：把当前 uno 状态 JSON 经 WebSocket 推送给已连接的 web 前端。
// 由板级在解析到 @busy/@done/@stat(状态变化)时调用；无 WS 连接时为安全的空操作。
void WebNotifyUnoStatus();

// 实时视频流回调：由板级注入（相机模式切换 + /stream 服务启停）。
// start: 切相机到 JPEG 模式并启动 /stream（端口 81），返回说明 JSON。
// stop:  停 /stream 并把相机切回 RGB565（恢复拍照与 LCD 预览），返回说明 JSON。
struct VideoWebApi {
    std::function<std::string()> start;
    std::function<std::string()> stop;
    std::function<std::string()> get_cfg;               // 读当前视频参数（尺寸/帧率/质量）
    std::function<std::string(int, int, int, int)> set_cfg;  // 改参数：size / fps / quality / flip
};

// 注入实时视频流回调；之后 WS action "video_start"/"video_stop" 即可启停视频流。
void SetVideoWebApi(const VideoWebApi& api);

// 视频流状态回报：板级在帧率统计回调里调用（约每秒一次），经 WebSocket 推给前端。
// 浏览器对 MJPEG <img> 不暴露逐帧事件、拿不到帧率，所以由设备侧统计后推给页面显示角标。
// running=false 表示已停止（fps 无意义，置 0）；无 WS 连接时为安全的空操作。
void WebNotifyVideoStat(float fps, int width, int height, bool running);
