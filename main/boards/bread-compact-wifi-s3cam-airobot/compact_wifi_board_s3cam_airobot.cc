#include "wifi_board.h"
#include <wifi_manager.h>
#include "codecs/no_audio_codec.h"
#include "display/lcd_display.h"
#include "airobot_lcd_display.h"
#include "system_reset.h"
#include "application.h"
#include "button.h"
#include "config.h"
#include "log_capture.h"
#include "uno_line_parser.h"
#include "uno_tx_queue.h"
#include "espnow_home.h"
#include "base_router.h"
#include "dingtalk_notifier.h"
#include "mcp_server.h"
#include "lamp_controller.h"
#include "led/single_led.h"
#include "esp32_camera.h"
#include "driver/gpio.h"
#include "settings.h"
#include "http_upload_server.h"
#include "local_photo.h"
#include "local_video_stream.h"
#ifdef CONFIG_XIAOZHI_AIROBOT_ENABLE_TF_CARD
#include "local_music_player.h"
#include "photo_store.h"
#include "alarm_manager.h"
#include "assets/lang_config.h"
#endif

#include <esp_log.h>
#include <esp_netif.h>
#include <esp_system.h>
#include <esp_random.h>
#include <dirent.h>
#include <esp_timer.h>
#include <driver/i2c_master.h>
#include <driver/sdmmc_host.h>
#include <sdmmc_cmd.h>
#include <esp_vfs_fat.h>
#include "driver/uart.h"
#include <cstring>
#include <cstdio>
#include <time.h>
#include <cstdlib>
#include <memory>
#include <atomic>
#include <mutex>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <esp_lcd_panel_vendor.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <driver/spi_common.h>

#if defined(LCD_TYPE_ILI9341_SERIAL)
#include "esp_lcd_ili9341.h"
#endif

#if defined(LCD_TYPE_GC9A01_SERIAL)
#include "esp_lcd_gc9a01.h"
static const gc9a01_lcd_init_cmd_t gc9107_lcd_init_cmds[] = {
    //  {cmd, { data }, data_size, delay_ms}
    {0xfe, (uint8_t[]){0x00}, 0, 0},
    {0xef, (uint8_t[]){0x00}, 0, 0},
    {0xb0, (uint8_t[]){0xc0}, 1, 0},
    {0xb1, (uint8_t[]){0x80}, 1, 0},
    {0xb2, (uint8_t[]){0x27}, 1, 0},
    {0xb3, (uint8_t[]){0x13}, 1, 0},
    {0xb6, (uint8_t[]){0x19}, 1, 0},
    {0xb7, (uint8_t[]){0x05}, 1, 0},
    {0xac, (uint8_t[]){0xc8}, 1, 0},
    {0xab, (uint8_t[]){0x0f}, 1, 0},
    {0x3a, (uint8_t[]){0x05}, 1, 0},
    {0xb4, (uint8_t[]){0x04}, 1, 0},
    {0xa8, (uint8_t[]){0x08}, 1, 0},
    {0xb8, (uint8_t[]){0x08}, 1, 0},
    {0xea, (uint8_t[]){0x02}, 1, 0},
    {0xe8, (uint8_t[]){0x2A}, 1, 0},
    {0xe9, (uint8_t[]){0x47}, 1, 0},
    {0xe7, (uint8_t[]){0x5f}, 1, 0},
    {0xc6, (uint8_t[]){0x21}, 1, 0},
    {0xc7, (uint8_t[]){0x15}, 1, 0},
    {0xf0,
    (uint8_t[]){0x1D, 0x38, 0x09, 0x4D, 0x92, 0x2F, 0x35, 0x52, 0x1E, 0x0C,
                0x04, 0x12, 0x14, 0x1f},
    14, 0},
    {0xf1,
    (uint8_t[]){0x16, 0x40, 0x1C, 0x54, 0xA9, 0x2D, 0x2E, 0x56, 0x10, 0x0D,
                0x0C, 0x1A, 0x14, 0x1E},
    14, 0},
    {0xf4, (uint8_t[]){0x00, 0x00, 0xFF}, 3, 0},
    {0xba, (uint8_t[]){0xFF, 0xFF}, 2, 0},
};
#endif
 
#define TAG "CompactWifiBoardS3CamAirobot"
// ESP-NOW 的排查日志单独用一个 TAG：全局日志级别被压到 ERROR 了，
// 用独立 TAG 单独放开 INFO，网页日志面板就能看到“节点消息收到没有 / 播报卡在哪一步”。
#define TAG_ESPNOW "ESP-NOW"

namespace {
UnoTxQueue uno_tx_queue;
portMUX_TYPE uno_tx_mux = portMUX_INITIALIZER_UNLOCKED;
TaskHandle_t uno_tx_task = nullptr;
struct UnoDiagnostic {
    uint32_t id = 0;
    int64_t started_us = 0;
    int64_t completed_us = 0;
    enum State { kIdle, kQueued, kSent, kOk, kRejected, kTimeout, kFailed } state = kIdle;
};
UnoDiagnostic uno_diag;
constexpr int64_t kUnoDiagnosticTimeoutUs = 5000000;

void UnoTxLoop(void*) {
    char command[UnoTxQueue::kCommandSize];
    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        while (true) {
            const int64_t pop_time = esp_timer_get_time();
            portENTER_CRITICAL(&uno_tx_mux);
            const bool available = uno_tx_queue.Pop(command, pop_time);
            portEXIT_CRITICAL(&uno_tx_mux);
            if (!available) break;
            unsigned long diagnostic_id = 0;
            if (sscanf(command, "diag %lu", &diagnostic_id) == 1) {
                const int64_t now = esp_timer_get_time();
                portENTER_CRITICAL(&uno_tx_mux);
                const bool current = uno_diag.id == diagnostic_id &&
                                     uno_diag.state == UnoDiagnostic::kQueued &&
                                     now - uno_diag.started_us < kUnoDiagnosticTimeoutUs;
                if (current) uno_diag.state = UnoDiagnostic::kSent;
                portEXIT_CRITICAL(&uno_tx_mux);
                if (!current) continue;
            }
            char frame[UnoTxQueue::kCommandSize + 3];
            const int len = snprintf(frame, sizeof(frame), "\n@%s\n", command);
            const int written = uart_write_bytes(ECHO_UART_PORT_NUM, frame, len);
            if (written == len) LogCaptureAppend("[UNO] > @%s\n", command);
            else {
                LogCaptureAppend("[UNO] x @%s （UART 写入失败）\n", command);
                portENTER_CRITICAL(&uno_tx_mux);
                if (diagnostic_id && uno_diag.id == diagnostic_id && uno_diag.state == UnoDiagnostic::kSent)
                    uno_diag.state = UnoDiagnostic::kFailed;
                portEXIT_CRITICAL(&uno_tx_mux);
            }
        }
    }
}
}

class CompactWifiBoardS3CamAirobot : public WifiBoard {
private:
 
    Button boot_button_;
    LcdDisplay* display_;
    Esp32Camera* camera_;
#ifdef CONFIG_XIAOZHI_AIROBOT_ENABLE_TF_CARD
    std::unique_ptr<LocalMusicPlayer> music_player_;
    std::unique_ptr<AlarmManager> alarm_manager_;
    esp_timer_handle_t alarm_chime_timer_ = nullptr;  // 无歌兜底: 几声提示音连播的定时器
    std::atomic<int> alarm_chime_left_ = 0;           // 剩余要补播的提示音次数(跨任务, 用原子)
#endif
    bool sd_card_mounted_ = false;
    esp_timer_handle_t ip_timer_ = nullptr;  // 待机状态底部显示 IP 的定时器
    // Arduino 下位机双向状态(RX 解析任务写, MCP 工具读)
    std::atomic<bool> uno_busy_{false};       // Arduino 正在执行动作
    std::atomic<int64_t> uno_busy_since_us_{0};  // 进入 busy 时刻(看门狗用)
    std::mutex uno_status_mutex_;             // 保护 uno_last_*
    std::string uno_last_action_;             // 最近动作(如 go-forward-10)
    std::string uno_last_result_;             // 最近结果(busy/done)
    std::atomic<int> uno_speed_{-1};          // 最新速度(@stat 上报, -1=未上报)
    std::atomic<int> uno_servo_{-1};          // 最新舵机1角度(@stat 上报, -1=未上报)
    TaskHandle_t uno_status_task_ = nullptr;  // UART0 RX 解析任务
    // web 控制页是否有 WS 连接: 有连接期间强制 WiFi 性能模式(见 SetPowerSaveLevel override)
    std::atomic<bool> web_control_active_{false};

    // ---- 钉钉报警推送（webhook 配置存 NVS，发送在独立任务，不依赖 TF 卡）----
    std::unique_ptr<DingTalkNotifier> dingtalk_;

    // ---- ESP-NOW 居家节点（数据驱动：设备自描述能力，见 espnow_home.h）----
    // 主控不保存任何具体传感器字段/阈值：名字、能力、状态一律由节点上报后存进注册表。
    std::unique_ptr<EspNowHome> espnow_home_;

    // ---- 当前启用底座：同一时刻只控制一个底座（NVS: base/active，见 base_router.h）----
    BaseRouter base_;
    // ESP-NOW 必须等 WiFi 起来后再初始化（esp_now_init 在 WiFi 未初始化时空指针崩溃），
    // 而构造函数阶段 WiFi 还没起 → 用每秒轮询等到就绪（与 http_upload_server.cc 同一做法）
    esp_timer_handle_t espnow_wait_timer_ = nullptr;
    int espnow_wait_ticks_ = 0;  // 轮询次数（日志里能看到，用来确认轮询真的在跑）
    int espnow_wait_logs_ = 0;   // 已经打过的等待日志条数（只打前几条，避免刷屏）
    // 播报冷却按 (节点, 音频名) 两个维度：我的家同时触发 motion/beam 时，
    // 只按节点冷却会让它们互相压制（现场表现为"播报时有时无"）。
    struct AnnounceCool {
        bool used = false;
        int node_id = 0;
        char name[16] = {0};
        int64_t ts_ms = 0;
    };
    static constexpr int kAnnounceCoolSlots = 8;
    AnnounceCool announce_cool_[kAnnounceCoolSlots];
    int announce_cool_pos_ = 0;
    static constexpr int64_t kAnnounceCooldownMs = 10000;        // 播报冷却窗口（同节点同音频）

    // ---- 待机全屏大时钟（AI 可控: self.clock.set(开关+主题合一) / self.clock.current, NVS 持久化）----
    bool clock_mode_ = false;                // 时钟显示开关
    int clock_theme_ = 0;                    // 时钟主题索引: 0=黑底白字, 1=白底黑字(仅两套经典高对比)
    esp_timer_handle_t clock_timer_ = nullptr;

    void InitializeSpi() {
        spi_bus_config_t buscfg = {};
        buscfg.mosi_io_num = DISPLAY_MOSI_PIN;
        buscfg.miso_io_num = GPIO_NUM_NC;
        buscfg.sclk_io_num = DISPLAY_CLK_PIN;
        buscfg.quadwp_io_num = GPIO_NUM_NC;
        buscfg.quadhd_io_num = GPIO_NUM_NC;
        buscfg.max_transfer_sz = DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t);
        ESP_ERROR_CHECK(spi_bus_initialize(SPI3_HOST, &buscfg, SPI_DMA_CH_AUTO));
    }

    void InitializeLcdDisplay() {
        esp_lcd_panel_io_handle_t panel_io = nullptr;
        esp_lcd_panel_handle_t panel = nullptr;
        // 液晶屏控制IO初始化
        ESP_LOGD(TAG, "Install panel IO");
        esp_lcd_panel_io_spi_config_t io_config = {};
        io_config.cs_gpio_num = DISPLAY_CS_PIN;
        io_config.dc_gpio_num = DISPLAY_DC_PIN;
        io_config.spi_mode = DISPLAY_SPI_MODE;
        io_config.pclk_hz = 40 * 1000 * 1000;
        io_config.trans_queue_depth = 10;
        io_config.lcd_cmd_bits = 8;
        io_config.lcd_param_bits = 8;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI3_HOST, &io_config, &panel_io));

        // 初始化液晶屏驱动芯片
        ESP_LOGD(TAG, "Install LCD driver");
        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = DISPLAY_RST_PIN;
        panel_config.rgb_ele_order = DISPLAY_RGB_ORDER;
        panel_config.bits_per_pixel = 16;
#if defined(LCD_TYPE_ILI9341_SERIAL)
        ESP_ERROR_CHECK(esp_lcd_new_panel_ili9341(panel_io, &panel_config, &panel));
#elif defined(LCD_TYPE_GC9A01_SERIAL)
        ESP_ERROR_CHECK(esp_lcd_new_panel_gc9a01(panel_io, &panel_config, &panel));
        gc9a01_vendor_config_t gc9107_vendor_config = {
            .init_cmds = gc9107_lcd_init_cmds,
            .init_cmds_size = sizeof(gc9107_lcd_init_cmds) / sizeof(gc9a01_lcd_init_cmd_t),
        };        
#else
        ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(panel_io, &panel_config, &panel));
#endif
        
        esp_lcd_panel_reset(panel);

        esp_lcd_panel_init(panel);
        esp_lcd_panel_invert_color(panel, DISPLAY_INVERT_COLOR);
        esp_lcd_panel_swap_xy(panel, DISPLAY_SWAP_XY);
        esp_lcd_panel_mirror(panel, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);
#ifdef  LCD_TYPE_GC9A01_SERIAL
        panel_config.vendor_config = &gc9107_vendor_config;
#endif
        display_ = new AirobotLcdDisplay(panel_io, panel,
                                         DISPLAY_WIDTH, DISPLAY_HEIGHT, DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY);
    }

    // 构造相机配置。format 决定像素格式（**本板全程固定 JPEG**，见下方 InitializeCamera 的注释）：
    //   PIXFORMAT_JPEG    —— 模组自带 JPEG 编码，驱动直接回 JPEG 帧：推流零编码零拷贝，
    //                       拍照也只需一次 memcpy（EncodeCurrentFrameToJpeg 直通），
    //                       且 DMA 只要 16384 字节内部 SRAM（RGB565 要 30720）。
    //   PIXFORMAT_RGB565  —— 需要软件编码才能得到 JPEG；本板已不再使用（保留给其它板）。
    // grab 决定取帧策略：
    //   实时视频用 CAMERA_GRAB_LATEST（总是拿最新帧，宁可丢旧帧也不排队 —— 遥控要的是低延时）；
    //   本板单一初始化就用它：Capture() 会连取两帧丢掉旧帧，拍照同样拿得到新画面。
    // 引脚/分辨率/质量与 format 无关，故抽成一个函数；切换模式时复用它避免两处不一致。
    static camera_config_t MakeCameraConfig(
        pixformat_t format, camera_grab_mode_t grab = CAMERA_GRAB_WHEN_EMPTY,
        framesize_t frame_size = FRAMESIZE_VGA, int quality = 12) {
        camera_config_t config = {};
        config.pin_d0 = CAMERA_PIN_D0;
        config.pin_d1 = CAMERA_PIN_D1;
        config.pin_d2 = CAMERA_PIN_D2;
        config.pin_d3 = CAMERA_PIN_D3;
        config.pin_d4 = CAMERA_PIN_D4;
        config.pin_d5 = CAMERA_PIN_D5;
        config.pin_d6 = CAMERA_PIN_D6;
        config.pin_d7 = CAMERA_PIN_D7;
        config.pin_xclk = CAMERA_PIN_XCLK;
        config.pin_pclk = CAMERA_PIN_PCLK;
        config.pin_vsync = CAMERA_PIN_VSYNC;
        config.pin_href = CAMERA_PIN_HREF;
        config.pin_sccb_sda = CAMERA_PIN_SIOD;
        config.pin_sccb_scl = CAMERA_PIN_SIOC;
        config.sccb_i2c_port = 0;
        config.pin_pwdn = CAMERA_PIN_PWDN;
        config.pin_reset = CAMERA_PIN_RESET;
        config.xclk_freq_hz = XCLK_FREQ_HZ;
        config.pixel_format = format;
        config.frame_size = frame_size;
        config.jpeg_quality = quality;
        // 不能改成 2：cam_hal 会多占 ~30KB DMA **内部** RAM，本板内部 SRAM 扛不住
        // （见 esp32_camera.h 里 EncodeCurrentFrameToJpeg 的说明）。
        config.fb_count = 1;
        config.fb_location = CAMERA_FB_IN_PSRAM;
        config.grab_mode = grab;
        return config;
    }

    void InitializeCamera() {
        LoadVideoCfg();  // 先读出网页保存的视频参数（内含把帧率同步给流模块）
        // ⚠ 相机**只初始化这一次**，像素格式恒为 JPEG，之后再也不 deinit/Reinit。
        //
        // 为什么必须单一模式（真机实测，见 README 踩坑 22）：本板内部 SRAM 的最大连续块
        // 实测只有 ~12800 字节，而两种像素格式各自要求：RGB565(拍照) 30720、JPEG(视频) 16384。
        // 开机时堆是干净的，30720 拿得到；一旦开过视频（deinit/init 过一次），堆被切碎且
        // **最大连续块不再回升**，此后两个模式都分配失败 —— 表现为「拍照 500」+
        // 「视频也再开不起来」，只能重启。所以：初始化一次，之后只写 sensor 寄存器。
        //
        // 按最大档 SVGA 初始化是为了帧缓冲够大（fb_size 按初始化分辨率算），
        // 运行时可用 set_framesize 在 QVGA~SVGA 间随便切；质量按拍照档起。
        camera_ = new Esp32Camera(MakeCameraConfig(PIXFORMAT_JPEG, CAMERA_GRAB_LATEST,
                                                   kVideoMaxFrameSize, kPhotoQuality));
        ApplyPhotoSensorParams();  // 平时按拍照参数（VGA）待命；开流时再切到用户设的推流参数
    }

    // 应用 NVS 保存的摄像头翻转设置(开机调用, 断电重启仍保持)
    void ApplyCameraFlip() {
        Settings settings("camera", false);
        int32_t mode = settings.GetInt("flip", 0);
        if (camera_ != nullptr) {
            camera_->SetHMirror(mode & 1);
            camera_->SetVFlip((mode & 2) != 0);
        }
    }

    // 摄像头翻转控制工具(AI 可调, 设置本地持久化)
    void InitializeCameraTools() {
        auto& mcp = McpServer::GetInstance();
        mcp.AddTool(
            "self.camera.set_flip",
            "设置摄像头画面翻转方向，设置后本地保存(断电重启仍生效)。mode: 0=正常, 1=左右镜像, 2=上下翻转, 3=旋转180(镜像+翻转)",
            PropertyList({Property("mode", kPropertyTypeInteger, 0, 0, 3)}),
            [this](const PropertyList& props) -> ReturnValue {
                int mode = props["mode"].value<int>();
                if (camera_ == nullptr) {
                    return std::string("摄像头未初始化");
                }
                if (!camera_->SetHMirror(mode & 1) || !camera_->SetVFlip((mode & 2) != 0)) {
                    return std::string("设置失败");
                }
                Settings settings("camera", true);
                settings.SetInt("flip", mode);
                return std::string("摄像头画面已设置为模式 ") + std::to_string(mode);
            });
#ifdef CONFIG_XIAOZHI_AIROBOT_ENABLE_TF_CARD
        // AI 拍照是否存到 TF 卡(默认开启，设置写入 NVS 断电保留)。
        // 与网页上的同一个开关同源(photo/ai_save)，两边都能切。
        mcp.AddTool(
            "self.camera.ai_save",
            "设置 AI 拍照时是否把照片保存到 TF 卡(默认开启)。on: 1=开启保存, 0=关闭。设置本地保存(断电重启仍生效)",
            PropertyList({Property("on", kPropertyTypeInteger, 1, 0, 1)}),
            [](const PropertyList& props) -> ReturnValue {
                bool on = props["on"].value<int>() != 0;
                PhotoStoreSetAiSave(on);
                return std::string("AI 拍照存卡已") + (on ? "开启" : "关闭");
            });
#endif
    }

    void InitializeButtons() {
        boot_button_.OnClick([this]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting) {
                EnterWifiConfigMode();
                return;
            }
#ifdef CONFIG_XIAOZHI_AIROBOT_ENABLE_TF_CARD
            // 播放音乐时按按钮：先停歌并本地回到待命（不等服务器 tts:stop 响应，
            // 避免状态卡在“说话中”）；再按一次按钮即进入聆听对话
            if (music_player_ != nullptr && music_player_->IsPlaying()) {
                music_player_->Stop();
                if (app.GetDeviceState() == kDeviceStateSpeaking) {
                    app.SetDeviceState(kDeviceStateIdle);
                }
                return;
            }
#endif
            app.ToggleChatState();
        });
    }

#ifdef CONFIG_XIAOZHI_AIROBOT_ENABLE_TF_CARD
    void InitializeSDCard() {
        ESP_LOGI(TAG, "Initializing SD card");
        sdmmc_host_t host = SDMMC_HOST_DEFAULT();
        host.slot = SDMMC_HOST_SLOT_0;
        host.max_freq_khz = SDMMC_FREQ_DEFAULT;
        host.flags = SDMMC_HOST_FLAG_1BIT;

        sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
        slot.cd = SDMMC_SLOT_NO_CD;
        slot.wp = SDMMC_SLOT_NO_WP;
        slot.width = 1;
        slot.cmd = SD_MMC_CMD_GPIO;
        slot.clk = SD_MMC_CLK_GPIO;
        slot.d0  = SD_MMC_D0_GPIO;

        const esp_vfs_fat_sdmmc_mount_config_t mount_config = {
            .format_if_mount_failed = false,
            .max_files = 5,
            .allocation_unit_size = 64 * 1024,
        };

        sdmmc_card_t* card = nullptr;
        esp_err_t ret = esp_vfs_fat_sdmmc_mount(SD_MOUNT_POINT, &host, &slot, &mount_config, &card);
        if (ret == ESP_OK) {
            sd_card_mounted_ = true;
            ESP_LOGI(TAG, "SD card mounted at %s", SD_MOUNT_POINT);
        } else {
            sd_card_mounted_ = false;
            ESP_LOGW(TAG, "Failed to mount SD card: %s", esp_err_to_name(ret));
        }
    }

#endif  // CONFIG_XIAOZHI_AIROBOT_ENABLE_TF_CARD

    void InitializeUploadServer() {
        // 钉钉推送的回调要在 http server 起来前就位（/notify 的 GET/POST 依赖它）
        InitializeDingTalk();
#ifdef CONFIG_XIAOZHI_AIROBOT_ENABLE_TF_CARD
        if (sd_card_mounted_) {
            // TF 卡照片仓库：确保 /sdcard/photos 与 /sdcard/photos_ai 存在。
            PhotoStoreInit();
            // JPEG 只在回调期间有效，必须当场写卡。
            if (camera_ != nullptr) {
                camera_->SetJpegObserver([](const uint8_t* jpeg, size_t len) {
                    if (!PhotoStoreGetAiSave()) {
                        return;
                    }
                    PhotoStoreSave(PhotoKind::kAi, jpeg, len);
                });
            }
        }
#endif
        // 网页拍照：JPEG 常驻 PSRAM(128KB 配额，VGA JPEG 约 30~60KB)，失败不影响其它功能。
        // 与 AI 拍照共用同一个 camera 驱动，本地已加互斥(见 local_photo.cc)。
        LocalPhotoInit(camera_, 128 * 1024);
        SetCameraWebApi(CameraWebApi{
            .take_photo = []() -> bool { return LocalPhotoCapture(); },
            .data = []() -> const uint8_t* { return LocalPhotoData(); },
            .size = []() -> size_t { return LocalPhotoSize(); },
        });
        // 网页服务不依赖存储；无卡时不注册文件相关操作。
#ifdef CONFIG_XIAOZHI_AIROBOT_ENABLE_TF_CARD
        StartUploadServer(sd_card_mounted_, [this]() { GetMusicPlayer()->ScanSongs(); });
#else
        StartUploadServer(false);
#endif
    }

    // 钉钉报警推送：创建发送任务 + 注入 web 回调。不依赖 TF 卡，无卡也能用。
    // 在 http server 启动前调用（/notify 的 GET/POST 依赖注入的回调）。
    void InitializeDingTalk() {
        if (dingtalk_ != nullptr) {
            return;
        }
        auto notifier = std::make_unique<DingTalkNotifier>();
        if (!notifier->Begin()) {
            // 只打一次：队列创建失败（启动期内存紧张）时功能不可用，但不应影响其它功能
            ESP_LOGE(TAG_ESPNOW, "钉钉推送队列创建失败(内存不足)，推送功能不可用");
            return;
        }
        dingtalk_ = std::move(notifier);
        SetDingTalkWebApi({
            .get_config       = [this]() { return dingtalk_->ConfigJson(); },
            .save             = [this](const std::string& json) {
                return dingtalk_->SaveFromJson(json);
            },
            .send_test        = [this]() { return dingtalk_->SendTest(); },
        });
    }

#ifdef CONFIG_XIAOZHI_AIROBOT_ENABLE_TF_CARD
    // 唤醒词检测到：立即打断本地音乐播放（配合 Application 的板级回调钩子）
    void OnWakeWordDetected(const std::string& wake_word) override {
        if (music_player_ != nullptr && music_player_->IsPlaying()) {
            ESP_LOGI(TAG, "Wake word '%s' detected, stop local music", wake_word.c_str());
            music_player_->Stop();
        }
    }
#endif

    // 取 WiFi STA 的 IPv4 地址（无则返回空串）
    static std::string GetLocalIp() {
        esp_netif_t* netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
        if (netif == nullptr) {
            return "";
        }
        esp_netif_ip_info_t ip = {};
        if (esp_netif_get_ip_info(netif, &ip) != ESP_OK || ip.ip.addr == 0) {
            return "";
        }
        char buf[16];
        snprintf(buf, sizeof(buf), "%d.%d.%d.%d",
                 (int)((ip.ip.addr >> 0) & 0xff), (int)((ip.ip.addr >> 8) & 0xff),
                 (int)((ip.ip.addr >> 16) & 0xff), (int)((ip.ip.addr >> 24) & 0xff));
        return buf;
    }

    // 待机(Idle)且未播放时，在底部字幕条显示本机 IP（供访问上传页）；
    // 播放/对话时字幕条被歌词和聊天消息占用，不干预。
    void UpdateIpDisplay() {
        auto& app = Application::GetInstance();
        if (app.GetDeviceState() != kDeviceStateIdle) {
            return;
        }
#ifdef CONFIG_XIAOZHI_AIROBOT_ENABLE_TF_CARD
        if (music_player_ != nullptr && music_player_->IsPlaying()) {
            return;
        }
#endif
        // 大时钟显示中: 底部字幕条已被隐藏, 不再发 IP(避免 SetChatMessage 把字幕条重新显示出来)
        if (clock_mode_ && time(nullptr) > 1700000000) {
            return;
        }
        std::string ip = GetLocalIp();
        if (ip.empty()) {
            return;
        }
        auto* display = GetDisplay();
        if (display != nullptr) {
            display->SetChatMessage("system", ip.c_str());
        }
    }

    static void OnIpDisplayTimer(void* arg) {
        static_cast<CompactWifiBoardS3CamAirobot*>(arg)->UpdateIpDisplay();
    }

    void InitializeIpDisplay() {
        esp_timer_create_args_t args = {};
        args.callback = OnIpDisplayTimer;
        args.arg = this;
        args.name = "ip_display";
        if (esp_timer_create(&args, &ip_timer_) == ESP_OK) {
            esp_timer_start_periodic(ip_timer_, 1000000);  // 每秒刷新
        }
    }

    // 时钟主题名称(与 airobot_lcd_display.h 的 kClockThemes 顺序一致; 已精简为 2 套)
    static const char* ClockThemeName(int id) {
        switch (id) {
            case 1: return "白底黑字";
            case 0:
            default: return "黑底白字";
        }
    }

    // 应用 NVS 保存的时钟显示设置(开机调用, 断电重启仍保持)
    void ApplyClockMode() {
        Settings settings("clock", false);
        clock_mode_ = settings.GetInt("mode", 0) == 1;
        clock_theme_ = settings.GetInt("theme", 0);  // 0..1, 旧版只存 0/1, 兼容
        if (GetDisplay() != nullptr) {
            static_cast<AirobotLcdDisplay*>(GetDisplay())->SetClockTheme(clock_theme_);
        }
    }

    // 待机大时钟工具(AI 可调, 设置本地持久化)
    void InitializeClockTools() {
        auto& mcp = McpServer::GetInstance();
        mcp.AddTool(
            "self.clock.set",
            "设置待机全屏大时钟。mode: 1=开启(待机时整个屏幕显示大号时间+日期), 0=关闭, -1=切换开关(用户说\"打开/关闭/切换时钟模式\"时用); theme: 0=黑底白字, 1=白底黑字, -1=切换下一个主题(用户说\"切换时钟颜色/主题\"时用)。mode 与 theme 可只传其一, 未传的参数保持当前值不变; 两者都传则同时生效。设置本地保存(NVS), 断电重启仍生效",
            PropertyList({Property("mode", kPropertyTypeInteger, -2),
                          Property("theme", kPropertyTypeInteger, -2)}),
            [this](const PropertyList& props) -> ReturnValue {
                // 哨兵 -2 = 未指定, 保持当前值; 仅处理 AI 显式传入的参数
                int mode = props["mode"].value<int>();
                int theme = props["theme"].value<int>();
                Settings settings("clock", true);
                std::string result;

                if (mode != -2) {
                    if (mode == -1) mode = clock_mode_ ? 0 : 1;      // 切换开关
                    if (mode != 0 && mode != 1) mode = clock_mode_ ? 1 : 0;  // 非法→保持
                    clock_mode_ = (mode == 1);
                    settings.SetInt("mode", mode);
                    result = clock_mode_ ? "时钟显示已开启" : "时钟显示已关闭";
                }

                if (theme != -2) {
                    const int kCount = 2;  // 主题仅保留黑底白字/白底黑字(见 kClockThemes)
                    if (theme == -1) theme = (clock_theme_ + 1) % kCount;  // 切下一个
                    if (theme < -1 || theme >= kCount) theme = clock_theme_;  // 非法→保持
                    clock_theme_ = theme;
                    settings.SetInt("theme", theme);
                    if (GetDisplay() != nullptr) {
                        static_cast<AirobotLcdDisplay*>(GetDisplay())->SetClockTheme(theme);
                    }
                    if (!result.empty()) result += "; ";
                    result += "主题:" + std::string(ClockThemeName(theme));
                }

                if (result.empty()) {
                    return "时钟设置未改变(未指定 mode/theme)。当前: " +
                           std::string(clock_mode_ ? "已开启" : "已关闭") +
                           ", 主题 " + ClockThemeName(clock_theme_);
                }
                return result;
            });
        mcp.AddTool(
            "self.clock.current",
            "查询当前待机大时钟的状态。返回: 时钟是否开启(open/off) 以及当前主题名称(黑底白字/白底黑字)。用户问\"现在是什么时钟主题\"或\"时钟开没开\"时调用此工具",
            PropertyList(),
            [this](const PropertyList& props) -> ReturnValue {
                std::string r = clock_mode_ ? "时钟已开启，当前主题：" : "时钟未开启，当前主题：";
                r += ClockThemeName(clock_theme_);
                return r;
            });
    }

    // 每秒刷新：仅"时钟模式开启 + 待机 + 系统时间已同步(联网后NTP)"时显示大号时间
    void UpdateClock() {
        auto* display = GetDisplay();
        if (display == nullptr) {
            return;
        }
        auto* lcd = static_cast<AirobotLcdDisplay*>(display);
        time_t now = time(nullptr);
        bool show = clock_mode_ && Application::GetInstance().GetDeviceState() == kDeviceStateIdle
                    && now > 1700000000;  // 未同步到 2023 年之后视为无效时间
        if (!show) {
            lcd->UpdateClock(false, nullptr, nullptr);
            return;
        }
        // 仅 esp_timer 单任务调用, 静态缓冲安全
        static char buf[6];    // HH:MM
        static char dbuf[16];  // YYYY-MM-DD
        struct tm t = *localtime(&now);
        strftime(buf, sizeof(buf), "%H:%M", &t);
        strftime(dbuf, sizeof(dbuf), "%Y-%m-%d", &t);
        lcd->UpdateClock(true, buf, dbuf);
    }

    static void OnClockTimer(void* arg) {
        static_cast<CompactWifiBoardS3CamAirobot*>(arg)->UpdateClock();
    }

    void InitializeClock() {
        ApplyClockMode();
        esp_timer_create_args_t args = {};
        args.callback = OnClockTimer;
        args.arg = this;
        args.name = "clock_display";
        if (esp_timer_create(&args, &clock_timer_) == ESP_OK) {
            esp_timer_start_periodic(clock_timer_, 1000000);  // 每秒刷新
        }
    }

#ifdef CONFIG_XIAOZHI_AIROBOT_ENABLE_TF_CARD
    LocalMusicPlayer* GetMusicPlayer() {
        if (music_player_ == nullptr) {
            music_player_ = std::make_unique<LocalMusicPlayer>(Application::GetInstance().GetAudioService());
            music_player_->ScanSongs();
        }
        return music_player_.get();
    }

    void InitializeMusicTools() {
        auto& mcp = McpServer::GetInstance();
        mcp.AddTool("self.music.play_random",
            "Play a random song from the TF card's music folder",
            PropertyList(),
            [this](const PropertyList&) -> ReturnValue {
                return GetMusicPlayer()->PlayRandom();
            });
        mcp.AddTool("self.music.play",
            "Play a specific song from the TF card by name",
            PropertyList({ Property("name", kPropertyTypeString) }),
            [this](const PropertyList& props) -> ReturnValue {
                return GetMusicPlayer()->PlaySong(props["name"].value<std::string>());
            });
        mcp.AddTool("self.music.list",
            "List songs available on the TF card (returns up to 30 names plus total count, "
            "enough for the AI to answer questions like \"how many songs\"). "
            "To find a specific song by name/artist, use self.music.search instead.",
            PropertyList(),
            [this](const PropertyList&) -> ReturnValue {
                std::string result;
                const size_t kMaxShown = 30;  // 截断: 避免几百首歌名撑爆 AI 上下文
                size_t total = 0;
                // 锁内遍历、零拷贝（原先为显示 30 首却拷贝整张歌单）：
                // 需要总数所以不能提前退出，只把前 30 首拼进结果。
                GetMusicPlayer()->ForEachSong([&](const std::string& name) {
                    if (total < kMaxShown) {
                        result += name + "\n";
                    }
                    total++;
                    return true;
                });
                if (total > kMaxShown) {
                    result += "...(共 " + std::to_string(total) + " 首, 仅显示前 " +
                              std::to_string(kMaxShown) + " 首)";
                } else {
                    result += "共 " + std::to_string(total) + " 首";
                }
                return result;
            });
        mcp.AddTool("self.music.search",
            "Search songs on the TF card by keyword (substring match, case-insensitive). "
            "Use when the user asks whether a specific song/artist exists, e.g. keyword=\"薛之谦\". "
            "Returns up to 30 matching names plus the match count.",
            PropertyList({Property("keyword", kPropertyTypeString)}),
            [this](const PropertyList& props) -> ReturnValue {
                std::string kw = props["keyword"].value<std::string>();
                std::string lower_kw = kw;
                std::transform(lower_kw.begin(), lower_kw.end(), lower_kw.begin(), ::tolower);
                std::string result;
                size_t matched = 0;
                const size_t kMaxShown = 30;
                // 锁内遍历、零拷贝（原先为搜关键词整表拷贝一次）
                GetMusicPlayer()->ForEachSong([&](const std::string& s) {
                    bool hit = kw.empty();
                    if (!hit) {
                        hit = s.find(kw) != std::string::npos;
                        if (!hit) {
                            std::string sl = s;
                            std::transform(sl.begin(), sl.end(), sl.begin(), ::tolower);
                            hit = sl.find(lower_kw) != std::string::npos;
                        }
                    }
                    if (hit && matched < kMaxShown) {
                        result += s + "\n";
                    }
                    if (hit) {
                        matched++;
                    }
                    return true;   // 需要统计全部匹配数，不能提前退出
                });
                if (matched == 0) {
                    return std::string("未找到包含 \"") + kw + "\" 的歌曲";
                }
                if (matched > kMaxShown) {
                    result += "...(共 " + std::to_string(matched) + " 首匹配, 仅显示前 " +
                              std::to_string(kMaxShown) + " 首)";
                } else {
                    result += "共 " + std::to_string(matched) + " 首匹配";
                }
                return result;
            });
        mcp.AddTool("self.music.pause",
            "Pause the current TF card song",
            PropertyList(),
            [this](const PropertyList&) -> ReturnValue {
                GetMusicPlayer()->Pause();
                return true;
            });
        mcp.AddTool("self.music.resume",
            "Resume the paused TF card song",
            PropertyList(),
            [this](const PropertyList&) -> ReturnValue {
                GetMusicPlayer()->Resume();
                return true;
            });
        mcp.AddTool("self.music.stop",
            "Stop playing the TF card song",
            PropertyList(),
            [this](const PropertyList&) -> ReturnValue {
                GetMusicPlayer()->Stop();
                return true;
            });
    }
#endif  // CONFIG_XIAOZHI_AIROBOT_ENABLE_TF_CARD

#ifdef CONFIG_XIAOZHI_AIROBOT_ENABLE_TF_CARD
    // AI 闹钟/定时提醒: 注册 self.alarm.* MCP 工具 + web 页 REST 回调 + 后台到点检查
    void InitializeAlarmTools() {
        alarm_manager_ = std::make_unique<AlarmManager>(Application::GetInstance().GetAudioService());
        // 到点触发: 检查线程回调, 用 Schedule 切回主任务再播报(避免跨任务操作音频/显示)
        alarm_manager_->SetTriggerCallback([this](const AlarmItem& a) {
            Application::GetInstance().Schedule([this, a]() { AlarmSpeak(a); });
            // 钉钉推送：只入队，不阻塞检查线程（开关/勾选在发送任务里再判）
            if (dingtalk_ != nullptr) {
                dingtalk_->NotifyAlarm(a.label.c_str());
            }
        });
        alarm_manager_->Start();

        auto& mcp = McpServer::GetInstance();
        mcp.AddTool("self.alarm.set",
            "设置一个闹钟/定时提醒。用于'X 分钟后提醒我'或'每天 HH:MM 提醒'。\n"
            "Args:\n"
            "  `type`: 'relative' 表示从现在起 N 分钟后提醒(一次性); 'absolute' 表示每天 HH:MM 提醒。\n"
            "  `value`: relative 用分钟数(如 '5'); absolute 用 'HH:MM'(如 '07:30')。\n"
            "  `label`: 提醒内容(如 '喝水'), 可省略。\n"
            "  `song`: 指定铃声歌曲名(如 '晴天.mp3'), 可省略; 省略时到点随机播放。\n"
            "Return: 创建的闹钟编号及说明。",
            PropertyList({
                Property("type", kPropertyTypeString),
                Property("value", kPropertyTypeString),
                Property("label", kPropertyTypeString, std::string("")),
                Property("song", kPropertyTypeString, std::string(""))
            }),
            [this](const PropertyList& props) -> ReturnValue {
                auto type = props["type"].value<std::string>();
                auto value = props["value"].value<std::string>();
                auto label = props["label"].value<std::string>();
                auto song = props["song"].value<std::string>();
                AlarmType t = (type == "absolute") ? kAlarmTypeAbsolute : kAlarmTypeRelative;
                int sec = 0;
                if (t == kAlarmTypeRelative) {
                    sec = atoi(value.c_str()) * 60;   // 分钟 -> 秒
                } else {
                    int hh = 0, mm = 0;
                    sscanf(value.c_str(), "%d:%d", &hh, &mm);
                    sec = hh * 3600 + mm * 60;        // HH:MM -> 当天秒数
                }
                // 用户语音说的歌名往往不准(如"晴天"vs"晴天.mp3"), 此处解析成本地准确文件名
                // 再持久化, 保证到点响铃能准确播中; 指定了歌但本地无匹配 -> 回退随机。
                std::string resolved;
                if (!song.empty() && GetMusicPlayer() != nullptr) {
                    resolved = GetMusicPlayer()->ResolveSong(song);
                }
                int id = alarm_manager_->Add(t, sec, label, resolved);
                std::string ring;
                if (resolved.empty()) {
                    ring = song.empty() ? "随机选歌" : ("随机选歌(未找到 \"" + song + "\")");
                } else {
                    ring = "铃声: " + resolved;
                }
                if (t == kAlarmTypeRelative) {
                    return std::string("已设置闹钟 #") + std::to_string(id) + ", 将于 " + value +
                           " 分钟后提醒 (" + ring + ")";
                }
                return std::string("已设置闹钟 #") + std::to_string(id) + ", 每天 " + value +
                       " 提醒 (" + ring + ")";
            });
        mcp.AddTool("self.alarm.list",
            "列出所有闹钟。返回 JSON 数组, 每条含 id/type/trigger_sec/label/enabled。",
            PropertyList(),
            [this](const PropertyList&) -> ReturnValue {
                return alarm_manager_->ListJson();
            });
        mcp.AddTool("self.alarm.remove",
            "按编号删除一个闹钟。id: 闹钟编号(见 self.alarm.list)。",
            PropertyList({ Property("id", kPropertyTypeInteger) }),
            [this](const PropertyList& props) -> ReturnValue {
                int id = props["id"].value<int>();
                bool ok = alarm_manager_->Remove(id);
                return ok ? std::string("已删除闹钟 #") + std::to_string(id)
                          : std::string("未找到编号为 ") + std::to_string(id) + " 的闹钟";
            });

        // 让 web 页面(上传页)能读写闹钟
        SetAlarmWebApi({
            .get_alarms_json = [this]() { return alarm_manager_->ListJson(); },
            .add_alarm       = [this](const std::string& type, int value_sec, const std::string& label,
                                       const std::string& song) {
                AlarmType t = (type == "absolute") ? kAlarmTypeAbsolute : kAlarmTypeRelative;
                return alarm_manager_->Add(t, value_sec, label, song);
            },
            .remove_alarm    = [this](int id) { return alarm_manager_->Remove(id); },
        });
    }

    // 到点提醒: 打断本地音乐 -> 播放铃声(音乐闹钟)。
    // 指定了 a.song 则优先播该歌；未指定或指定歌曲未找到则回退随机播放；仍失败或无歌退回内置提示音。
    // 复用现有播放链路(播放/唤醒打断/歌词显示均走原始逻辑), 声音明显且持续,
    // 用户唤醒词/按钮/说停即可打断响铃。
    void AlarmSpeak(const AlarmItem& a) {
        if (music_player_ != nullptr && music_player_->IsPlaying()) {
            music_player_->Stop();  // 闹钟优先: 先停掉用户正在听的歌
        }
        bool ringing = false;
        auto* player = GetMusicPlayer();  // 懒创建(首次响铃时建对象 + 扫描 SD 卡)
        if (player != nullptr && player->HasSongs()) {
            if (!a.song.empty()) {
                // 指定铃声: PlaySong 成功返回以"已开始播放"/"正在播放"开头；未找到则回退随机
                std::string r = player->PlaySong(a.song);
                ringing = (r.find("已开始播放") != std::string::npos ||
                           r.find("正在播放") != std::string::npos);
            }
            if (!ringing) {
                ringing = player->PlayRandom();
            }
        }
        if (!ringing) {
            StartAlarmChime(3);  // 无歌/启动失败兜底: 立即一声 + 每 1s 补 3 声(共 4 声, 比单声容易听到)
        }
        if (GetDisplay() != nullptr) {
            GetDisplay()->ShowNotification(a.label.empty() ? "⏰ 闹钟提醒" : a.label.c_str());
        }
    }

    // ---- 兜底长提示音: 无歌/播放失败时闹钟不能“一声就完”, 用周期定时器补几声 ----
    // esp_timer 回调(esp_timer 任务上下文)里再 Schedule 回主任务播报,
    // 与 PlaySound 常规调用保持同上下文, 不新增线程、不阻塞任何任务。
    static void OnAlarmChimeTimer(void* arg) {
        auto* self = static_cast<CompactWifiBoardS3CamAirobot*>(arg);
        if (self->alarm_chime_left_.load() <= 0) {
            self->StopAlarmChime();
            return;
        }
        self->alarm_chime_left_.fetch_sub(1);
        Application::GetInstance().Schedule([]() {
            Application::GetInstance().PlaySound(Lang::Sounds::OGG_POPUP);
        });
        if (self->alarm_chime_left_.load() <= 0) {
            self->StopAlarmChime();
        }
    }

    void StartAlarmChime(int extra_times) {
        StopAlarmChime();
        alarm_chime_left_ = extra_times;
        esp_timer_create_args_t args = {};
        args.callback = OnAlarmChimeTimer;
        args.arg = this;
        args.name = "alarm_chime";
        if (esp_timer_create(&args, &alarm_chime_timer_) == ESP_OK) {
            esp_timer_start_periodic(alarm_chime_timer_, 1000000);  // 每秒补一声
        }
    }

    void StopAlarmChime() {
        if (alarm_chime_timer_ != nullptr) {
            esp_timer_stop(alarm_chime_timer_);
            esp_timer_delete(alarm_chime_timer_);
            alarm_chime_timer_ = nullptr;
        }
        alarm_chime_left_ = 0;
    }
#endif  // CONFIG_XIAOZHI_AIROBOT_ENABLE_TF_CARD

    void InitializeEchoUart() {
        uart_config_t uart_config = {
            .baud_rate = ECHO_UART_BAUD_RATE,
            .data_bits = UART_DATA_8_BITS,
            .parity    = UART_PARITY_DISABLE,
            .stop_bits = UART_STOP_BITS_1,
            .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
            .source_clk = UART_SCLK_DEFAULT,
        };
        int intr_alloc_flags = 0;
        // TX buffer 传 BUF_SIZE(1024) 而非 0: 默认 0 只用 128B 硬件 FIFO,
        // web 摇杆 8Hz 心跳 + AI 指令同时涌来时 uart_write_bytes 会因 FIFO 满而阻塞
        // httpd 单任务, 导致 /uno GET/POST 串行排队变慢。分配软件环形缓冲可降低阻塞。
        ESP_ERROR_CHECK(uart_driver_install(ECHO_UART_PORT_NUM, BUF_SIZE * 2, BUF_SIZE, 0, NULL, intr_alloc_flags));
        ESP_ERROR_CHECK(uart_param_config(ECHO_UART_PORT_NUM, &uart_config));
        ESP_ERROR_CHECK(uart_set_pin(ECHO_UART_PORT_NUM, UART_ECHO_TXD, UART_ECHO_RXD, UART_ECHO_RTS, UART_ECHO_CTS));
        // 未接 Arduino 时 GPIO44(RX) 悬空, 噪声会触发 RX 中断风暴(偶发中断看门狗复位);
        // 内部上拉稳定电平; 接 Arduino 时上拉不影响正常通信
        gpio_set_pull_mode(UART_ECHO_RXD, GPIO_PULLUP_ONLY);
        if (xTaskCreate(UnoTxLoop, "uno_tx", 3072, nullptr, 4, &uno_tx_task) != pdPASS) {
            uno_tx_task = nullptr;
        }
        SendUartMessage("w2");
        // 启动 UART0 RX 解析任务, 读取 Arduino 回执(@busy/@done), 供 web /uno 接口查询下位机状态
        xTaskCreate(UnoStatusTask, "uno_status", 4096, this, 3, &uno_status_task_);
    }

    // 静态任务包装: 解析 Arduino 下位机回执
    static void UnoStatusTask(void* arg) {
        auto* self = static_cast<CompactWifiBoardS3CamAirobot*>(arg);
        self->UnoStatusLoop();
    }

    void UnoStatusLoop() {
        char line[64];
        UnoLineParser parser;
        while (true) {
            // 看门狗: @busy 后 30 秒未收到 @done(下位机复位/串口丢失)自动清零,
            // 防止状态卡死在 moving 导致 AI 无限轮询
            if (uno_busy_ && (esp_timer_get_time() - uno_busy_since_us_.load()) > 30LL * 1000 * 1000) {
                ESP_LOGW(TAG, "Uno @busy without @done for 30s, force clear");
                uno_busy_ = false;
                WebNotifyUnoStatus();
            }
            int len = uart_read_bytes(ECHO_UART_PORT_NUM, line, sizeof(line) - 1, pdMS_TO_TICKS(200));
            if (len <= 0) {
                continue;
            }
            // UART 不保证读到完整行，保留跨读取的半行并丢弃过长帧。
            bool status_changed = false;
            parser.Feed(line, static_cast<size_t>(len), [&](char* tok) {
                unsigned long diagnostic_id = 0;
                char diagnostic_result[12] = {};
                if (sscanf(tok, "@diag %lu %11s", &diagnostic_id, diagnostic_result) == 2) {
                    const int64_t now = esp_timer_get_time();
                    portENTER_CRITICAL(&uno_tx_mux);
                    if (uno_diag.id == diagnostic_id && uno_diag.state == UnoDiagnostic::kSent &&
                        now - uno_diag.started_us < kUnoDiagnosticTimeoutUs) {
                        if (strcmp(diagnostic_result, "ok") == 0) uno_diag.state = UnoDiagnostic::kOk;
                        else if (strcmp(diagnostic_result, "reject") == 0) uno_diag.state = UnoDiagnostic::kRejected;
                        uno_diag.completed_us = now;
                    }
                    portEXIT_CRITICAL(&uno_tx_mux);
                    LogCaptureAppend("[UNO] < %s\n", tok);
                } else if (strncmp(tok, "@busy", 5) == 0) {
                    uno_busy_ = true;
                    uno_busy_since_us_ = esp_timer_get_time();
                    std::lock_guard<std::mutex> lock(uno_status_mutex_);
                    uno_last_result_ = "busy";
                    if (tok[5] == ' ') {
                        uno_last_action_ = tok + 6;
                    }
                    status_changed = true;
                    LogCaptureAppend("[UNO] < %s\n", tok);
                } else if (strncmp(tok, "@stat ", 6) == 0) {
                    // 事件驱动的状态快照(速度/舵机变化时上报), 后续在此追加可选字段
                    int s = -1, v = -1;
                    if (sscanf(tok, "@stat s%d v%d", &s, &v) == 2) {
                        uno_speed_ = s;
                        uno_servo_ = v;
                        status_changed = true;
                        LogCaptureAppend("[UNO] < %s\n", tok);
                    }
                } else if (strncmp(tok, "@done", 5) == 0) {
                    uno_busy_ = false;
                    std::lock_guard<std::mutex> lock(uno_status_mutex_);
                    uno_last_result_ = "done";
                    if (tok[5] == ' ') {
                        uno_last_action_ = tok + 6;
                    }
                    status_changed = true;
                    LogCaptureAppend("[UNO] < %s\n", tok);
                }
            });
            // 状态变化时经 WebSocket 推送给 web 前端(锁已在上面作用域释放, 此处可安全读)
            if (status_changed) {
                WebNotifyUnoStatus();
            }
        }
    }

    // 发送 UART 指令并返回描述性结果(成功/失败), 避免 AI 看到 true/false 无法确认执行结果而重复调用
    // debounce=true 时对相同指令窗口内防抖(挡 AI 重复调用); web 遥感驾驶走 false(心跳可重复)。
    static std::string SendUartMessage(const char* command_str, bool debounce = true) {
        // 指令防抖：AI 无执行确认机制时可能反复调用相同工具(实测会重复调用几十次,
        // 间隔约 700-900ms)。相同指令在窗口内只发送一次，避免 Arduino 串口堆积重复指令。
        // 不同指令(动作切换/组合编排)不受影响，照常发送。
        // 窗口按命令类型区分: 动作类(go-*/tj-*)执行耗时长(特技最长约 7.5 秒), 窗口须大于
        // 服务端重试间隔; 状态类(servo-*/speed-*)瞬时生效, 1 秒足够。
        static char s_last_cmd[UnoTxQueue::kCommandSize] = {};
        static int64_t s_last_us = 0;
        const bool is_stop_command = strcmp(command_str, "drive-stop") == 0 ||
                                     strcmp(command_str, "go-stop-0") == 0 ||
                                     strcmp(command_str, "line-stop") == 0;
        if (is_stop_command) debounce = false;
        const int64_t now = esp_timer_get_time();
        const bool is_action = strncmp(command_str, "go-", 3) == 0 ||
                               strncmp(command_str, "tj-", 3) == 0;
        const int64_t window_us = is_action ? 3000000 : 1000000;
        bool duplicate = false;
        bool accepted = false;
        size_t cancelled = 0;
        portENTER_CRITICAL(&uno_tx_mux);
        if (debounce && strcmp(s_last_cmd, command_str) == 0 && now - s_last_us < window_us) {
            s_last_us = now;
            duplicate = true;
        } else if (uno_tx_task != nullptr && uno_tx_queue.Push(command_str, now)) {
            accepted = true;
            cancelled = uno_tx_queue.Cancelled();
            if (is_stop_command) {
                s_last_cmd[0] = '\0';
                s_last_us = 0;
            } else if (debounce) {
                memcpy(s_last_cmd, command_str, strlen(command_str) + 1);
                s_last_us = now;
            }
        }
        portEXIT_CRITICAL(&uno_tx_mux);
        if (duplicate) {
            LogCaptureAppend("[UNO] ! @%s （重复调用已忽略）\n", command_str);
            return std::string("重复调用已忽略，之前的指令已提交，无需等待、查询或再次调用: ") + command_str;
        }
        if (!accepted) {
            LogCaptureAppend("[UNO] x @%s （发送队列忙或不可用）\n", command_str);
            return std::string("指令发送失败，队列忙或不可用: ") + command_str;
        }
        if (cancelled != 0) LogCaptureAppend("[UNO] ! 停止取消 %u 条待发送动作\n", (unsigned)cancelled);
        xTaskNotifyGive(uno_tx_task);
        return std::string("指令已提交，无需等待、查询或再次调用: ") + command_str;
    }

    int GetServoHomeValue() const { return BaseRouter::ServoHome(); }

    // 统一发送入口：按当前启用底座分发（UNO 走串口队列；小车翻译为 ESP-NOW do 指令）。
    std::string SendBaseCommand(const std::string& cmd, bool debounce = true) {
        return base_.Send(cmd, debounce);
    }

    bool SetActiveBase(BaseKind kind) { return base_.SetActive(kind); }

    std::string BaseJson() { return base_.Json(); }

    std::string StartUnoDiagnostic(int angle) {
        if (uno_status_task_ == nullptr) return "{\"ok\":false,\"error\":\"receiver unavailable\"}";
        if (angle < -1 || angle > 180) return "{\"ok\":false,\"error\":\"invalid angle\"}";
        const int64_t now = esp_timer_get_time();
        uint32_t id = esp_random();
        if (id == 0) id = 1;
        char command[UnoTxQueue::kCommandSize];
        if (angle == -1) snprintf(command, sizeof(command), "diag %lu ping", (unsigned long)id);
        else snprintf(command, sizeof(command), "diag %lu servo %d", (unsigned long)id, angle);
        bool accepted = false;
        portENTER_CRITICAL(&uno_tx_mux);
        const bool busy = (uno_diag.state == UnoDiagnostic::kQueued || uno_diag.state == UnoDiagnostic::kSent) &&
                          now - uno_diag.started_us < kUnoDiagnosticTimeoutUs;
        if (!busy && uno_tx_task != nullptr && uno_tx_queue.Push(command, now)) {
            uno_diag.id = id;
            uno_diag.started_us = now;
            uno_diag.completed_us = 0;
            uno_diag.state = UnoDiagnostic::kQueued;
            accepted = true;
        }
        portEXIT_CRITICAL(&uno_tx_mux);
        if (!accepted) return "{\"ok\":false,\"error\":\"busy or unavailable\"}";
        xTaskNotifyGive(uno_tx_task);
        return std::string("{\"ok\":true,\"diagnostic_id\":") + std::to_string(id) + "}";
    }

    static std::string GetUnoDiagnostic(uint32_t id) {
        const int64_t now = esp_timer_get_time();
        UnoDiagnostic snapshot;
        portENTER_CRITICAL(&uno_tx_mux);
        if ((uno_diag.state == UnoDiagnostic::kQueued || uno_diag.state == UnoDiagnostic::kSent) &&
            now - uno_diag.started_us >= kUnoDiagnosticTimeoutUs) uno_diag.state = UnoDiagnostic::kTimeout;
        snapshot = uno_diag;
        portEXIT_CRITICAL(&uno_tx_mux);
        if (id == 0 || id != snapshot.id) return "{\"ok\":false,\"error\":\"unknown diagnostic\"}";
        const char* state = "unknown";
        switch (snapshot.state) {
            case UnoDiagnostic::kQueued: state = "queued"; break;
            case UnoDiagnostic::kSent: state = "sent"; break;
            case UnoDiagnostic::kOk: state = "ok"; break;
            case UnoDiagnostic::kRejected: state = "rejected"; break;
            case UnoDiagnostic::kTimeout: state = "timeout"; break;
            case UnoDiagnostic::kFailed: state = "failed"; break;
            default: break;
        }
        const int64_t elapsed = (snapshot.completed_us ? snapshot.completed_us : now) - snapshot.started_us;
        return std::string("{\"ok\":true,\"state\":\"") + state + "\",\"elapsed_ms\":" +
               std::to_string(elapsed / 1000) + "}";
    }

    // 设置头部舵机回正角度: 存 NVS + 下发给当前底座, 返回统一 JSON(web /uno 调用)。
    // 说明: 响应须与其它 uno 接口一致(JSON 对象), 否则前端 JSON.parse(裸文本) 抛异常,
    // 导致回执匹配(id 注入)与响应处理全部失效(此前返回"指令已发送: ..."裸字符串)。
    std::string SetServoHome(int value) {
        if (value < 0) value = 0;
        if (value > 180) value = 180;
        Settings settings("servo", true);
        settings.SetInt("home", value);
        std::string cmd = "servo-home-set " + std::to_string(value);
        if (base_.Active() == BaseKind::kCar) {
            // web 回调在 httpd 任务：不能直接操作 ESP-NOW 传输层（非线程安全），
            // 切回主任务下发；节点当前不在线也不报错——NVS 已存，节点上线（online 事件）
            // 时主控会自动补发，保证车端 EEPROM 与主控 NVS 最终一致。
            if (espnow_home_ != nullptr && espnow_home_->HasNode(BaseRouter::kCarNodeId)) {
                Application::GetInstance().Schedule([this, cmd]() { base_.Send(cmd, false); });
            }
            return "{\"ok\":true,\"msg\":\"已保存，小车上线后自动同步\"}";
        }
        std::string msg = SendBaseCommand(cmd, false);
        if (msg.find("失败") != std::string::npos) {
            return std::string("{\"ok\":false,\"error\":\"") + msg + "\"}";
        }
        return std::string("{\"ok\":true,\"msg\":\"") + msg + "\"}";
    }

    // 读取已保存的头部回正角度(默认 82), 返回 JSON(web /uno 调用)。
    std::string GetServoHome() {
        return std::string("{\"value\":") + std::to_string(GetServoHomeValue()) + "}";
    }

    // 开机应用: 把 NVS 保存的回正角度下发给当前底座(断电重启仍保持用户设置)。
    void ApplyServoHome() {
        int v = GetServoHomeValue();
        std::string cmd = "servo-home-set " + std::to_string(v);
        SendBaseCommand(cmd, false);
        ESP_LOGI(TAG, "Servo home applied: %d", v);
    }

    // 汇总下位机状态为 JSON(mode/action/speed/servo, 供 web /uno 接口读取下位机状态)。
    // 按当前启用底座分派：UNO 读串口回执状态；car 读 ESP-NOW 节点 5 的状态缓存。
    std::string UnoStatusJson() {
        if (base_.Active() == BaseKind::kCar) {
            return base_.CarStatusJson();
        }
        std::string mode, action;
        {
            std::lock_guard<std::mutex> lock(uno_status_mutex_);
            action = uno_last_action_;
        }
        if (uno_busy_) {
            mode = (action == "line-follow") ? "line_follow" : "moving";
        } else {
            mode = "idle";
        }
        int speed = uno_speed_.load();
        int servo = uno_servo_.load();
        auto root = cJSON_CreateObject();
        cJSON_AddStringToObject(root, "base", "uno");
        cJSON_AddStringToObject(root, "mode", mode.c_str());
        cJSON_AddStringToObject(root, "action", action.c_str());
        if (speed >= 0) cJSON_AddNumberToObject(root, "speed", speed);
        else cJSON_AddNullToObject(root, "speed");
        if (servo >= 0) cJSON_AddNumberToObject(root, "servo", servo);
        else cJSON_AddNullToObject(root, "servo");
        auto str = cJSON_PrintUnformatted(root);
        std::string result(str);
        cJSON_free(str);
        cJSON_Delete(root);
        return result;
    }

    void InitializeUnoTools() {
        base_.Bind([this](const std::string& cmd, bool debounce) { return SendUartMessage(cmd.c_str(), debounce); },
                   [this]() { return espnow_home_.get(); },
                   [this]() { WebNotifyUnoStatus(); });
        base_.Load();
        auto& mcp_server = McpServer::GetInstance();

        mcp_server.AddTool(
            "self.uno.action",
            "麦克纳姆轮机器人控制。指令提交后无需等待、查询或重复调用，请继续处理用户请求。action: 0=停止(瞬时完成),1=前进,2=后退,3=左转,4=右转,5=左移,6=右移,7=左上斜移,8=右上斜移,9=左下斜移,10=右下斜移; steps: 动作执行步数(1-100, 越大动作时间越长; 左转/右转每步 0.01 秒, 其它动作每步 0.1 秒)",
            PropertyList({Property("action", kPropertyTypeInteger, 0),
                          Property("steps", kPropertyTypeInteger, 10, 1, 100)}),
            [this](const PropertyList& properties) -> ReturnValue {
                int action_type = properties["action"].value<int>();
                int steps = properties["steps"].value<int>();
                if (base_.Active() == BaseKind::kCar) {
                    // ESP-NOW 小车底座：仅支持 stop/forward/back/left/right（0~4）；
                    // steps → duration_ms 定时自动停；无 duration 的心跳驱动由 web 发送。
                    if (action_type < 0 || action_type > 4) {
                        return std::string("当前底座(ESP-NOW 小车)不支持平移/斜移动作(仅 0-4)");
                    }
                    if (action_type == 0) {
                        return SendBaseCommand("drive-stop", false);
                    }
                    static const char* kCarActions[] = {"stop", "forward", "back", "left", "right"};
                    int speed = uno_speed_.load();
                    if (speed < 70 || speed > 255) speed = 200;
                    int duration_ms = steps * 100;
                    if (duration_ms < 100) duration_ms = 100;
                    if (duration_ms > 10000) duration_ms = 10000;
                    return base_.SendCarDrive(kCarActions[action_type], speed, duration_ms);
                }
                const char* action_str = nullptr;
                switch (action_type) {
                    case 0: action_str = "stop"; break;
                    case 1: action_str = "forward"; break;
                    case 2: action_str = "back"; break;
                    case 3: action_str = "left"; break;
                    case 4: action_str = "right"; break;
                    case 5: action_str = "leftmove"; break;
                    case 6: action_str = "rightmove"; break;
                    case 7: action_str = "leftup"; break;
                    case 8: action_str = "rightup"; break;
                    case 9: action_str = "leftdown"; break;
                    case 10: action_str = "rightdown"; break;
                    default: action_str = "stop"; break;
                }
                const bool is_stop = (strcmp(action_str, "stop") == 0);
                const bool is_turn =
                    (strcmp(action_str, "left") == 0 || strcmp(action_str, "right") == 0);
                // 停止是瞬时的(下位机 stopMove 立即刹车, 后面的 delay(t) 只是白等): 强制 steps=0,
                // 下位机 stopMove(0) 立即刹停并立即回 @done，不让 Arduino 白阻塞 steps*100ms。
                if (is_stop) {
                    steps = 0;
                }
                // 左/右转在下位机侧是每步 10ms(其它动作 100ms)，而 AI 常用默认 steps=10 -> 实际
                // 只转 100ms，短到几乎看不出转动，也容易让 AI 误判"没执行"而反复调用确认。
                // 与网页端左转的最小有效时长(250ms)对齐: 低于 25 步按 25 步执行。
                if (is_turn && steps < 25) {
                    steps = 25;
                }
                char cmd[32];
                snprintf(cmd, sizeof(cmd), "go-%s-%d", action_str, steps);
                return SendUartMessage(cmd, !is_stop);
            });

        mcp_server.AddTool(
            "self.uno.servo",
            "头部舵机控制，调用一次即转到指定角度。180度舵机，大于回正角向左转，小于回正角向右转。"
            "注意：回正请调用 self.uno.servo_home（按已存储的回正角），不要用本工具写死 82 度。degree: 0-180",
            PropertyList({Property("degree", kPropertyTypeInteger, 82, 0, 180)}),
            [this](const PropertyList& properties) -> ReturnValue {
                int degree = properties["degree"].value<int>();
                char cmd[16];
                snprintf(cmd, sizeof(cmd), "servo-%d", degree);
                return SendBaseCommand(cmd);
            });

        mcp_server.AddTool(
            "self.uno.servo_home",
            "头部舵机回正：转到设备已存储的回正角度（不是固定 82 度）。"
            "用户说“回正/头回正”时调用本工具，调用一次即可、无需重复调用。",
            PropertyList(),
            [this](const PropertyList& properties) -> ReturnValue {
                (void)properties;
                if (base_.Active() == BaseKind::kCar) {
                    // 小车按主控 NVS 的权威回正角回正（同时校准车端 EEPROM）
                    return SendBaseCommand("servo-home-set " + std::to_string(GetServoHomeValue()), false);
                }
                return SendBaseCommand("servo-home");
            });

        mcp_server.AddTool(
            "self.uno.servo_home_set",
            "设置头部舵机回正角度（0-180）并立即转到该角度；值存入设备 NVS/EEPROM，断电保留。"
            "用户说“把回正角度设为 XX / 设置回正角”时调用，调用一次即可、无需重复调用。",
            PropertyList({Property("degree", kPropertyTypeInteger, 82, 0, 180)}),
            [this](const PropertyList& properties) -> ReturnValue {
                int degree = properties["degree"].value<int>();
                if (degree < 0) degree = 0;
                if (degree > 180) degree = 180;
                std::string r = SetServoHome(degree);
                if (r.find("\"ok\":true") != std::string::npos) {
                    return std::string("回正角度已设为 ") + std::to_string(degree) +
                           " 并已同步到当前底座，调用一次即可、无需重复调用。";
                }
                return std::string("设置回正角度失败：") + r;
            });

        mcp_server.AddTool(
            "self.uno.teji",
            "执行特技，提交后无需等待、查询或重复调用，请继续处理用户请求。action: 1摇头 2闪电走位 3转圈 4蛇形走位 5调头 6开灯 7关灯（开关灯仅 ESP-NOW 小车底座支持）",
            PropertyList({Property("action", kPropertyTypeInteger, 1)}),
            [this](const PropertyList& properties) -> ReturnValue {
                int action = properties["action"].value<int>();
                if (base_.Active() == BaseKind::kUno && (action == 6 || action == 7)) {
                    return std::string("当前底座(Arduino UNO)不支持开灯/关灯，请先切到 ESP-NOW 小车底座");
                }
                const char* action_str = nullptr;
                switch (action) {
                    case 1: action_str = "yaotou"; break;
                    case 2: action_str = "shandian"; break;
                    case 3: action_str = "zhuanquan"; break;
                    case 4: action_str = "sxzw"; break;
                    case 5: action_str = "diaotou"; break;
                    case 6: action_str = "ledon"; break;
                    case 7: action_str = "ledoff"; break;
                    default: action_str = "yaotou"; break;
                }
                char cmd[32];
                snprintf(cmd, sizeof(cmd), "tj-%s", action_str);
                return SendBaseCommand(cmd);
            });

        mcp_server.AddTool(
            "self.uno.speed",
            "机器人速度控制。speed: 100-255",
            PropertyList({Property("speed", kPropertyTypeInteger, 200, 100, 255)}),
            [this](const PropertyList& properties) -> ReturnValue {
                int speed = properties["speed"].value<int>();
                char cmd[16];
                snprintf(cmd, sizeof(cmd), "speed-%d", speed);
                return SendBaseCommand(cmd);
            });

        mcp_server.AddTool(
            "self.uno.line_follow",
            "巡线模式控制：让机器人沿地面黑线自动行驶。action: 1=开始巡线, 0=停止巡线。"
            "调用一次即开始/停止，不要重复调用；巡线结束(丢线超时/超时上限)会自动停止。",
            PropertyList({Property("action", kPropertyTypeInteger, 1)}),
            [this](const PropertyList& properties) -> ReturnValue {
                if (base_.Active() == BaseKind::kCar) {
                    return std::string("当前底座(ESP-NOW 小车)不支持巡线模式");
                }
                int action = properties["action"].value<int>();
                return SendUartMessage(action == 1 ? "line-start" : "line-stop");
            });

        // 让 web 摇杆页面能连续控制下位机(/uno REST 接口)
        SetUnoWebApi({
            .send_drive = [this](const std::string& cmd) {
                // drive-* 是 web 遥感保活心跳(必须持续发送, Arduino 1500ms 无心跳会自动停),
                // 故绕过 1 秒防抖; 其它点命令(speed-*/servo-* 等)幂等, 短时相同不重复下发。
                bool is_drive_pulse = (cmd.rfind("drive-", 0) == 0);
                if (base_.Active() == BaseKind::kCar) {
                    // web 回调在 httpd 任务；ESP-NOW 传输层（pending_/重传定时器）不是线程安全的，
                    // 切回主任务再发（与 AI 工具/底座切换同一上下文），4Hz 心跳延迟可忽略。
                    if (!espnow_home_ || !espnow_home_->HasNode(BaseRouter::kCarNodeId)) {
                        return std::string("指令发送失败，ESP-NOW 小车节点未登记: ") + cmd;
                    }
                    Application::GetInstance().Schedule([this, cmd, is_drive_pulse]() {
                        base_.Send(cmd, !is_drive_pulse);
                    });
                    return std::string("指令已提交，无需等待、查询或再次调用: ") + cmd;
                }
                return SendBaseCommand(cmd, !is_drive_pulse);
            },
            .get_status = [this]() { return UnoStatusJson(); },
            .start_diagnostic = [this](int angle) { return StartUnoDiagnostic(angle); },
            .get_diagnostic = [](uint32_t id) { return GetUnoDiagnostic(id); },
            .set_servo_home = [this](int value) { return SetServoHome(value); },
            .get_servo_home = [this]() { return GetServoHome(); },
            .on_client_change = [this](int count) {
                // web 控制页 WS 连接数变化: 遥控期间保持 WiFi 性能模式。
                // 待机态是 WIFI_PS_MAX_MODEM, WS 帧要等 DTIM beacon 才下发, 实测有几百毫秒延迟。
                web_control_active_ = (count > 0);
                // 最后一个控制页断开（关页面/断网）：把视频流停掉，
                // 否则相机会一直留在 JPEG 模式，拍照也没有 LCD 预览了。
                if (count == 0 && LocalVideoStreamRunning()) {
                    VideoStreamStop();
                }
                // 连接建立后立即提升; 断开后主动降回省电(否则会一直停在性能模式)
                SetPowerSaveLevel(web_control_active_ ? PowerSaveLevel::PERFORMANCE
                                                      : PowerSaveLevel::LOW_POWER);
            },
            .get_base = [this]() { return BaseJson(); },
            .set_base = [this](const std::string& b) {
                BaseKind kind;
                if (b == "uno") {
                    kind = BaseKind::kUno;
                } else if (b == "car") {
                    kind = BaseKind::kCar;
                } else {
                    return std::string("{\"ok\":false,\"error\":\"invalid base\"}");
                }
                // WS 回调在 httpd 任务：切回主任务执行发送/NVS/状态推送
                Application::GetInstance().Schedule([this, kind]() { SetActiveBase(kind); });
                return std::string("{\"ok\":true,\"base\":\"") + b + "\"}";
            },
        });
        // 网页实时视频流：勾选才切 JPEG + 起 /stream，取消就切回 RGB565（拍照与 LCD 预览恢复）
        SetVideoWebApi({
            .start = [this]() { return VideoStreamStart(); },
            .stop = [this]() { return VideoStreamStop(); },
            .get_cfg = [this]() { return VideoCfgJson(); },
            .set_cfg = [this](int size, int fps, int quality, int flip) {
                return VideoCfgApply(size, fps, quality, flip);
            },
        });
        ApplyServoHome();   // 开机把 NVS 保存的回正角度下发给下位机
    }

    // ---- 网页实时视频流 ----

    // ---- 实时视频的可调参数（网页「⚙️ 视频设置」改，存 NVS，不用重烧固件）----
    // size   ：画面尺寸（0=320×240 更流畅 / 1=640×480 默认 / 2=800×600 更清晰）
    // fps    ：帧率上限（改完下一帧立即生效，不用重启流）
    // quality：JPEG 质量（数字越大越糊、单帧越小、延时越低；10≈清晰 20≈标准 30≈省流）
    // 三项都是「只写 sensor 寄存器」，不重 init 相机（见下方 ApplyVideoSensorParams）。
    struct VideoCfg {
        int size = 1;
        int fps = 20;
        int quality = 12;
    };
    VideoCfg video_cfg_;

    // 相机初始化时就用的"最大档"分辨率：
    // 帧缓冲 fb_size = 宽 × 高 / 5 是按「初始化时的分辨率」算的（cam_hal.c:588），
    // 所以按最大档初始化（SVGA 800×600 → 96KB PSRAM），运行时就能用 sensor 的
    // set_framesize 在 [QVGA..SVGA] 里随便切，而不用重启相机。
    // 反例：按当前分辨率初始化再往大改 → cam_hal 的 FB-OVF 检查会 ll_cam_stop() 停摆。
    // 必须 >= VideoFrameSizeOf(2)。
    static constexpr framesize_t kVideoMaxFrameSize = FRAMESIZE_SVGA;

    // 不推流时的"拍照参数"：分辨率 VGA + JPEG 质量 12。
    // 与以前「停流时切回 RGB565」得到的画面完全一致（那时 init 固定 VGA、quality 12）。
    static constexpr framesize_t kPhotoFrameSize = FRAMESIZE_VGA;
    static constexpr int kPhotoQuality = 12;

    static framesize_t VideoFrameSizeOf(int size) {
        switch (size) {
            case 0: return FRAMESIZE_QVGA;  // 320×240
            case 2: return FRAMESIZE_SVGA;  // 800×600
            default: return FRAMESIZE_VGA;  // 640×480
        }
    }

    // 动态切换视频分辨率：只写 sensor 寄存器，不重启相机、不断流（下一帧生效）。
    // 前提是目标分辨率不超过初始化时的 kVideoMaxFrameSize（否则帧缓冲装不下）。
    void ApplyVideoFramesize() {
        if (sensor_t *s = esp_camera_sensor_get()) {
            s->set_framesize(s, VideoFrameSizeOf(video_cfg_.size));
        }
    }

    // 把 sensor 调成「推流」参数：用户设的分辨率 + JPEG 质量。
    // 两次 I2C 寄存器写，不分配任何内存、不重启相机（这是本板不再 Reinit 的基础）。
    void ApplyVideoSensorParams() {
        if (sensor_t *s = esp_camera_sensor_get()) {
            s->set_framesize(s, VideoFrameSizeOf(video_cfg_.size));
            s->set_quality(s, video_cfg_.quality);
        }
    }

    // 把 sensor 调回「拍照」参数（VGA + 质量 12）：不推流时待命用，
    // 保证网页拍照/AI 拍照的分辨率与画质和以前一致（不受视频设置影响）。
    void ApplyPhotoSensorParams() {
        if (sensor_t *s = esp_camera_sensor_get()) {
            s->set_framesize(s, kPhotoFrameSize);
            s->set_quality(s, kPhotoQuality);
        }
    }

    void ClampVideoCfg() {
        if (video_cfg_.size < 0) video_cfg_.size = 0;
        if (video_cfg_.size > 2) video_cfg_.size = 2;
        if (video_cfg_.fps < 1) video_cfg_.fps = 1;
        if (video_cfg_.fps > 30) video_cfg_.fps = 30;
        if (video_cfg_.quality < 4) video_cfg_.quality = 4;
        if (video_cfg_.quality > 63) video_cfg_.quality = 63;
    }

    void LoadVideoCfg() {
        Settings s("video", false);
        video_cfg_.size = s.GetInt("size", 1);
        video_cfg_.fps = s.GetInt("fps", 20);
        video_cfg_.quality = s.GetInt("quality", 12);
        ClampVideoCfg();
        LocalVideoStreamSetFps(video_cfg_.fps);  // 让流模块的运行帧率与配置一致
    }

    void SaveVideoCfg() {
        Settings s("video", true);
        s.SetInt("size", video_cfg_.size);
        s.SetInt("fps", video_cfg_.fps);
        s.SetInt("quality", video_cfg_.quality);
    }

    // 镜像/翻转：与 MCP 工具 self.camera.set_flip 共用同一份 NVS（命名空间 camera 的 flip 键），
    // 这样网页改的、AI 工具改的、开机读回的是同一个值，不会两套配置打架。
    // flip 位含义：bit0 = 左右镜像，bit1 = 上下翻转。
    // 注意：翻转值**不做内存缓存**。因为 MCP 工具 self.camera.set_flip 会自己直接写
    // sensor + NVS（不经过下面的 SetCameraFlip），缓存会过期 → 网页弹窗显示旧值、
    // 判断“有没有变化”也会判错。这里每次直接读 NVS（几十微秒，可忽略）。
    int GetCameraFlip() {
        Settings s("camera", false);
        return s.GetInt("flip", 0);
    }

    void SetCameraFlip(int mode) {
        if (mode < 0) mode = 0;
        if (mode > 3) mode = 3;
        if (camera_ != nullptr) {
            // 只改 sensor 寄存器，立即生效（不用重开相机，视频画面当场就翻）
            camera_->SetHMirror(mode & 1);
            camera_->SetVFlip((mode & 2) != 0);
        }
        Settings s("camera", true);
        s.SetInt("flip", mode);
    }

    // 四项参数都是原地生效：响应里不再需要 size_changed（改分辨率也不用重连 <img>，
    // 因为 MJPEG 每帧是独立 JPEG 自带尺寸，浏览器逐帧替换）。
    std::string VideoCfgJson() {
        return std::string("{\"ok\":true,\"size\":") + std::to_string(video_cfg_.size) +
               ",\"fps\":" + std::to_string(video_cfg_.fps) +
               ",\"quality\":" + std::to_string(video_cfg_.quality) +
               ",\"flip\":" + std::to_string(GetCameraFlip()) + "}";
    }

    // 网页保存参数：帧率/镜像/JPEG 质量都立即生效；只有画面尺寸需要重建相机，
    // 正在播时顺带重启流（前端拿到 ok 后重连 <img>）。
    // 网页保存参数：四项都即时生效（详见各分支注释）。
    // 关键：**先算有没有真的变化**——没变就不写 NVS、不写 sensor 寄存器，
    // 避免“什么都没改也点一下应用”带来的 flash 磨损、I2C 抖动和画面闪动。
    std::string VideoCfgApply(int size, int fps, int quality, int flip) {
        const VideoCfg old = video_cfg_;   // 旧值（clamp 之后再比较，判断才准）
        video_cfg_.size = size;
        video_cfg_.fps = fps;
        video_cfg_.quality = quality;
        ClampVideoCfg();
        const bool size_changed = (video_cfg_.size != old.size);
        const bool quality_changed = (video_cfg_.quality != old.quality);
        const bool fps_changed = (video_cfg_.fps != old.fps);
        const bool flip_changed = (flip != GetCameraFlip());  // 读 NVS，不缓存（见 GetCameraFlip 注释）
        // NVS 只在有变化时落盘（写入有磨损寿命，而且会阻塞）
        if (size_changed || quality_changed || fps_changed || flip_changed) {
            SaveVideoCfg();
        }
        if (fps_changed) {
            LocalVideoStreamSetFps(video_cfg_.fps);  // 帧率不用重启就生效
        }
        if (flip_changed) {
            SetCameraFlip(flip);                     // 镜像/翻转立即生效（与是否在播无关）
        }
        // JPEG 质量只写 sensor 寄存器（ov2640.c 的 set_quality 就一行 write_reg），
        // 不参与帧缓冲分配 → 推流中改也不用重启相机，下一帧就是新画质。
        if (quality_changed && LocalVideoStreamRunning()) {
            if (sensor_t *s = esp_camera_sensor_get()) {
                s->set_quality(s, video_cfg_.quality);
            }
        }
        // 画面尺寸也走动态切换：帧缓冲按 kVideoMaxFrameSize 分配好了，
        // 只要不超过它就能用 sensor 的 set_framesize 直接换 → 不重启相机、不断流。
        if (size_changed && LocalVideoStreamRunning()) {
            ApplyVideoFramesize();
        }
        return VideoCfgJson();
    }

    // 开启：把 sensor 切到推流参数（分辨率+质量，两次寄存器写）→ 起独立 /stream 服务（端口 81）。
    // 关闭：停 /stream → sensor 复位成拍照参数（VGA + 质量 12）。
    // ⚠ 两边都**不 Reinit 相机**：像素格式全程是 JPEG，切换不再申请任何大块内存，
    //   也就不会再有「切换失败 → 相机卡死 → 拍照/视频全废」这个故障面（见踩坑 22）。
    // 说明：没有浏览器连着 /stream 时不会抓帧，所以只有真有人看时才占射频/CPU。
    std::string VideoStreamStart() {
        if (LocalVideoStreamRunning()) {
            return "{\"ok\":true,\"msg\":\"视频已在运行\"}";
        }
        if (camera_ == nullptr) {
            return "{\"ok\":false,\"error\":\"相机不可用\"}";
        }
        // 只改 sensor 寄存器：分辨率 + JPEG 质量（都立即生效，不重启相机、不断流）
        ApplyVideoSensorParams();
        // 视频流对延时敏感：待机态 WIFI_PS_MAX_MODEM 会让帧等 DTIM beacon（几百毫秒）
        SetPowerSaveLevel(PowerSaveLevel::PERFORMANCE);
        if (!LocalVideoStreamStart([this](float fps, int w, int h) {
                WebNotifyVideoStat(fps, w, h, fps > 0.0f);
            })) {
            ApplyPhotoSensorParams();  // 服务没起来：恢复拍照参数，不影响其它功能
            SetPowerSaveLevel(web_control_active_ ? PowerSaveLevel::PERFORMANCE
                                                 : PowerSaveLevel::LOW_POWER);
            return "{\"ok\":false,\"error\":\"启动视频服务失败\"}";
        }
        ESP_LOGI(TAG, "video stream started (jpeg mode)");
        return "{\"ok\":true,\"msg\":\"视频已开启\"}";
    }

    std::string VideoStreamStop() {
        LocalVideoStreamStop();
        WebNotifyVideoStat(0.0f, 0, 0, false);  // 立即把角标收回"--"，不等统计回调
        // 把 sensor 复位成拍照参数（VGA + 质量 12）：与以前「切回 RGB565」得到的画面一致；
        // 相机不动、不释放、不重 init，所以这一步不可能失败。
        ApplyPhotoSensorParams();
        // 恢复原有省电策略：若 web 控制页还连着则保持性能模式
        SetPowerSaveLevel(web_control_active_ ? PowerSaveLevel::PERFORMANCE
                                             : PowerSaveLevel::LOW_POWER);
        ESP_LOGI(TAG, "video stream stopped");
        return "{\"ok\":true,\"msg\":\"视频已关闭\"}";
    }

    // ---- ESP-NOW 居家节点 ----

    // 事件播报：仅待机时播（不打断对话），同节点同音频 10 秒冷却
    // （冷却按 (节点, 音频名)：我的家四路传感器同时命中时不得互相压制）
    // 把 /sdcard/announce 里实际有哪些文件打出来：排查“文件到底传到哪了 / 名字对不对”
    // 最直接的一行（走 ESP-NOW TAG，已单独放开到 INFO，网页日志一定能看到）。
    void LogAnnounceDir() {
        DIR* dir = opendir("/sdcard/announce");
        if (dir == nullptr) {
            ESP_LOGE(TAG_ESPNOW, "提示音目录 /sdcard/announce 打不开(没插卡? 目录不存在?)");
            return;
        }
        // 固定缓冲拼文件名：这里刻意不用 std::string —— 报错路径（没插卡 / 文件名异常）
        // 往往正是内存紧张的时候，绝不在这个时机做堆分配。
        char names[8 * 32 + 1] = {0};
        size_t used = 0;
        int count = 0;
        struct dirent* e = nullptr;
        while ((e = readdir(dir)) != nullptr) {
            if (e->d_name[0] == '.') {
                continue;  // 跳过 . 与 ..
            }
            if (count < 8) {
                size_t need = strlen(e->d_name);
                if (used + need + 1 < sizeof(names)) {
                    memcpy(names + used, e->d_name, need);
                    used += need;
                    names[used++] = ' ';
                    names[used] = '\0';
                }
            }
            count++;
        }
        closedir(dir);
        ESP_LOGE(TAG_ESPNOW, "提示音目录 /sdcard/announce: %d 个文件 %s", count,
                 (names[0] == '\0') ? "(空)" : names);
    }

    // 设备状态转中文名：排查“播报被跳过”时必须知道到底是哪个状态把播报堵住了
    // （用户看到屏幕是待机，但状态机可能停在 Listening/Connecting/Notifying）。
    static const char* DeviceStateName(DeviceState s) {
        switch (s) {
            case kDeviceStateUnknown: return "未知";
            case kDeviceStateStarting: return "启动中";
            case kDeviceStateWifiConfiguring: return "配网中";
            case kDeviceStateIdle: return "待机";
            case kDeviceStateConnecting: return "连接中";
            case kDeviceStateListening: return "聆听中";
            case kDeviceStateSpeaking: return "说话中";
            case kDeviceStateNotifying: return "通知中";
            case kDeviceStateUpgrading: return "升级中";
            case kDeviceStateActivating: return "激活中";
            case kDeviceStateAudioTesting: return "音频测试";
            case kDeviceStateFatalError: return "致命错误";
        }
        return "?";
    }

    // 返回 true 仅表示“真的播起来了”。调用方（安全事件）据此决定是否回退内置提示音：
    // 文件不存在 / 正在冷却 / 播放器不可用时必须能听懂，不能静默。
    // 同一 (节点, 音频名) 是否还在播报冷却窗口内。
    // 节点对同一条事件会连发 3 次（防丢包），这里必须能识别“就是刚刚那条”，
    // 否则安全事件会走“mp3 → 冷却失败 → 回退内置音”的路径，听起来像重复报警。
    bool AnnounceCooling(int node_id, const char* name) {
        int64_t now = EspNowHome::NowMs();
        for (const auto& c : announce_cool_) {
            if (c.used && c.node_id == node_id && strcmp(name, c.name) == 0 &&
                (now - c.ts_ms) < kAnnounceCooldownMs) {
                return true;
            }
        }
        return false;
    }

    bool Announce(int node_id, const char* name) {
#ifdef CONFIG_XIAOZHI_AIROBOT_ENABLE_TF_CARD
        if (!sd_card_mounted_) return false;
        if (node_id < 1 || node_id > EspNowHome::kMaxNodes) {
            ESP_LOGE(TAG_ESPNOW, "播报跳过: 节点号非法 (node=%d)", node_id);
            return false;
        }
        // 必须走 GetMusicPlayer() 懒创建：music_player_ 原本只在“放过歌 / 闹钟响过 /
        // 网页上传过文件”之后才被创建。用户插卡拷好提示音、开机直接挥手触发时，
        // 这里 music_player_ 还是 nullptr → 播报被静默跳过（而且日志是 WARN，
        // 网页日志默认级别是 ERROR，用户什么都看不到）→ 现象就是“从来没播报过、也没日志”。
        LocalMusicPlayer* player = GetMusicPlayer();
        if (player == nullptr) {
            ESP_LOGE(TAG_ESPNOW, "播报跳过: 播放器创建失败(未插卡?)");
            return false;
        }
        // 对话/播报中不插嘴：本地播放本身会把状态钉在 Speaking，天然串行
        if (Application::GetInstance().GetDeviceState() != kDeviceStateIdle) {
            // 打具体状态：只说“设备忙”无法判断是说话中、聆听中还是卡在连接中
            ESP_LOGI(TAG_ESPNOW, "播报跳过: 设备忙(状态=%s), %s",
                     DeviceStateName(Application::GetInstance().GetDeviceState()), name);
            return false;
        }
        int64_t now = EspNowHome::NowMs();
        if (AnnounceCooling(node_id, name)) {
            ESP_LOGI(TAG_ESPNOW, "播报跳过: 冷却中, %s", name);
            return false;
        }
        if (player->PlayAnnounce(name)) {
            // 只有真的播起来才记冷却；同一 (节点,名字) 覆盖旧槽位，不刷爆表
            AnnounceCool* slot = nullptr;
            for (auto& c : announce_cool_) {
                if (c.used && c.node_id == node_id && strcmp(name, c.name) == 0) {
                    slot = &c;
                    break;
                }
            }
            if (slot == nullptr) {
                for (auto& c : announce_cool_) {
                    if (!c.used) {
                        slot = &c;
                        break;
                    }
                }
            }
            if (slot == nullptr) {
                slot = &announce_cool_[announce_cool_pos_];
                announce_cool_pos_ = (announce_cool_pos_ + 1) % kAnnounceCoolSlots;
            }
            slot->used = true;
            slot->node_id = node_id;
            snprintf(slot->name, sizeof(slot->name), "%s", name);
            slot->ts_ms = now;
            ESP_LOGI(TAG_ESPNOW, "播报开始: %s.mp3", name);
            return true;
        } else {
            ESP_LOGE(TAG_ESPNOW,
                     "播报失败: 打不开 /sdcard/announce/%s.mp3 (文件不存在/未插卡? "
                     "从网页「歌曲管理」下方的提示音槽位上上传)",
                     name);
            LogAnnounceDir();  // 顺带列出目录里到底有什么，方便对照文件名
            return false;
        }
#else
        (void)node_id;
        (void)name;
        return false;
#endif
    }

    // 安全事件（P0）：烟雾 / 明火。与普通 say 事件的区别只有三点：
    //   ① 设备忙（speaking）也播：先抢占音频输出再播；
    //   ② 没插卡也响：用内置提示音，不依赖 TF 卡里的 smoke.mp3 / flame.mp3；
    //   ③ 其余逻辑不变（冷却、钉钉记录仍走原来那两条）。
    static bool IsSafetyEvent(const char* name) {
        return name != nullptr && (strcmp(name, "smoke") == 0 || strcmp(name, "flame") == 0);
    }

    void AnnounceSafety(int node_id, const char* name) {
        auto& app = Application::GetInstance();
        // 冷却中说明刚刚已经播过同一条事件（节点会连发 3 次防丢包）：
        // 直接忽略，既不重复响，也不打断用户正在进行的对话。
        if (AnnounceCooling(node_id, name)) {
            ESP_LOGI(TAG_ESPNOW, "安全事件冷却中，忽略重复上报: %s", name);
            return;
        }
#ifdef CONFIG_XIAOZHI_AIROBOT_ENABLE_TF_CARD
        // 1) 停本地音乐（否则会和报警音叠在一起）
        if (music_player_ != nullptr && music_player_->IsPlaying()) {
            music_player_->Stop();
        }
#endif
        // 2) 抢占：**任何非待机状态都要先回到待机**，不只是“说话中”。
        //    以前只处理 Speaking，于是“聆听中”触发报警会走成这样：
        //      Announce() 判「设备忙(状态=聆听中)」→ 返回 false → 回退内置提示音
        //    → 用户听到一声闷闷的默认音，而且状态还停在聆听中、没有切回待机。
        //    Listening/Connecting → Idle 都是状态机允许的合法迁移。
        //    AbortSpeaking() 只是“置标记 + 发协议消息”通知服务端停止（不等回执），
        //    真正把本地状态拉回来靠 SetDeviceState(idle)——与 BOOT 键打断同一套做法。
        if (app.GetDeviceState() != kDeviceStateIdle) {
            app.AbortSpeaking(kAbortReasonNone);
            app.SetDeviceState(kDeviceStateIdle);
        }
        // 3) 播报：有卡优先播节点专属 mp3（此刻已是 idle，不会被 Announce 的忙跳过）；
        //    没卡用内置提示音，保证“断网 / 没插卡也一定能响”。
        bool played = false;
#ifdef CONFIG_XIAOZHI_AIROBOT_ENABLE_TF_CARD
        // 必须看返回值：announce/<name>.mp3 不存在时 Announce 会静默失败，
        // 以前这里无条件当成功 → 没上传提示音就“什么声音都没有”。
        if (sd_card_mounted_ && GetMusicPlayer() != nullptr) {
            played = Announce(node_id, name);
        }
#endif
        if (!played) {
            app.PlaySound(Lang::Sounds::OGG_EXCLAMATION);
        }
    }

    // 上行事件在主任务上下文处理（传输层回调里已用 Schedule 切回来）
    // 数据驱动：主控不认识任何事件名——kind=="say" 就播同名 MP3（文件不存在则静默跳过）；
    // "evt" 只是状态上报（缓存由传输层维护），无需动作。
    void OnHomeEvent(int node_id, const std::string& kind, const std::string& name,
                     const std::string& arg, int64_t ts_ms) {
        // 先把“收到了什么”记下来：排查时这是唯一的现场依据
        ESP_LOGI(TAG_ESPNOW, "收到节点%d消息: kind=%s name=%s arg=%s", node_id, kind.c_str(),
                 name.c_str(), arg.c_str());
        (void)ts_ms;
        if (kind == "say") {
            // 安全事件（P0）优先：设备忙/没插卡也要报警，不能被“播报跳过”吞掉
            if (IsSafetyEvent(name.c_str())) {
                AnnounceSafety(node_id, name.c_str());
            } else {
                Announce(node_id, name.c_str());
            }
            // 报警推送：所有节点播报事件都会记入目录（供网页勾选）；是否真发由配置决定。
            // NotifyEvent 只入队，不阻塞主任务。
            if (dingtalk_ != nullptr) {
                dingtalk_->RecordEvent(name.c_str());
                dingtalk_->NotifyEvent(espnow_home_ ? espnow_home_->NodeName(node_id) : nullptr,
                                       name.c_str(), EventValue(node_id, name.c_str()));
            }
        } else if (kind == "evt" && name == "clear" && !arg.empty()) {
            // 解除事件：节点用 evt 通道发 "clear <原事件名>"（如 clear smoke），
            // 这里只推钉钉、**不播报**——恢复通知是为了让人放心，不该在半夜再嗷一乚。
            // 事件名拼成 clear_smoke / clear_flame，与报警事件共用同一套勾选与节流。
            if (dingtalk_ != nullptr) {
                std::string ev = "clear_" + arg;
                dingtalk_->RecordEvent(ev.c_str());
                dingtalk_->NotifyEvent(espnow_home_ ? espnow_home_->NodeName(node_id) : nullptr,
                                       ev.c_str(), EventValue(node_id, arg.c_str()));
            }
        }
        // 小车刚上线（首次 info 或离线 15s 后重新上线）：补发主控 NVS 里的回正角，
        // 否则车端 EEPROM 会停在旧值（开机 ApplyServoHome 时节点还没登记，发不出去）。
        if (kind == "online" && node_id == BaseRouter::kCarNodeId &&
            base_.Active() == BaseKind::kCar) {
            SendBaseCommand("servo-home-set " + std::to_string(GetServoHomeValue()), false);
        }
        // 小车底座的 evt（drive/servo）状态上报：推送 web 状态（已在主任务上下文）
        if (node_id == BaseRouter::kCarNodeId && base_.Active() == BaseKind::kCar) {
            WebNotifyUnoStatus();
        }
    }

    // 取该节点该事件的当前数值（钉钉模板 {value}）：状态缓存里同名 key 就是它的值
    // （节点上报 evt smoke 87 → state 里是 smoke=87）。没上报过则返回 nullptr。
    const char* EventValue(int node_id, const char* name) {
        if (espnow_home_ == nullptr || name == nullptr) {
            return nullptr;
        }
        static char value[24];
        if (!espnow_home_->StateValue(node_id, name, value, sizeof(value))) {
            return nullptr;
        }
        return value;
    }

    // WiFi STA 是否已就绪（拿到 IP）：ESP-NOW 强依赖 WiFi 驱动，且连接后信道才确定
    static bool EspNowWifiReady() {
        esp_netif_t* netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
        if (netif == nullptr) {
            return false;
        }
        esp_netif_ip_info_t ip = {};
        if (esp_netif_get_ip_info(netif, &ip) != ESP_OK) {
            return false;
        }
        return ip.ip.addr != 0;
    }

    // 等 WiFi 拿到 IP 的轮询回调：直接在这里启动 ESP-NOW，不绕回主任务。
    // （为什么必须先等 WiFi：开机时 WiFi 还没初始化好，那时启动 ESP-NOW 会直接崩溃重启。）
    static void OnEspNowWifiWait(void* arg) {
        auto* self = static_cast<CompactWifiBoardS3CamAirobot*>(arg);
        self->espnow_wait_ticks_++;
        self->InitializeEspNowHome();
    }

    void InitializeEspNowHome() {
        if (espnow_home_ != nullptr) {
            return;   // 已启动（定时器重入 / 重复调用都安全）
        }
        if (!EspNowWifiReady()) {
            // 开机时 WiFi 还没初始化好，这时候启动 ESP-NOW 会访问到未初始化的东西
            // 直接崩溃重启（实测过），所以先每秒轮询，等 WiFi 拿到 IP 再回来启动。
            //
            // 这里原先一句日志都没有，出问题时只能靠猜，所以补上；
            // 只打前几条，避免一秒一行刷屏。
            if (espnow_wait_logs_ < 5) {
                espnow_wait_logs_++;
                ESP_LOGI(TAG, "ESP-NOW: still waiting for WiFi IP (tick=%d, heap=%u)",
                         espnow_wait_ticks_, (unsigned)esp_get_free_heap_size());
            }
            if (espnow_wait_timer_ == nullptr) {
                esp_timer_create_args_t args = {};
                args.callback = &CompactWifiBoardS3CamAirobot::OnEspNowWifiWait;
                args.arg = this;
                args.name = "espnow_wifi_wait";
                if (esp_timer_create(&args, &espnow_wait_timer_) == ESP_OK) {
                    esp_timer_start_periodic(espnow_wait_timer_, 1000000);
                }
            }
            return;
        }
        if (espnow_wait_timer_ != nullptr) {
            esp_timer_stop(espnow_wait_timer_);
            esp_timer_delete(espnow_wait_timer_);
            espnow_wait_timer_ = nullptr;
        }

        ESP_LOGI(TAG, "ESP-NOW: WiFi ready, starting (heap=%u)", (unsigned)esp_get_free_heap_size());
        espnow_home_ = std::make_unique<EspNowHome>();
        bool ok = espnow_home_->Begin(
            [this](int node_id, const std::string& kind, const std::string& name,
                   const std::string& arg, int64_t ts_ms) {
                // 传输层回调跑在 WiFi 任务上下文：必须切回主任务再动业务
                // （AGENTS.md: callbacks may run outside the main task）
                Application::GetInstance().Schedule([this, node_id, kind, name, arg, ts_ms]() {
                    OnHomeEvent(node_id, kind, name, arg, ts_ms);
                });
            },
            // 链路事件（信道变化 / 命令未确认 / 发送连续失败）：传输层零日志（UART0 共享），
            // 由板级写到独立 TAG ESP-NOW —— 现场"命令失败/延迟"时这是唯一的现场依据。
            [](const char* what, const char* detail) {
                ESP_LOGI(TAG_ESPNOW, "链路事件(%s): %s", what, detail);
            });
        if (!ok) {
            ESP_LOGE(TAG, "ESP-NOW: Begin() failed (esp_now_init/register/add_peer), disabled");
            espnow_home_.reset();
            return;
        }
        ESP_LOGI(TAG, "ESP-NOW: started");
    }

    // 把 self.home.* 这些工具注册给 AI。必须在主任务里做（也就是构造函数阶段），
    // 因为 McpServer 登记工具时没有加锁，从定时器回调那种别的任务里注册不安全。
    void RegisterHomeTools() {
        auto& mcp = McpServer::GetInstance();
        // 数据驱动：主控不知道任何能力名/动作名，只把设备自描述的清单给 AI。
        mcp.AddTool(
            "self.home.devices",
            "列出所有居家节点及其能力(设备自描述): 设备名/能力清单(含参数说明)/最新状态/在线与否。"
            "用于回答\"家里有哪些设备\"\"某个设备能做什么\"\"现在温度/距离多少\"。"
            "节点上线后会自动上报能力, 因此该列表始终是最新的",
            PropertyList(),
            [this](const PropertyList&) -> ReturnValue {
                if (!espnow_home_) {
                    return std::string("{\"nodes\":[],\"error\":\"ESP-NOW 未启动\"}");
                }
                return espnow_home_->DevicesJson();
            });

        mcp.AddTool(
            "self.home.control",
            "控制居家节点的某个能力。id: 节点号; cap: 能力名(见 self.home.devices); "
            "action: 动作(如 on/off/set/read); args: 参数(可选, 多个用空格分隔)。"
            "调用一次即完成并自动返回, 不要重复调用、也不要再调用本工具确认。"
            "若返回里附带设备清单, 说明该节点/能力不存在或已离线——请按清单里的名称重试",
            PropertyList({Property("id", kPropertyTypeInteger, 1, 1, EspNowHome::kMaxNodes),
                          Property("cap", kPropertyTypeString, std::string()),
                          Property("action", kPropertyTypeString, std::string()),
                          Property("args", kPropertyTypeString, std::string())}),
            [this](const PropertyList& p) -> ReturnValue {
                int id = p["id"].value<int>();
                // AI 生成的字符串常带首尾空格；而空格是本协议的分隔符，
                // 不 trim 会拼出 "do light  rgb"（空字段）→ 节点侧无法解析。
                auto trim = [](std::string s) {
                    size_t b = s.find_first_not_of(" \t\r\n");
                    if (b == std::string::npos) {
                        return std::string();
                    }
                    size_t e = s.find_last_not_of(" \t\r\n");
                    return s.substr(b, e - b + 1);
                };
                std::string cap = trim(p["cap"].value<std::string>());
                std::string action = trim(p["action"].value<std::string>());
                // args 内部的分隔符原样保留（节点侧宽容解析数字）
                std::string args = trim(p["args"].value<std::string>());
                // 失败时一律附上设备清单：AI 不必先查后控，一次失败即可自愈
                auto with_list = [this](const std::string& why) {
                    return why + "; 当前设备清单: " +
                           (espnow_home_ ? espnow_home_->DevicesJson() : std::string("[]"));
                };
                if (cap.empty() || action.empty()) {
                    return with_list("缺少能力名或动作名");
                }
                if (id == BaseRouter::kCarNodeId && base_.Active() != BaseKind::kCar) {
                    return with_list(
                        "当前未启用小车底座，请先在网页机器人控制页切换到底座：ESP-NOW 小车");
                }
                if (!espnow_home_ || !espnow_home_->HasNode(id)) {
                    return with_list("节点 " + std::to_string(id) + " 从未上线");
                }
                std::string name = espnow_home_->NodeName(id);
                if (!espnow_home_->HasCap(id, cap)) {
                    return with_list(name + " 没有名为 " + cap + " 的能力");
                }
                if (!espnow_home_->IsOnline(id)) {
                    return with_list(name + " 当前离线");
                }
                std::string body = "do " + cap + " " + action;
                if (!args.empty()) {
                    body += " " + args;
                }
                if (!espnow_home_->SendTo(id, body)) {
                    return with_list("指令发送失败(" + name + ")");
                }
                // 下发是"非阻塞 + ACK 重传"：首包入队即返回，节点回执后再更新状态缓存。
                // 故意不回"失败/重试"这类词（踩坑 15：会被 AI 读成没成功并反复调用）。
                return "已下发: " + name + " 的 " + cap + " " + action +
                       (args.empty() ? "" : " " + args) +
                       "; 节点执行后会回报, 最新状态可在 self.home.devices 查看。不要重复调用本工具";
            });

#ifdef CONFIG_XIAOZHI_AIROBOT_ENABLE_TF_CARD
        mcp.AddTool(
            "self.home.announce",
            "播放一段预录播报语音(自测/演示用)。name: 音频名, 对应 TF 卡 /sdcard/announce/<name>.mp3"
            "(节点上报的事件名 motion/beam/hot 都有同名音频; 文件不存在则无法播放)",
            PropertyList({Property("name", kPropertyTypeString, std::string("motion"))}),
            [this](const PropertyList& p) -> ReturnValue {
                std::string name = p["name"].value<std::string>();
                if (!sd_card_mounted_) return std::string("TF 卡未挂载，无法播放提示音");
                LocalMusicPlayer* player = GetMusicPlayer();  // 懒创建(同上：不能直接判 music_player_)
                if (player == nullptr || !player->PlayAnnounce(name)) {
                    return "未找到播报文件 " + name + ".mp3(需放在 TF 卡 /sdcard/announce/)";
                }
                return "已开始播报: " + name;
            });
#endif
    }

    // 网络状态查询工具（可扩展的网络信息入口，当前返回 IP，后续可加 SSID/信号/MAC 等）
    void InitializeNetworkTools() {
        auto& mcp = McpServer::GetInstance();
        mcp.AddTool(
            "self.network.get_status",
            "查询当前网络状态。返回本机网络信息(JSON)：ip(局域网 IPv4)、connected(是否已连接WiFi)、ssid(连接的WiFi名)、"
            "signal(信号强弱: strong/medium/weak)、rssi(信号原始值dBm)。未连接时 ip/ssid 为空。"
            "用于回答\"当前 IP 是多少\"、\"连的哪个WiFi\"、\"网速/信号好不好\"，或引导用户访问本机 Web(如 http://<ip>)。"
            "后续可在此工具继续扩展字段(channel/mac 等)",
            PropertyList(),
            [this](const PropertyList& props) -> ReturnValue {
                auto& wifi = WifiManager::GetInstance();
                auto root = cJSON_CreateObject();
                std::string ip = wifi.GetIpAddress();
                cJSON_AddStringToObject(root, "ip", ip.empty() ? "" : ip.c_str());
                cJSON_AddBoolToObject(root, "connected", wifi.IsConnected());
                cJSON_AddStringToObject(root, "ssid", wifi.GetSsid().c_str());
                int rssi = wifi.GetRssi();
                cJSON_AddNumberToObject(root, "rssi", rssi);
                const char* signal = rssi >= -60 ? "strong" : (rssi >= -70 ? "medium" : "weak");
                cJSON_AddStringToObject(root, "signal", signal);
                auto str = cJSON_PrintUnformatted(root);
                std::string result(str);
                cJSON_free(str);
                cJSON_Delete(root);
                return result;
            });
    }

    // 调试工具: 切换系统日志级别 + 串口日志逃生开关(日志默认只进网页, 避免 GPIO43 污染 Arduino)
    void InitializeDebugTools() {
        auto& mcp_server = McpServer::GetInstance();
        mcp_server.AddTool(
            "self.debug.set_log_level",
            "临时切换系统日志级别(调试用). level: 0=无日志,1=错误,2=警告,3=信息,4=调试。"
            "日志默认只在网页「调试日志」面板可见(不落串口, 不会干扰 Arduino 控制)",
            PropertyList({Property("level", kPropertyTypeInteger, 3, 0, 4)}),
            [](const PropertyList& properties) -> ReturnValue {
                int lv = properties["level"].value<int>();
                esp_log_level_set("*", (esp_log_level_t)lv);
                return true;
            });
        // 逃生开关: 网页打不开时可以喊 AI 恢复传统串口日志(会干扰 Arduino, 用完关掉)
        mcp_server.AddTool(
            "self.debug.log_to_serial",
            "调试用: 是否把系统日志同时输出到串口(GPIO43)。默认关闭——本板串口与 Arduino "
            "下位机控制指令共用, 打开会干扰机器人控制。0=关闭(默认, 日志只在网页看), 1=打开",
            PropertyList({Property("on", kPropertyTypeInteger, 1, 0, 1)}),
            [](const PropertyList& properties) -> ReturnValue {
                bool on = properties["on"].value<int>() != 0;
                LogCaptureSetUartMirror(on);
                return on ? "已打开串口日志(会干扰 Arduino 控制, 用完请喊我关掉)"
                          : "已关闭串口日志(日志仅在网页「调试日志」可见)";
            });
    }

public:
    CompactWifiBoardS3CamAirobot() :
        boot_button_(BOOT_BUTTON_GPIO) {
        // 第一件事就接管日志: 本板 console 与 Arduino 控制指令共用 UART0, 日志不落串口
        // 才不会污染下位机指令流(详见 log_capture.h)。越早装, 能留下的启动日志越全。
        LogCaptureInit();
        InitializeSpi();
        InitializeLcdDisplay();
        InitializeButtons();
        InitializeCamera();
        ApplyCameraFlip();              // 应用 NVS 保存的摄像头翻转设置
        InitializeClock();              // 应用 NVS 时钟设置 + 启动每秒刷新定时器
#ifdef CONFIG_XIAOZHI_AIROBOT_ENABLE_TF_CARD
        InitializeSDCard();
        if (sd_card_mounted_) {
            InitializeMusicTools();
            InitializeAlarmTools();
        }
#endif
        InitializeUploadServer();
        InitializeIpDisplay();
        InitializeEchoUart();
        InitializeUnoTools();
        InitializeCameraTools();
        InitializeClockTools();
        InitializeEspNowHome();
        RegisterHomeTools();            // MCP 注册必须在主任务（AddTool 无锁）
        InitializeNetworkTools();
        InitializeDebugTools();
        // 默认把日志压到 ERROR, 避免 GPIO43 日志污染 Arduino 串口(平时命令更稳定)
        esp_log_level_set("*", ESP_LOG_ERROR);
        // 只把 ESP-NOW 这一个 TAG 的日志放开到 INFO：网页日志面板能看到节点消息与播报结果
        esp_log_level_set(TAG_ESPNOW, ESP_LOG_INFO);
        if (DISPLAY_BACKLIGHT_PIN != GPIO_NUM_NC) {
            GetBacklight()->RestoreBrightness();
        }
        
    }

    virtual Led* GetLed() override {
        static SingleLed led(BUILTIN_LED_GPIO);
        return &led;
    }

    virtual AudioCodec* GetAudioCodec() override {
#ifdef AUDIO_I2S_METHOD_SIMPLEX
        static NoAudioCodecSimplex audio_codec(AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_SPK_GPIO_BCLK, AUDIO_I2S_SPK_GPIO_LRCK, AUDIO_I2S_SPK_GPIO_DOUT, AUDIO_I2S_MIC_GPIO_SCK, AUDIO_I2S_MIC_GPIO_WS, AUDIO_I2S_MIC_GPIO_DIN);
#else
        static NoAudioCodecDuplex audio_codec(AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_GPIO_BCLK, AUDIO_I2S_GPIO_WS, AUDIO_I2S_GPIO_DOUT, AUDIO_I2S_GPIO_DIN);
#endif
        return &audio_codec;
    }

    virtual Display* GetDisplay() override {
        return display_;
    }

    // web 控制页连接期间强制 WiFi 性能模式, 避免待机态省电(MAX_MODEM)让 WS 帧等 DTIM beacon。
    // 用 override 而不是在回调里直接调, 是因为 Application 在状态切换(如对话结束回 Idle)时
    // 会再把级别设回 LOW_POWER, 只有 override 才挡得住。
    virtual void SetPowerSaveLevel(PowerSaveLevel level) override {
        if (web_control_active_) level = PowerSaveLevel::PERFORMANCE;
        WifiBoard::SetPowerSaveLevel(level);
    }

    virtual Backlight* GetBacklight() override {
        if (DISPLAY_BACKLIGHT_PIN != GPIO_NUM_NC) {
            static PwmBacklight backlight(DISPLAY_BACKLIGHT_PIN, DISPLAY_BACKLIGHT_OUTPUT_INVERT);
            return &backlight;
        }
        return nullptr;
    }

    virtual Camera* GetCamera() override {
        return camera_;
    }
};

DECLARE_BOARD(CompactWifiBoardS3CamAirobot);
