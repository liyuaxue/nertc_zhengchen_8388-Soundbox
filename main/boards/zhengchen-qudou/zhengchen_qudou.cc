#include "device_state.h"
#include "alarm.h"
#include "dual_network_board.h"
#include "boards/common/rgb_led_controller.h"
#include "codecs/es8388_audio_codec.h"
#include "display/lcd_display.h"
#include "display/lvgl_display/lvgl_display.h"
#include "display/lvgl_display/lvgl_theme.h"
#include "display/clock_desktop_ui.h"
#include "display/settings_page_ui.h"
#include "display/music_player_ui.h"
#include "application.h"
#include "config.h"
#include "led/rgb_lighting_led.h"
#include "i2c_device.h"
#include "button.h"
#include "settings.h"
#include "assets/lang_config.h"
#include "dah11_sensor.h"
#include "wt2605c_bluetooth_controller.h"
#include "power_manager.h"
#include "esp_video.h"
#include "chsc6x_esp_platform.h"


#include "display/esp_lcd_panel_st7789_fix.h"
#include <esp_log.h>
#include <driver/gpio.h>
#include <driver/i2c_master.h>
#include <driver/spi_common.h>
#include <wifi_station.h>
#include <esp_lvgl_port.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_touch.h>
#include <esp_lcd_touch_ft5x06.h>
#include <lvgl.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_timer.h>
#include <functional>
#include <memory>
#include <string>
#include <cstdio>

#define TAG "Zhengchen_Qudou"



class Zhengchen_Qudou: public DualNetworkBoard {
private:
    i2c_master_bus_handle_t codec_i2c_bus_;
    i2c_master_bus_handle_t touch_i2c_bus_;
    esp_lcd_panel_io_handle_t touch_io_ = nullptr;
    esp_lcd_touch_handle_t touch_handle_ = nullptr;
    lv_indev_t* touch_indev_ = nullptr;
    Display* display_;
    AlarmManager* alarm_manager_ = nullptr;
    std::unique_ptr<RgbLightingLed> rgb_led_;
    std::unique_ptr<RgbLedController> rgb_led_mcp_;
#if defined(CONFIG_ESP_VIDEO_ENABLE_USB_UVC_VIDEO_DEVICE)
    Camera* camera_ = nullptr;
#endif
    std::unique_ptr<Button> boot_button_;
    std::unique_ptr<PowerManager> power_manager_;
    std::unique_ptr<Wt2605cBluetoothController> bluetooth_controller_;

    void InitializeI2c() {
        i2c_master_bus_config_t i2c_bus_cfg = {
            .i2c_port = I2C_NUM_0,
            .sda_io_num = AUDIO_CODEC_I2C_SDA_PIN,
            .scl_io_num = AUDIO_CODEC_I2C_SCL_PIN,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .intr_priority = 0,
            .trans_queue_depth = 0,
            .flags = {
                .enable_internal_pullup = 1,
            },
        };
        ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_bus_cfg, &codec_i2c_bus_));
    }

    void InitializeTouchI2c() {
        i2c_master_bus_config_t i2c_bus_cfg = {
            .i2c_port = I2C_NUM_1,
            .sda_io_num = TOUCH_I2C_SDA_PIN,
            .scl_io_num = TOUCH_I2C_SCL_PIN,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .intr_priority = 0,
            .trans_queue_depth = 0,
            .flags = {
                .enable_internal_pullup = 1,
            },
        };
        esp_err_t ret = i2c_new_master_bus(&i2c_bus_cfg, &touch_i2c_bus_);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Touch I2C bus init failed: %s", esp_err_to_name(ret));
            touch_i2c_bus_ = nullptr;
        }
    }

    void InitializeSpi() {
        spi_bus_config_t buscfg = {};
        buscfg.mosi_io_num = DISPLAY_SPI_MOSI_PIN;
        buscfg.miso_io_num = DISPLAY_SPI_MISO_PIN;
        buscfg.sclk_io_num = DISPLAY_SPI_SCLK_PIN;
        buscfg.quadwp_io_num = GPIO_NUM_NC;
        buscfg.quadhd_io_num = GPIO_NUM_NC;
        buscfg.max_transfer_sz = DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t);
        ESP_ERROR_CHECK(spi_bus_initialize(SPI3_HOST, &buscfg, SPI_DMA_CH_AUTO));
    }

    void InitializeSt7789Display() {
        esp_lcd_panel_io_handle_t panel_io = nullptr;
        esp_lcd_panel_handle_t panel = nullptr;
        // 液晶屏控制IO初始化
        ESP_LOGD(TAG, "Install panel IO");
        esp_lcd_panel_io_spi_config_t io_config = {};
        io_config.cs_gpio_num = DISPLAY_SPI_CS_PIN;
        io_config.dc_gpio_num = DISPLAY_DC_PIN;
        io_config.spi_mode = DISPLAY_SPI_MODE;
        io_config.pclk_hz = DISPLAY_SPI_CLOCK_HZ;
        io_config.trans_queue_depth = 10;
        io_config.lcd_cmd_bits = 8;
        io_config.lcd_param_bits = 8;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI3_HOST, &io_config, &panel_io));

        // 初始化液晶屏驱动芯片 ST7789
        ESP_LOGD(TAG, "Install LCD driver ST7789");
        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = DISPLAY_RESET_PIN;
        panel_config.rgb_ele_order = DISPLAY_RGB_ORDER;
        panel_config.bits_per_pixel = 16;
        ESP_ERROR_CHECK(esp_lcd_new_panel_st7789_fix(panel_io, &panel_config, &panel));
        
        esp_lcd_panel_reset(panel);
        esp_lcd_panel_init(panel);
        esp_lcd_panel_invert_color(panel, DISPLAY_INVERT_COLOR);
        esp_lcd_panel_swap_xy(panel, DISPLAY_SWAP_XY);
        esp_lcd_panel_mirror(panel, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);
        esp_lcd_panel_disp_on_off(panel, true);

        display_ = new SpiLcdDisplay(panel_io, panel,
            DISPLAY_WIDTH, DISPLAY_HEIGHT, DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY);
    }

    void InitializeTouch() {
        if (touch_i2c_bus_ == nullptr) {
            ESP_LOGW(TAG, "Touch I2C bus not initialized, skip touch");
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(50));

        chsc6x_esp_ctx_t ctx = {
            .i2c_bus = touch_i2c_bus_,
            .int_gpio = TOUCH_INT_PIN,
            .rst_gpio = TOUCH_RST_PIN,
            .i2c_addr_7bit = TOUCH_I2C_ADDR_7BIT,
        };
        chsc6x_esp_init_ctx(&ctx);
        chsc6x_esp_reset(CHSC6X_RESET_HW_CMD);
        vTaskDelay(pdMS_TO_TICKS(60));

        chsc6x_frame_t probe_frame;
        esp_err_t probe_ret = chsc6x_esp_read_frame(&probe_frame);
        ESP_LOGI(TAG, "CHSC6X init done, point_num=%u (probe_ret=%s)",
                 probe_frame.point_num, esp_err_to_name(probe_ret));

        if (touch_indev_ == nullptr) {
            touch_indev_ = lv_indev_create();
            lv_indev_set_type(touch_indev_, LV_INDEV_TYPE_POINTER);
            lv_indev_set_display(touch_indev_, lv_display_get_default());
            lv_indev_set_user_data(touch_indev_, this);
            lv_indev_set_read_cb(
                touch_indev_,
                [](lv_indev_t* indev, lv_indev_data_t* data) {
                    auto* self = static_cast<Zhengchen_Qudou*>(lv_indev_get_user_data(indev));
                    if (self == nullptr) {
                        data->state = LV_INDEV_STATE_RELEASED;
                        return;
                    }

                    const int64_t now_us = esp_timer_get_time();
                    chsc6x_frame_t frame;
                    esp_err_t ret = chsc6x_esp_read_frame(&frame);
                    const bool touching = (ret == ESP_OK && frame.point_num > 0);

                    if (touching) {
                        const chsc6x_point_t& p = frame.points[0];

                        const int32_t w = LV_HOR_RES;
                        const int32_t h = LV_VER_RES;
                        int32_t rx = (int32_t)p.x;
                        int32_t ry = (int32_t)p.y;

                        int32_t rmin_x = TOUCH_CALIB_MIN_X;
                        int32_t rmax_x = TOUCH_CALIB_MAX_X;
                        int32_t rmin_y = TOUCH_CALIB_MIN_Y;
                        int32_t rmax_y = TOUCH_CALIB_MAX_Y;

                        if (DISPLAY_SWAP_XY) {
                            const int32_t tmp = rx;
                            rx = ry;
                            ry = tmp;
                            int32_t tmpm = rmin_x;
                            rmin_x = rmin_y;
                            rmin_y = tmpm;
                            tmpm = rmax_x;
                            rmax_x = rmax_y;
                            rmax_y = tmpm;
                        }
                        // Apply touch mirror flags from board config for coordinate mapping.
                        if (TOUCH_MIRROR_X) {
                            rx = (rmin_x + rmax_x) - rx;
                        }
                        if (TOUCH_MIRROR_Y) {
                            ry = (rmin_y + rmax_y) - ry;
                        }

                        int32_t denom_x = rmax_x - rmin_x;
                        int32_t denom_y = rmax_y - rmin_y;
                        if (denom_x <= 0) denom_x = 1;
                        if (denom_y <= 0) denom_y = 1;

                        const int32_t sx = ((rx - rmin_x) * w) / denom_x;
                        const int32_t sy = ((ry - rmin_y) * h) / denom_y;

                        data->point.x = (sx < 0) ? 0 : (sx >= w ? (w - 1) : sx);
                        data->point.y = (sy < 0) ? 0 : (sy >= h ? (h - 1) : sy);
                        data->state = LV_INDEV_STATE_PRESSED;

                        static int64_t s_last_log_us = 0;
                        if (now_us - s_last_log_us > 300 * 1000) {
                            s_last_log_us = now_us;
                            ESP_LOGI(TAG,
                                     "chsc6x: raw_x=%d raw_y=%d -> lv_x=%d lv_y=%d",
                                     (int)p.x, (int)p.y, (int)data->point.x, (int)data->point.y);
                        }
                    } else {
                        data->state = LV_INDEV_STATE_RELEASED;
                    }

                    static bool s_prev_pressed = false;
                    static int32_t s_press_x = 0;
                    static int32_t s_press_y = 0;
                    static int64_t s_press_us = 0;
                    static bool s_swipe_left_triggered = false;
                    static int64_t s_last_tap_release_us = 0;

                    const bool pressed = (data->state == LV_INDEV_STATE_PRESSED);
                    auto* lcd_display = dynamic_cast<LcdDisplay*>(Board::GetInstance().GetDisplay());
                    const bool settings_visible =
                        lcd_display && lcd_display->GetSettingsPageUI() && lcd_display->GetSettingsPageUI()->IsVisible();
                    if (pressed && !s_prev_pressed) {
                        s_prev_pressed = true;
                        s_press_x = data->point.x;
                        s_press_y = data->point.y;
                        s_press_us = now_us;
                        s_swipe_left_triggered = false;
                    } else if (!pressed && s_prev_pressed) {
                        s_prev_pressed = false;
                        const int64_t dt_us = now_us - s_press_us;
                        const int32_t dx = data->point.x - s_press_x;
                        const int32_t dy = data->point.y - s_press_y;
                        const int32_t adx = dx < 0 ? -dx : dx;
                        const int32_t ady = dy < 0 ? -dy : dy;

                        const bool is_tap = (dt_us > 0 && dt_us <= 250 * 1000) && (adx <= 20 && ady <= 20);
                        if (is_tap) {
                            if (s_last_tap_release_us > 0 && (now_us - s_last_tap_release_us) <= 300 * 1000) {
                                s_last_tap_release_us = 0;
                                Application::GetInstance().Schedule([]() {
                                    auto* lcd = dynamic_cast<LcdDisplay*>(Board::GetInstance().GetDisplay());
                                    if (lcd && lcd->GetSettingsPageUI() && lcd->GetSettingsPageUI()->IsVisible()) {
                                        return;
                                    }
                                    Application::GetInstance().ToggleChatState();
                                });
                            } else {
                                s_last_tap_release_us = now_us;
                            }
                        } else {
                            s_last_tap_release_us = 0;
                        }
                    } else if (pressed && s_prev_pressed && !s_swipe_left_triggered) {
                        const int32_t dx = data->point.x - s_press_x;
                        const int32_t dy = data->point.y - s_press_y;
                        const int32_t ady = dy < 0 ? -dy : dy;
                        const int32_t dx_phys = TOUCH_MIRROR_X ? -dx : dx;

                        const int32_t swipe_x_thresh = (LV_HOR_RES > 0) ? (LV_HOR_RES / 6) : 60;
                        const int32_t swipe_y_slop = (LV_VER_RES > 0) ? (LV_VER_RES / 6) : 60;
                        if (settings_visible) {
                            if ((dx_phys <= -swipe_x_thresh || dx_phys >= swipe_x_thresh) && ady <= swipe_y_slop) {
                                s_swipe_left_triggered = true;
                            }
                        } else {
                            if ((dx_phys <= -swipe_x_thresh || dx_phys >= swipe_x_thresh) && ady <= swipe_y_slop) {
                                s_swipe_left_triggered = true;
                            }
                        }
                    }
                });
            ESP_LOGI(TAG, "LVGL indev touch registered (chsc6x)");
        }

    }


    void InitializeAlarmManager() {
        alarm_manager_ = new AlarmManager();
        alarm_manager_->SetAlarmCallback([this](const std::string& name, const std::string& format_time) {
            ESP_LOGI(TAG, "Alarm triggered: %s at %s", name.c_str(), format_time.c_str());
            auto& app = Application::GetInstance();
            app.Alert("闹钟", name.c_str(), "bell",Lang::Sounds::OGG_BELL);
        });
    }

    void InitializeButtons() {
        if (BOOT_BUTTON_GPIO == GPIO_NUM_NC) {
            return;
        }
        boot_button_ = std::make_unique<Button>(BOOT_BUTTON_GPIO, false);
        boot_button_->OnClick([this]() {
            auto& app = Application::GetInstance();
            app.ToggleChatState();
        });
    }

    void InitializeConValGpio() {
        if (CON_VAL_GPIO == GPIO_NUM_NC) {
            return;
        }
        gpio_config_t io_conf = {};
        io_conf.pin_bit_mask = (1ULL << CON_VAL_GPIO);
        io_conf.mode = GPIO_MODE_OUTPUT;
        io_conf.pull_up_en = GPIO_PULLUP_DISABLE;
        io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
        io_conf.intr_type = GPIO_INTR_DISABLE;
        ESP_ERROR_CHECK(gpio_config(&io_conf));
        ESP_ERROR_CHECK(gpio_set_level(CON_VAL_GPIO, 0));
    }

#ifdef CONFIG_ESP_VIDEO_ENABLE_USB_UVC_VIDEO_DEVICE
    void InitializeCamera() {
        esp_video_init_usb_uvc_config_t usb_uvc_config = {
            .uvc = {
                .uvc_dev_num = 1,
                .task_stack = 4096,
                .task_priority = 5,
                .task_affinity = -1,
            },
            .usb = {
                .init_usb_host_lib = true,
                .task_stack = 4096,
                .task_priority = 5,
                .task_affinity = -1,
            },
        };

        esp_video_init_config_t video_config = {
            .usb_uvc = &usb_uvc_config,
        };

        camera_ = new EspVideo(video_config);
    }
#endif


public:
    Zhengchen_Qudou() : 
        DualNetworkBoard(ML307_TX_PIN, ML307_RX_PIN) {
        InitializeI2c();
        InitializeTouchI2c();
        InitializeSpi();
        InitializeSt7789Display();
        // InitializeTouch();
        // InitializeAlarmManager();
        InitializeButtons();
        InitializeConValGpio();
        // rgb_led_ = std::make_unique<RgbLightingLed>(RGB_LED_GPIO, RGB_LED_COUNT);
        // rgb_led_mcp_ = std::make_unique<RgbLedController>(RGB_LED_GPIO);
        power_manager_ = std::make_unique<PowerManager>(CHARGER_DETECT_PIN);
        // static Dah11Sensor dah11_sensor;
        // bluetooth_controller_ = std::make_unique<Wt2605cBluetoothController>();
        // bluetooth_controller_->SetPlaybackUpdateCallback([this](const Wt2605cPlaybackInfo& info) {
        //     Application::GetInstance().Schedule([this, info]() {
        //         if (!MusicPlayer::IsMusicUIActive() ||
        //             Application::GetInstance().GetDeviceState() != kDeviceStateIdle) {
        //             return;
        //         }
        //         auto* lcd = dynamic_cast<LcdDisplay*>(display_);
        //         if (lcd == nullptr || lcd->GetMusicPlayerUI() == nullptr) {
        //             return;
        //         }
        //         auto* ui = lcd->GetMusicPlayerUI();
        //         if (!ui->IsVisible()) {
        //             return;
        //         }
        //         ui->UpdateBluetoothPlaybackState(info.music_name, info.latest_lrc_line, info.cur_time_sec, info.total_time_sec);
        //     });
        // });
        GetBacklight()->RestoreBrightness();
#ifdef CONFIG_ESP_VIDEO_ENABLE_USB_UVC_VIDEO_DEVICE
        InitializeCamera();
#endif
    }

    virtual AudioCodec* GetAudioCodec() override {
        static Es8388AudioCodec audio_codec(
            codec_i2c_bus_, I2C_NUM_0, AUDIO_INPUT_SAMPLE_RATE,
            AUDIO_OUTPUT_SAMPLE_RATE, AUDIO_I2S_GPIO_MCLK, AUDIO_I2S_GPIO_BCLK,
            AUDIO_I2S_GPIO_WS, AUDIO_I2S_GPIO_DOUT, AUDIO_I2S_GPIO_DIN,
            AUDIO_CODEC_PA_PIN, AUDIO_CODEC_ES8388_ADDR, AUDIO_INPUT_REFERENCE);
        return &audio_codec;
    }


    virtual Display* GetDisplay() override {
        return display_;
    }

    virtual Led* GetLed() override {
        return rgb_led_.get();
    }

    virtual bool GetBatteryLevel(int& level, bool& charging, bool& discharging)  override {
        static bool last_discharging = false;
        charging = power_manager_->IsCharging();
        discharging = power_manager_->IsDischarging();
        if (discharging != last_discharging) {
            last_discharging = discharging;
        }
        level = power_manager_->GetBatteryLevel();
        return true;
    }
    
    virtual Backlight* GetBacklight() override {
        static PwmBacklight backlight(DISPLAY_BACKLIGHT_PIN, DISPLAY_BACKLIGHT_OUTPUT_INVERT);
        return &backlight;
    }

    virtual AlarmManager* GetAlarmManager() override {
        return alarm_manager_;
    }

#if defined(CONFIG_ESP_VIDEO_ENABLE_USB_UVC_VIDEO_DEVICE)
    virtual Camera* GetCamera() override {
        return camera_;
    }
#endif

};

DECLARE_BOARD(Zhengchen_Qudou);

