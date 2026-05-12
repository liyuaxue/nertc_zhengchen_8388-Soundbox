#include "lcd_display.h"
#include "device_state.h"
#include "gif/lvgl_gif.h"
#include "settings.h"
#include "lvgl_theme.h"
#include "assets/lang_config.h"
#include "clock_desktop_ui.h"
#include "settings_page_ui.h"
#include "music_player_ui.h"
#include "schedule_alarm_ui.h"
#include "light_control_ui.h"
#include "white_noise_ui.h"
#include "perpetual_calendar_ui.h"
#include "lvgl_ui_styles.h"

#include <vector>
#include <string>
#include <font_awesome.h>
#include <sdkconfig.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_err.h>
#include <esp_lvgl_port.h>
#include <esp_psram.h>
#include <cstring>

#include "board.h"
#include "application.h"
#include "led/rgb_lighting_led.h"
#if defined(CONFIG_USE_MUSIC_PLAYER)
#include "music_player/music_player.h"
#endif

extern "C" {
    extern const lv_img_dsc_t idle0;
    extern const lv_image_dsc_t qrcode;
#if defined(CONFIG_ENABLE_SCHEDULE_REMINDER) && CONFIG_ENABLE_SCHEDULE_REMINDER
    extern const lv_image_dsc_t ico0;
#endif
}

#define TAG "LcdDisplay"

namespace {

void OnAiTopBarBackClicked(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    Application::GetInstance().Schedule([]() {
        Application::GetInstance().Close();
    });
}

/** Default esp_lvgl_port stack is tight; light/music overlays + layout need more headroom on taskLVGL. */
static void LvglPortApplyHeavyTaskStack(lvgl_port_cfg_t* cfg) {
    if (cfg == nullptr) {
        return;
    }
    cfg->task_stack = 12288;
#if CONFIG_SPIRAM
    cfg->task_stack_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
#endif
}

}  // namespace

LV_FONT_DECLARE(BUILTIN_TEXT_FONT);
LV_FONT_DECLARE(BUILTIN_TEXT_FONT_SMALL);
LV_FONT_DECLARE(BUILTIN_ICON_FONT);
LV_FONT_DECLARE(font_awesome_30_4);

void LcdDisplay::InitializeLcdThemes() {
    auto text_font = std::make_shared<LvglBuiltInFont>(&BUILTIN_TEXT_FONT);
    auto small_text_font = std::make_shared<LvglBuiltInFont>(&BUILTIN_TEXT_FONT_SMALL);
    auto icon_font = std::make_shared<LvglBuiltInFont>(&BUILTIN_ICON_FONT);
    auto large_icon_font = std::make_shared<LvglBuiltInFont>(&font_awesome_30_4);

    auto light_theme = new LvglTheme("light");
    light_theme->set_background_color(lv_color_hex(0xFFFFFF));
    light_theme->set_text_color(lv_color_hex(0x000000));
    light_theme->set_chat_background_color(lv_color_hex(0xE0E0E0));
    light_theme->set_user_bubble_color(lv_color_hex(0x007AFF));
    light_theme->set_assistant_bubble_color(lv_color_hex(0xE5E5EA));
    light_theme->set_system_bubble_color(lv_color_hex(0xFFFFFF));
    light_theme->set_system_text_color(lv_color_hex(0x000000));
    light_theme->set_border_color(lv_color_hex(0x000000));
    light_theme->set_low_battery_color(lv_color_hex(0x000000));
    light_theme->set_text_font(text_font);
    light_theme->set_small_text_font(small_text_font);
    light_theme->set_icon_font(icon_font);
    light_theme->set_large_icon_font(large_icon_font);

    auto dark_theme = new LvglTheme("dark");
    dark_theme->set_background_color(lv_color_hex(0x000000));
    dark_theme->set_text_color(lv_color_hex(0xFFFFFF));
    dark_theme->set_chat_background_color(lv_color_hex(0x000000));
    dark_theme->set_user_bubble_color(lv_color_hex(0x007AFF));
    dark_theme->set_assistant_bubble_color(lv_color_hex(0x3A3A3C));
    dark_theme->set_system_bubble_color(lv_color_hex(0x000000));
    dark_theme->set_system_text_color(lv_color_hex(0xFFFFFF));
    dark_theme->set_border_color(lv_color_hex(0xFFFFFF));
    dark_theme->set_low_battery_color(lv_color_hex(0xFF0000));
    dark_theme->set_text_font(text_font);
    dark_theme->set_small_text_font(small_text_font);
    dark_theme->set_icon_font(icon_font);
    dark_theme->set_large_icon_font(large_icon_font);

    auto& theme_manager = LvglThemeManager::GetInstance();
    theme_manager.RegisterTheme("light", light_theme);
    theme_manager.RegisterTheme("dark", dark_theme);
}

LcdDisplay::LcdDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel, int width, int height)
    : panel_io_(panel_io), panel_(panel) {
    width_ = width;
    height_ = height;

    InitializeLcdThemes();

    Settings settings("display", false);
    std::string theme_name = settings.GetString("theme", "dark");
    current_theme_ = LvglThemeManager::GetInstance().GetTheme(theme_name);
    std::string chat_ui_mode_name = settings.GetString("chat_ui_mode", "default");
    if (chat_ui_mode_name == "wechat") {
        chat_ui_mode_ = ChatUIMode::Wechat;
    } else {
        chat_ui_mode_ = ChatUIMode::Default;
    }

    esp_timer_create_args_t preview_timer_args = {
        .callback = [](void* arg) {
            auto* display = static_cast<LcdDisplay*>(arg);
            if (display == nullptr) {
                return;
            }
            
            lv_async_call([](void* data) {
                auto* display = static_cast<LcdDisplay*>(data);
                if (display != nullptr) {
                    display->SetPreviewImage(nullptr);
                }
            }, display);
        },
        .arg = this,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "preview_timer",
        .skip_unhandled_events = false,
    };
    esp_timer_create(&preview_timer_args, &preview_timer_);

    DeviceStateEventManager::GetInstance().RegisterStateChangeCallback(
        [this](DeviceState previous_state, DeviceState current_state) {
            this->OnDeviceStateChanged(previous_state, current_state);
        }
    );
    
    DeviceState current_state = Application::GetInstance().GetDeviceState();
    UpdateEmotionByState(current_state);
}

SpiLcdDisplay::SpiLcdDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel,
                           int width, int height, int offset_x, int offset_y, bool mirror_x, bool mirror_y, bool swap_xy)
    : LcdDisplay(panel_io, panel, width, height) {

    // draw white
    std::vector<uint16_t> buffer(width_, 0xFFFF);
    for (int y = 0; y < height_; y++) {
        esp_lcd_panel_draw_bitmap(panel_, 0, y, width_, y + 1, buffer.data());
    }

    ESP_LOGI(TAG, "Turning display on");
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_, true));

    ESP_LOGI(TAG, "Initialize LVGL library");
    lv_init();

#if CONFIG_SPIRAM
    // lv image cache, currently only PNG is supported
    size_t psram_size_mb = esp_psram_get_size() / 1024 / 1024;
    if (psram_size_mb >= 8) {
        lv_image_cache_resize(2 * 1024 * 1024, true);
        ESP_LOGI(TAG, "Use 2MB of PSRAM for image cache");
    } else if (psram_size_mb >= 2) {
        lv_image_cache_resize(512 * 1024, true);
        ESP_LOGI(TAG, "Use 512KB of PSRAM for image cache");
    }
#endif

    ESP_LOGI(TAG, "Initialize LVGL port");
    lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    LvglPortApplyHeavyTaskStack(&port_cfg);
    lvgl_port_init(&port_cfg);

    ESP_LOGI(TAG, "Adding LCD display");
    const lvgl_port_display_cfg_t display_cfg = {
        .io_handle = panel_io_,
        .panel_handle = panel_,
        .control_handle = nullptr,
        .buffer_size = static_cast<uint32_t>(width_ * 20),
        .double_buffer = false,
        .trans_size = 0,
        .hres = static_cast<uint32_t>(width_),
        .vres = static_cast<uint32_t>(height_),
        .monochrome = false,
        .rotation = {
            .swap_xy = swap_xy,
            .mirror_x = mirror_x,
            .mirror_y = mirror_y,
        },
        .color_format = LV_COLOR_FORMAT_RGB565,
        .flags = {
            .buff_dma = 1,
            .buff_spiram = 0,
            .sw_rotate = 0,
            .swap_bytes = 1,
            .full_refresh = 0,
            .direct_mode = 0,
        },
    };

    display_ = lvgl_port_add_disp(&display_cfg);
    if (display_ == nullptr) {
        ESP_LOGE(TAG, "Failed to add display");
        return;
    }
    ESP_LOGI(TAG, "LCD display added");

    if (offset_x != 0 || offset_y != 0) {
        lv_display_set_offset(display_, offset_x, offset_y);
    }

    ESP_LOGI(TAG, "SetupUI start");
    SetupUI();
    ESP_LOGI(TAG, "SetupUI done");
    
    // 初始化时钟桌面UI
    clock_ui_ = new ClockDesktopUI(this);
    ESP_LOGI(TAG, "ClockDesktopUI constructed");
    
    // 初始化设置页面UI
    settings_page_ui_ = new SettingsPageUI(this);
    ESP_LOGI(TAG, "SettingsPageUI constructed");

    // 初始化音乐播放器UI
    music_player_ui_ = new MusicPlayerUI(this);
    ESP_LOGI(TAG, "MusicPlayerUI constructed");

    schedule_alarm_ui_ = new ScheduleAlarmUI(this);
    light_control_ui_ = new LightControlUI(this);
    white_noise_ui_ = new WhiteNoiseUI(this);
    perpetual_calendar_ui_ = new PerpetualCalendarUI(this);

    InitHomeSurfaceAfterChildUis();
    ESP_LOGI(TAG, "Display ctor finished (home clock scheduled async)");
}

RgbLcdDisplay::RgbLcdDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel,
                           int width, int height, int offset_x, int offset_y,
                           bool mirror_x, bool mirror_y, bool swap_xy)
    : LcdDisplay(panel_io, panel, width, height) {

    // draw white
    std::vector<uint16_t> buffer(width_, 0xFFFF);
    for (int y = 0; y < height_; y++) {
        esp_lcd_panel_draw_bitmap(panel_, 0, y, width_, y + 1, buffer.data());
    }

    ESP_LOGI(TAG, "Initialize LVGL library");
    lv_init();

    ESP_LOGI(TAG, "Initialize LVGL port");
    lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    LvglPortApplyHeavyTaskStack(&port_cfg);
    port_cfg.task_priority = 1;
    port_cfg.timer_period_ms = 50;
    lvgl_port_init(&port_cfg);

    ESP_LOGI(TAG, "Adding LCD display");
    const lvgl_port_display_cfg_t display_cfg = {
        .io_handle = panel_io_,
        .panel_handle = panel_,
        .buffer_size = static_cast<uint32_t>(width_ * 20),
        .double_buffer = true,
        .hres = static_cast<uint32_t>(width_),
        .vres = static_cast<uint32_t>(height_),
        .rotation = {
            .swap_xy = swap_xy,
            .mirror_x = mirror_x,
            .mirror_y = mirror_y,
        },
        .flags = {
            .buff_dma = 1,
            .swap_bytes = 0,
            .full_refresh = 1,
            .direct_mode = 1,
        },
    };

    const lvgl_port_display_rgb_cfg_t rgb_cfg = {
        .flags = {
            .bb_mode = true,
            .avoid_tearing = true,
        }
    };
    
    display_ = lvgl_port_add_disp_rgb(&display_cfg, &rgb_cfg);
    if (display_ == nullptr) {
        ESP_LOGE(TAG, "Failed to add RGB display");
        return;
    }
    
    if (offset_x != 0 || offset_y != 0) {
        lv_display_set_offset(display_, offset_x, offset_y);
    }

    SetupUI();
    
    // 初始化时钟桌面UI
    clock_ui_ = new ClockDesktopUI(this);
    
    // 初始化设置页面UI
    settings_page_ui_ = new SettingsPageUI(this);
    
    // 初始化音乐播放器UI
    music_player_ui_ = new MusicPlayerUI(this);

    schedule_alarm_ui_ = new ScheduleAlarmUI(this);
    light_control_ui_ = new LightControlUI(this);
    white_noise_ui_ = new WhiteNoiseUI(this);
    perpetual_calendar_ui_ = new PerpetualCalendarUI(this);

    InitHomeSurfaceAfterChildUis();
}

MipiLcdDisplay::MipiLcdDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel,
                            int width, int height,  int offset_x, int offset_y,
                            bool mirror_x, bool mirror_y, bool swap_xy)
    : LcdDisplay(panel_io, panel, width, height) {

    ESP_LOGI(TAG, "Turning display on");
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_, true));

    ESP_LOGI(TAG, "Initialize LVGL library");
    lv_init();

    ESP_LOGI(TAG, "Initialize LVGL port");
    lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    LvglPortApplyHeavyTaskStack(&port_cfg);
    lvgl_port_init(&port_cfg);

    ESP_LOGI(TAG, "Adding LCD display");
    const lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = panel_io,
        .panel_handle = panel,
        .control_handle = nullptr,
        .buffer_size = static_cast<uint32_t>(width_ * 50),
        .double_buffer = false,
        .hres = static_cast<uint32_t>(width_),
        .vres = static_cast<uint32_t>(height_),
        .monochrome = false,
        .rotation = {
            .swap_xy = swap_xy,
            .mirror_x = mirror_x,
            .mirror_y = mirror_y,
        },
        /* See SpiLcdDisplay: validate buff_spiram + panel DMA before enabling. */
        .flags = {
            .buff_dma = true,
            .buff_spiram = false,
            .sw_rotate = false,
        },
    };

    const lvgl_port_display_dsi_cfg_t dpi_cfg = {
        .flags = {
            .avoid_tearing = false,
        }
    };
    display_ = lvgl_port_add_disp_dsi(&disp_cfg, &dpi_cfg);
    if (display_ == nullptr) {
        ESP_LOGE(TAG, "Failed to add display");
        return;
    }

    if (offset_x != 0 || offset_y != 0) {
        lv_display_set_offset(display_, offset_x, offset_y);
    }

    SetupUI();

    clock_ui_ = new ClockDesktopUI(this);
    settings_page_ui_ = new SettingsPageUI(this);
    music_player_ui_ = new MusicPlayerUI(this);

    schedule_alarm_ui_ = new ScheduleAlarmUI(this);
    light_control_ui_ = new LightControlUI(this);
    white_noise_ui_ = new WhiteNoiseUI(this);
    perpetual_calendar_ui_ = new PerpetualCalendarUI(this);

    InitHomeSurfaceAfterChildUis();
}

LcdDisplay::~LcdDisplay() {
    SetPreviewImage(nullptr);

    {
        DisplayLockGuard lock(this);
#if defined(CONFIG_ENABLE_SCHEDULE_REMINDER) && CONFIG_ENABLE_SCHEDULE_REMINDER
        HideScheduleReminderPopupInLvglTask();
#endif
    }

    if (schedule_alarm_ui_ != nullptr) {
        delete schedule_alarm_ui_;
        schedule_alarm_ui_ = nullptr;
    }
    if (light_control_ui_ != nullptr) {
        delete light_control_ui_;
        light_control_ui_ = nullptr;
    }
    if (white_noise_ui_ != nullptr) {
        delete white_noise_ui_;
        white_noise_ui_ = nullptr;
    }
    if (perpetual_calendar_ui_ != nullptr) {
        delete perpetual_calendar_ui_;
        perpetual_calendar_ui_ = nullptr;
    }
    
    if (settings_page_ui_ != nullptr) {
        delete settings_page_ui_;
        settings_page_ui_ = nullptr;
    }
    
    if (music_player_ui_ != nullptr) {
        delete music_player_ui_;
        music_player_ui_ = nullptr;
    }
    
    if (clock_ui_ != nullptr) {
        delete clock_ui_;
        clock_ui_ = nullptr;
    }
    
    if (gif_controller_) {
        gif_controller_->Stop();
        gif_controller_.reset();
    }
    if (chat_message_gif_controller_) {
        chat_message_gif_controller_->Stop();
        chat_message_gif_controller_.reset();
    }
    
    if (preview_timer_ != nullptr) {
        esp_timer_stop(preview_timer_);
        esp_timer_delete(preview_timer_);
    }

    if (preview_image_ != nullptr) {
        lv_obj_del(preview_image_);
    }
    if (chat_message_label_ != nullptr) {
        lv_obj_del(chat_message_label_);
    }
    if (chat_message_image_ != nullptr) {
        lv_obj_del(chat_message_image_);
    }
    if (wechat_chat_content_ != nullptr) {
        lv_obj_del(wechat_chat_content_);
    }
    if (emoji_image_ != nullptr) {
        lv_obj_del(emoji_image_);
    }
    if (emoji_label_ != nullptr) {
        lv_obj_del(emoji_label_);
    }
    if (emoji_box_ != nullptr) {
        lv_obj_del(emoji_box_);
    }
    if (bottom_bar_ != nullptr) {
        lv_obj_del(bottom_bar_);
    }
    if (top_bar_ != nullptr) {
        lv_obj_del(top_bar_);
        top_bar_ = nullptr;
        top_bar_back_btn_ = nullptr;
        top_bar_back_label_ = nullptr;
        network_label_ = nullptr;
        mute_label_ = nullptr;
        battery_label_ = nullptr;
        status_label_ = nullptr;
        notification_label_ = nullptr;
    }
    if (side_bar_ != nullptr) {
        lv_obj_del(side_bar_);
    }
    if (container_ != nullptr) {
        lv_obj_del(container_);
    }
    if (display_ != nullptr) {
        lv_display_delete(display_);
    }

    if (panel_ != nullptr) {
        esp_lcd_panel_del(panel_);
    }
    if (panel_io_ != nullptr) {
        esp_lcd_panel_io_del(panel_io_);
    }
}

bool LcdDisplay::Lock(int timeout_ms) {
    return lvgl_port_lock(timeout_ms);
}

void LcdDisplay::Unlock() {
    lvgl_port_unlock();
}

void LcdDisplay::SyncClockHomeStatusText() {
    if (clock_ui_ == nullptr || !clock_ui_->IsVisible()) {
        return;
    }
    const char* s =
        last_set_status_text_.empty() ? Lang::Strings::STANDBY : last_set_status_text_.c_str();
    clock_ui_->SetHomeStatusText(s);
}

void LcdDisplay::ApplyClock24HourDisplayPreference(bool use_24h) {
    if (clock_ui_ != nullptr) {
        clock_ui_->SetClock24HourDisplay(use_24h);
    }
}

void LcdDisplay::SetStatus(const char* status) {
    DisplayLockGuard lock(this);
    SetStatusLocked(status);
    SyncClockHomeStatusText();
}

void LcdDisplay::ShowNotification(const char* notification, int duration_ms) {
    DisplayLockGuard lock(this);
    // 与顶栏合并为单一 status 标签，避免 LVGL flex 下双标签占位成「两行状态栏」
    if (status_label_ == nullptr) {
        return;
    }
    lv_label_set_text(status_label_, notification != nullptr ? notification : "");
    lv_obj_remove_flag(status_label_, LV_OBJ_FLAG_HIDDEN);
    BringTopAndStatusBarToFront();
    esp_timer_stop(notification_timer_);
    ESP_ERROR_CHECK(esp_timer_start_once(notification_timer_, duration_ms * 1000));
}

void LcdDisplay::ShowNotification(const std::string& notification, int duration_ms) {
    ShowNotification(notification.c_str(), duration_ms);
}

void LcdDisplay::OnNotificationTimerDismissedLocked() {
    if (status_label_ == nullptr) {
        return;
    }
    const char* s =
        last_set_status_text_.empty() ? Lang::Strings::STANDBY : last_set_status_text_.c_str();
    lv_label_set_text(status_label_, s);
    lv_obj_remove_flag(status_label_, LV_OBJ_FLAG_HIDDEN);
}

void LcdDisplay::SetupUI() {
    DisplayLockGuard lock(this);
    LvglTheme* lvgl_theme = static_cast<LvglTheme*>(current_theme_);
    lvgl_ui_styles_apply_theme(lvgl_theme);
    auto text_font = lvgl_theme->text_font()->font();
    auto icon_font = lvgl_theme->icon_font()->font();

    auto screen = lv_screen_active();
    lv_obj_set_style_text_font(screen, text_font, 0);
    lv_obj_set_style_text_color(screen, lvgl_theme->text_color(), 0);
    lv_obj_set_style_bg_color(screen, lvgl_theme->background_color(), 0);
    container_ = lv_obj_create(screen);
    lv_obj_set_size(container_, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_style_radius(container_, 0, 0);
    lv_obj_set_flex_flow(container_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(container_, 0, 0);
    lv_obj_set_style_border_width(container_, 0, 0);
    lv_obj_set_style_pad_row(container_, 0, 0);
    lv_obj_set_style_bg_color(container_, lvgl_theme->background_color(), 0);
    lv_obj_set_style_border_color(container_, lvgl_theme->border_color(), 0);
    lv_obj_add_flag(container_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(container_, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_flag(container_, LV_OBJ_FLAG_GESTURE_BUBBLE);

    emoji_box_ = lv_obj_create(screen);
    lv_obj_set_size(emoji_box_, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(emoji_box_, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(emoji_box_, lvgl_theme->background_color(), 0);
    lv_obj_set_style_pad_all(emoji_box_, 0, 0);
    lv_obj_set_style_pad_row(emoji_box_, 4, 0);
    lv_obj_set_style_border_width(emoji_box_, 0, 0);
    lv_obj_set_flex_flow(emoji_box_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(emoji_box_, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_align(emoji_box_, LV_ALIGN_CENTER, 0, 0);
    lv_obj_add_flag(emoji_box_, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_flag(emoji_box_, LV_OBJ_FLAG_GESTURE_BUBBLE);

    emoji_image_ = lv_img_create(emoji_box_);
    lv_obj_set_size(emoji_image_, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_add_flag(emoji_image_, LV_OBJ_FLAG_HIDDEN);

    emoji_label_ = lv_label_create(emoji_box_);
    lv_obj_set_style_text_font(emoji_label_, text_font, 0);
    lv_obj_set_style_text_color(emoji_label_, lvgl_theme->text_color(), 0);
    lv_obj_set_style_text_align(emoji_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(emoji_label_, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(emoji_label_, LV_HOR_RES - 40);
    lv_label_set_text(emoji_label_, "");
    lv_obj_add_flag(emoji_label_, LV_OBJ_FLAG_HIDDEN);

    /* Middle layer: preview_image_ - centered display */
    preview_image_ = lv_image_create(screen);
    lv_obj_set_size(preview_image_, width_, height_);
    lv_obj_align(preview_image_, LV_ALIGN_CENTER, 0, 0);
    lv_obj_add_flag(preview_image_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(preview_image_, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_flag(preview_image_, LV_OBJ_FLAG_GESTURE_BUBBLE);

    /* Layer 1: Top bar - for status icons */
    top_bar_ = lv_obj_create(screen);
    lv_obj_set_size(top_bar_, LV_HOR_RES, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(top_bar_, 0, 0);
    lv_obj_set_style_bg_opa(top_bar_, LV_OPA_50, 0);  // 50% opacity background
    lv_obj_set_style_bg_color(top_bar_, lvgl_theme->background_color(), 0);
    lv_obj_set_style_border_width(top_bar_, 0, 0);
    lv_obj_set_style_pad_all(top_bar_, 0, 0);
    lv_obj_set_style_pad_top(top_bar_, lvgl_theme->spacing(1), 0);
    lv_obj_set_style_pad_bottom(top_bar_, lvgl_theme->spacing(1), 0);
    lv_obj_set_style_pad_left(top_bar_, lvgl_theme->spacing(4), 0);
    lv_obj_set_style_pad_right(top_bar_, lvgl_theme->spacing(4), 0);
    lv_obj_set_style_pad_column(top_bar_, lvgl_theme->spacing(2), 0);
    lv_obj_set_flex_flow(top_bar_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(top_bar_, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollbar_mode(top_bar_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_align(top_bar_, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_add_flag(top_bar_, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_flag(top_bar_, LV_OBJ_FLAG_GESTURE_BUBBLE);

    const lv_font_t* large_if = lvgl_theme->large_icon_font() != nullptr
        ? lvgl_theme->large_icon_font()->font()
        : icon_font;

    top_bar_back_btn_ = lv_btn_create(top_bar_);
    lv_obj_set_size(top_bar_back_btn_, 64, 48);
    lv_obj_set_style_bg_opa(top_bar_back_btn_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(top_bar_back_btn_, 0, 0);
    lv_obj_set_style_shadow_width(top_bar_back_btn_, 0, 0);
    lv_obj_set_style_pad_all(top_bar_back_btn_, 0, 0);
    lv_obj_add_event_cb(top_bar_back_btn_, OnAiTopBarBackClicked, LV_EVENT_CLICKED, nullptr);
    top_bar_back_label_ = lv_label_create(top_bar_back_btn_);
    lv_obj_set_style_text_font(top_bar_back_label_, large_if, 0);
    lv_label_set_text(top_bar_back_label_, FONT_AWESOME_ANGLE_LEFT);
    lv_obj_set_style_text_color(top_bar_back_label_, lvgl_theme->text_color(), 0);
    lv_obj_center(top_bar_back_label_);

    status_label_ = lv_label_create(top_bar_);
    lv_obj_set_flex_grow(status_label_, 1);
    lv_obj_set_style_min_width(status_label_, 0, 0);
    lv_label_set_long_mode(status_label_, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_align(status_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(status_label_, text_font, 0);
    lv_obj_set_style_text_color(status_label_, lvgl_theme->text_color(), 0);
    lv_label_set_text(status_label_, Lang::Strings::INITIALIZING);
    notification_label_ = nullptr;

    // 滚动状态标签在 flex 里常把 intrinsic 宽度撑到接近整屏，挤掉右侧 WiFi/静音/电量。
    // 设置页等子 UI 用「左图标 | 中间标题 grow | 右图标」且中间为短标题无此问题。
    {
        constexpr lv_coord_t k_reserve_back_and_icons = 64 + 160;
        lv_coord_t max_mid = static_cast<lv_coord_t>(width_) - k_reserve_back_and_icons;
        if (max_mid < 80) {
            max_mid = 80;
        }
        lv_obj_set_style_max_width(status_label_, max_mid, 0);
    }

    lv_obj_t* right_icons = lv_obj_create(top_bar_);
    lv_obj_set_size(right_icons, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(right_icons, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(right_icons, 0, 0);
    lv_obj_set_style_pad_all(right_icons, 0, 0);
    lv_obj_set_style_pad_column(right_icons, 12, 0);
    lv_obj_set_flex_flow(right_icons, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(right_icons, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_min_width(right_icons, 120, 0);

    network_label_ = lv_label_create(right_icons);
    lv_label_set_text(network_label_, "");

    mute_label_ = lv_label_create(right_icons);
    lv_label_set_text(mute_label_, "");

    battery_label_ = lv_label_create(right_icons);
    lv_label_set_text(battery_label_, "");

    // 与大屏时钟顶栏、设置页一致：line_height>=40 时用 large_icon_font，否则 Font Awesome WiFi 字形不显示
    LvglUiApplyMuteNetworkBatteryFonts(mute_label_, network_label_, battery_label_, lvgl_theme);

    bottom_bar_ = lv_obj_create(screen);
    lv_obj_set_width(bottom_bar_, LV_HOR_RES);
    lv_obj_set_height(bottom_bar_, LV_SIZE_CONTENT);
    lv_obj_set_style_min_height(bottom_bar_, 48, 0); // Set minimum height 48
    lv_obj_set_style_radius(bottom_bar_, 0, 0);
    lvgl_ui_styles_bind_semi_overlay(bottom_bar_);
    lv_obj_set_style_text_color(bottom_bar_, lvgl_theme->text_color(), 0);
    lv_obj_set_style_pad_top(bottom_bar_, lvgl_theme->spacing(2), 0);
    lv_obj_set_style_pad_bottom(bottom_bar_, lvgl_theme->spacing(2), 0);
    lv_obj_set_style_pad_left(bottom_bar_, lvgl_theme->spacing(4), 0);
    lv_obj_set_style_pad_right(bottom_bar_, lvgl_theme->spacing(4), 0);
    lv_obj_set_style_border_width(bottom_bar_, 0, 0);
    lv_obj_align(bottom_bar_, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_scrollbar_mode(bottom_bar_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(bottom_bar_, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_flag(bottom_bar_, LV_OBJ_FLAG_GESTURE_BUBBLE);

    /* chat_message_label_ placed in bottom_bar_ and vertically centered */
    chat_message_label_ = lv_label_create(bottom_bar_);
    lv_label_set_text(chat_message_label_, "");
    lv_obj_set_width(chat_message_label_, LV_HOR_RES - lvgl_theme->spacing(8)); // Subtract left and right padding
    lv_label_set_long_mode(chat_message_label_, LV_LABEL_LONG_WRAP); // Auto wrap mode
    lv_obj_set_style_text_align(chat_message_label_, LV_TEXT_ALIGN_CENTER, 0); // Center text alignment
    lv_obj_set_style_text_color(chat_message_label_, lvgl_theme->text_color(), 0);
    lv_obj_align(chat_message_label_, LV_ALIGN_CENTER, 0, 0); // Vertically and horizontally centered in bottom_bar_

    chat_message_image_ = lv_image_create(bottom_bar_);
    lv_obj_set_size(chat_message_image_, LV_HOR_RES, LV_SIZE_CONTENT);
    lv_obj_align(chat_message_image_, LV_ALIGN_CENTER, 0, 0);
    lv_obj_add_flag(chat_message_image_, LV_OBJ_FLAG_HIDDEN);

    // WeChat bubble list (runtime switched, hidden by default)
    wechat_chat_content_ = lv_obj_create(screen);
    lv_obj_set_size(wechat_chat_content_, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_style_radius(wechat_chat_content_, 0, 0);
    lv_obj_set_style_pad_all(wechat_chat_content_, lvgl_theme->spacing(0), 0);
    lv_obj_set_style_border_width(wechat_chat_content_, 0, 0);
    // Keep this layer transparent so animated emoji/GIF can stay as chat background.
    lv_obj_set_style_bg_color(wechat_chat_content_, lvgl_theme->chat_background_color(), 0);
    lv_obj_set_style_bg_opa(wechat_chat_content_, LV_OPA_TRANSP, 0);
    lv_obj_set_scrollbar_mode(wechat_chat_content_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_scroll_dir(wechat_chat_content_, LV_DIR_VER);
    lv_obj_set_flex_flow(wechat_chat_content_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(wechat_chat_content_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(wechat_chat_content_, lvgl_theme->spacing(5), 0);
    lv_obj_align(wechat_chat_content_, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_update_layout(top_bar_);
    lv_obj_set_style_pad_top(wechat_chat_content_,
                             lv_obj_get_height(top_bar_) + lvgl_theme->spacing(8), 0);
    lv_obj_add_flag(wechat_chat_content_, LV_OBJ_FLAG_HIDDEN);

    low_battery_popup_ = lv_obj_create(screen);
    lv_obj_set_scrollbar_mode(low_battery_popup_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_size(low_battery_popup_, LV_HOR_RES * 0.9, text_font->line_height * 2);
    lv_obj_align(low_battery_popup_, LV_ALIGN_BOTTOM_MID, 0, -lvgl_theme->spacing(4));
    lv_obj_set_style_bg_color(low_battery_popup_, lvgl_theme->low_battery_color(), 0);
    lv_obj_set_style_radius(low_battery_popup_, lvgl_theme->spacing(4), 0);
    lv_obj_add_flag(low_battery_popup_, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_flag(low_battery_popup_, LV_OBJ_FLAG_GESTURE_BUBBLE);
    
    low_battery_label_ = lv_label_create(low_battery_popup_);
    lv_label_set_text(low_battery_label_, Lang::Strings::BATTERY_NEED_CHARGE);
    lv_obj_set_style_text_color(low_battery_label_, lv_color_white(), 0);
    lv_obj_center(low_battery_label_);
    lv_obj_add_flag(low_battery_popup_, LV_OBJ_FLAG_HIDDEN);
    

    volume_bar_container_ = lv_obj_create(screen);
    lv_obj_set_size(volume_bar_container_, 70, 180);
    lv_obj_align(volume_bar_container_, LV_ALIGN_LEFT_MID, 10, 0);
    lv_obj_set_style_bg_opa(volume_bar_container_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_radius(volume_bar_container_, 0, 0);
    lv_obj_set_style_border_width(volume_bar_container_, 0, 0);
    lv_obj_set_style_pad_all(volume_bar_container_, 0, 0);
    lv_obj_set_flex_flow(volume_bar_container_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(volume_bar_container_, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_SPACE_BETWEEN);
    lv_obj_set_style_pad_row(volume_bar_container_, 0, 0);
    lv_obj_set_style_pad_column(volume_bar_container_, 0, 0);
    lv_obj_clear_flag(volume_bar_container_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(volume_bar_container_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(volume_bar_container_, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_flag(volume_bar_container_, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_flag(volume_bar_container_, LV_OBJ_FLAG_CLICKABLE);

    volume_bar_ = lv_slider_create(volume_bar_container_);
    lv_obj_set_size(volume_bar_, 16, 120);
    lv_slider_set_range(volume_bar_, 0, 100);
    lv_slider_set_mode(volume_bar_, LV_SLIDER_MODE_NORMAL);
    lvgl_ui_styles_bind_slider(volume_bar_);
    lv_obj_add_flag(volume_bar_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(
        volume_bar_,
        [](lv_event_t* e) {
            if (lv_event_get_code(e) != LV_EVENT_PRESSING) {
                return;
            }
            auto* display = static_cast<LcdDisplay*>(lv_event_get_user_data(e));
            if (display == nullptr) {
                return;
            }

            lv_indev_t* indev = lv_indev_active();
            if (indev == nullptr) {
                return;
            }
            lv_point_t p;
            lv_indev_get_point(indev, &p);

            auto* slider = static_cast<lv_obj_t*>(lv_event_get_target(e));
            lv_area_t a;
            lv_obj_get_coords(slider, &a);

            // Slider is vertical (height > width): map y to [0..100], top=max.
            const int32_t height = a.y2 - a.y1;
            if (height <= 0) {
                return;
            }
            int32_t rel = p.y - a.y1;
            if (rel < 0) rel = 0;
            if (rel > height) rel = height;
            const int32_t value = 100 - (rel * 100) / height;

            lv_slider_set_value(slider, value, LV_ANIM_OFF);

            if (auto* codec = Board::GetInstance().GetAudioCodec()) {
                codec->SetOutputVolume(value);
            }
            const int vol_copy = value;
            Application::GetInstance().Schedule([vol_copy]() {
                Settings audio_settings("audio", true);
                audio_settings.SetInt("output_volume", vol_copy);
            });
            display->UpdateVolume(value);
        },
        LV_EVENT_PRESSING,
        this);
    lv_obj_add_event_cb(
        volume_bar_,
        [](lv_event_t* e) {
            const lv_event_code_t code = lv_event_get_code(e);
            auto* display = static_cast<LcdDisplay*>(lv_event_get_user_data(e));
            if (display == nullptr) {
                return;
            }
            // Keep the volume overlay visible while dragging.
            if (code == LV_EVENT_PRESSED) {
                if (display->volume_timer_ != nullptr) {
                    esp_timer_stop(display->volume_timer_);
                }
            } else if (code == LV_EVENT_RELEASED) {
                if (display->volume_timer_ != nullptr) {
                    esp_timer_stop(display->volume_timer_);
                    esp_timer_start_once(display->volume_timer_, 3 * 1000000);
                }
            }
        },
        LV_EVENT_ALL,
        this);
    lv_obj_add_event_cb(
        volume_bar_,
        [](lv_event_t* e) {
            if (lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) {
                return;
            }
            auto* display = static_cast<LcdDisplay*>(lv_event_get_user_data(e));
            if (display == nullptr) {
                return;
            }
            auto* slider = static_cast<lv_obj_t*>(lv_event_get_target(e));
            const int volume = lv_slider_get_value(slider);
            if (auto* codec = Board::GetInstance().GetAudioCodec()) {
                codec->SetOutputVolume(volume);
            }
            const int vol_copy = volume;
            Application::GetInstance().Schedule([vol_copy]() {
                Settings audio_settings("audio", true);
                audio_settings.SetInt("output_volume", vol_copy);
            });
            display->UpdateVolume(volume);
        },
        LV_EVENT_VALUE_CHANGED,
        this);
    lv_obj_set_style_margin_left(volume_bar_, 12, 0);
    lv_obj_set_style_margin_right(volume_bar_, 12, 0);

    volume_icon_label_ = lv_label_create(volume_bar_container_);
    lv_obj_set_style_text_font(volume_icon_label_, icon_font, 0);
    lv_obj_set_style_text_color(volume_icon_label_, lvgl_theme->text_color(), 0);
    lv_obj_set_style_text_align(volume_icon_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_pad_all(volume_icon_label_, 0, 0);
    lv_obj_set_style_margin_top(volume_icon_label_, 10, 0);
    lv_obj_set_width(volume_icon_label_, LV_PCT(100));
    lv_label_set_text(volume_icon_label_, FONT_AWESOME_VOLUME_HIGH);

    UpdateUILayoutLocked();
}

void LcdDisplay::SetPreviewImage(std::unique_ptr<LvglImage> image) {
    DisplayLockGuard lock(this);
    if (preview_image_ == nullptr) {
        ESP_LOGE(TAG, "Preview image is not initialized");
        return;
    }

    if (image == nullptr) {
        esp_timer_stop(preview_timer_);
        lv_obj_remove_flag(emoji_box_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(preview_image_, LV_OBJ_FLAG_HIDDEN);
        // Restore normal layout (e.g. bottom bar) when leaving preview
        UpdateUILayoutLocked();
        preview_image_cached_.reset();
        return;
    }

    preview_image_cached_ = std::move(image);
    auto img_dsc = preview_image_cached_->image_dsc();

    lv_image_set_src(preview_image_, img_dsc);
    lv_obj_set_size(preview_image_, width_, height_);
    lv_obj_align(preview_image_, LV_ALIGN_CENTER, 0, 0);
    if (img_dsc->header.w > 0 && img_dsc->header.h > 0) {
        lv_coord_t scale_w = (width_ * 256) / img_dsc->header.w;
        lv_coord_t scale_h = (height_ * 256) / img_dsc->header.h;
        lv_coord_t scale = (scale_w > scale_h) ? scale_w : scale_h;
        lv_image_set_scale(preview_image_, scale);
    }

    lv_obj_add_flag(emoji_box_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(preview_image_, LV_OBJ_FLAG_HIDDEN);
    if (bottom_bar_ != nullptr) {
        lv_obj_add_flag(bottom_bar_, LV_OBJ_FLAG_HIDDEN);
    }
    if (wechat_chat_content_ != nullptr && chat_ui_mode_ == ChatUIMode::Wechat) {
        lv_obj_add_flag(wechat_chat_content_, LV_OBJ_FLAG_HIDDEN);
    }
    esp_timer_stop(preview_timer_);
    ESP_ERROR_CHECK(esp_timer_start_once(preview_timer_, PREVIEW_IMAGE_DURATION_MS * 1000));
}

void LcdDisplay::SetChatMessage(const char* role, const char* content) {
    DisplayLockGuard lock(this);
    if (chat_ui_mode_ == ChatUIMode::Wechat) {
        SetChatMessageWechatLocked(role, content);
        return;
    }
    if (chat_message_label_ == nullptr) {
        return;
    }

    std::string content_str(content);

    // 通用：隐藏 GIF 图片并显示文字标签
    auto hide_image_and_show_label = [this]() {
        if (chat_message_image_ != nullptr && !lv_obj_has_flag(chat_message_image_, LV_OBJ_FLAG_HIDDEN)) {
            if (chat_message_gif_controller_) {
                chat_message_gif_controller_->Stop();
                chat_message_gif_controller_.reset();
            }
            lv_obj_add_flag(chat_message_image_, LV_OBJ_FLAG_HIDDEN);
        }
        if (chat_message_label_ != nullptr) {
            lv_obj_remove_flag(chat_message_label_, LV_OBJ_FLAG_HIDDEN);
        }
    };

    if (content_str.rfind("%", 0) == 0) {
        return;
    }

    bool has_text_content = (content != nullptr && strlen(content) > 0);

    if (has_text_content) {
        hide_image_and_show_label();
        PauseCenterEmotionGifsForTextOverlayLocked();
    }

    lv_label_set_text(chat_message_label_, content != nullptr ? content : "");
}

void LcdDisplay::BringTopAndStatusBarToFront() {
    if (top_bar_ != nullptr) {
        lv_obj_move_foreground(top_bar_);
    }
}

void LcdDisplay::SetChatUIMode(ChatUIMode mode) {
    DisplayLockGuard lock(this);

    if (chat_ui_mode_ == mode) {
        return;
    }

    chat_ui_mode_ = mode;
    ESP_LOGI(TAG, "Chat UI mode -> %s", (chat_ui_mode_ == ChatUIMode::Wechat) ? "wechat" : "default");
    {
        Settings settings("display", true);
        settings.SetString("chat_ui_mode", (chat_ui_mode_ == ChatUIMode::Wechat) ? "wechat" : "default");
    }

    if (chat_message_gif_controller_) {
        chat_message_gif_controller_->Stop();
        chat_message_gif_controller_.reset();
    }

    if (mode == ChatUIMode::Wechat) {
        if (bottom_bar_ != nullptr) {
            lv_obj_add_flag(bottom_bar_, LV_OBJ_FLAG_HIDDEN);
        }
        if (chat_message_label_ != nullptr) {
            lv_obj_add_flag(chat_message_label_, LV_OBJ_FLAG_HIDDEN);
        }
        if (chat_message_image_ != nullptr) {
            lv_obj_add_flag(chat_message_image_, LV_OBJ_FLAG_HIDDEN);
        }

        if (wechat_chat_content_ != nullptr) {
            lv_obj_add_flag(wechat_chat_content_, LV_OBJ_FLAG_HIDDEN);
            ClearWechatChatMessagesLocked();
        }
        BringTopAndStatusBarToFront();
    } else {
        if (wechat_chat_content_ != nullptr) {
            lv_obj_add_flag(wechat_chat_content_, LV_OBJ_FLAG_HIDDEN);
            ClearWechatChatMessagesLocked();
        }

        if (bottom_bar_ != nullptr) {
            if (hide_subtitle_) {
                lv_obj_add_flag(bottom_bar_, LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_remove_flag(bottom_bar_, LV_OBJ_FLAG_HIDDEN);
            }
        }

        // Default UI will manage showing/hiding on next SetChatMessage call.
        if (chat_message_label_ != nullptr) {
            lv_obj_remove_flag(chat_message_label_, LV_OBJ_FLAG_HIDDEN);
        }
        if (chat_message_image_ != nullptr) {
            lv_obj_add_flag(chat_message_image_, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

void LcdDisplay::ClearWechatChatMessagesLocked() {
    if (wechat_chat_content_ == nullptr) {
        return;
    }
    lv_obj_clean(wechat_chat_content_);
}

void LcdDisplay::ClearAiSessionChatHistoryLocked() {
    if (chat_message_gif_controller_) {
        chat_message_gif_controller_->Stop();
        chat_message_gif_controller_.reset();
    }
    if (chat_message_label_ != nullptr) {
        lv_label_set_text(chat_message_label_, "");
    }
    if (chat_message_image_ != nullptr) {
        lv_obj_add_flag(chat_message_image_, LV_OBJ_FLAG_HIDDEN);
    }
    ClearWechatChatMessagesLocked();
}

void LcdDisplay::PauseCenterEmotionGifsForTextOverlayLocked() {
    auto& app = Application::GetInstance();
    if (app.GetDeviceState() == kDeviceStateActivating && app.ActivationNeedsBindingQr()) {
        return;
    }
    if (gif_controller_) {
        gif_controller_->Stop();
        gif_controller_.reset();
    }
    if (emoji_image_ != nullptr) {
        lv_obj_add_flag(emoji_image_, LV_OBJ_FLAG_HIDDEN);
    }
}

void LcdDisplay::UpdateWechatChatBubbleStylesLocked() {
    if (wechat_chat_content_ == nullptr || current_theme_ == nullptr) {
        return;
    }

    auto lvgl_theme = static_cast<LvglTheme*>(current_theme_);
    if (lvgl_theme == nullptr) {
        return;
    }

    const uint32_t child_count = lv_obj_get_child_cnt(wechat_chat_content_);
    for (uint32_t i = 0; i < child_count; i++) {
        lv_obj_t* wrap = lv_obj_get_child(wechat_chat_content_, i);
        if (wrap == nullptr) {
            continue;
        }

        // wrap[0] is bubble
        lv_obj_t* bubble = lv_obj_get_child(wrap, 0);
        if (bubble == nullptr) {
            continue;
        }

        void* ud = lv_obj_get_user_data(bubble);
        if (ud == nullptr) {
            continue;
        }
        const char* bubble_type = static_cast<const char*>(ud);

        // Bubble background
        if (strcmp(bubble_type, "user") == 0) {
            lv_obj_set_style_bg_color(bubble, lvgl_theme->user_bubble_color(), 0);
        } else if (strcmp(bubble_type, "assistant") == 0) {
            lv_obj_set_style_bg_color(bubble, lvgl_theme->assistant_bubble_color(), 0);
        } else if (strcmp(bubble_type, "system") == 0) {
            lv_obj_set_style_bg_color(bubble, lvgl_theme->system_bubble_color(), 0);
        }
        lv_obj_set_style_border_color(bubble, lvgl_theme->border_color(), 0);

        // Bubble text label
        if (lv_obj_get_child_cnt(bubble) > 0) {
            lv_obj_t* text = lv_obj_get_child(bubble, 0);
            if (text != nullptr) {
                if (strcmp(bubble_type, "system") == 0) {
                    lv_obj_set_style_text_color(text, lvgl_theme->system_text_color(), 0);
                } else if (strcmp(bubble_type, "user") == 0) {
                    lv_obj_set_style_text_color(text, lv_color_white(), 0);
                } else if (strcmp(bubble_type, "assistant") == 0) {
                    const bool dark_chat = (lvgl_theme->name() == "dark");
                    lv_obj_set_style_text_color(text,
                                                dark_chat ? lv_color_white() : lvgl_theme->text_color(),
                                                0);
                } else {
                    lv_obj_set_style_text_color(text, lvgl_theme->text_color(), 0);
                }
            }
        }
    }
}

void LcdDisplay::SetChatMessageWechatLocked(const char* role, const char* content) {
    if (wechat_chat_content_ == nullptr) {
        return;
    }
    if (content == nullptr) {
        return;
    }

    const std::string content_str(content);
    if (content_str.empty()) {
        return;
    }

    PauseCenterEmotionGifsForTextOverlayLocked();
    if (ui_surface_ == UiSurface::AiSession) {
        lv_obj_remove_flag(wechat_chat_content_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(wechat_chat_content_);
        BringTopAndStatusBarToFront();
    } else {
        lv_obj_add_flag(wechat_chat_content_, LV_OBJ_FLAG_HIDDEN);
    }

#if defined(CONFIG_IDF_TARGET_ESP32P4)
    const uint32_t MAX_MESSAGES = 40;
#else
    const uint32_t MAX_MESSAGES = 20;
#endif

    auto lvgl_theme = static_cast<LvglTheme*>(current_theme_);
    if (lvgl_theme == nullptr) {
        return;
    }

    const bool dark_chat = (lvgl_theme->name() == "dark");

    auto add_bubble = [&](const char* bubble_role, const char* bubble_text) {
        if (bubble_role == nullptr || bubble_text == nullptr) {
            return;
        }

        // Message count limit
        uint32_t child_count = lv_obj_get_child_cnt(wechat_chat_content_);
        if (child_count >= MAX_MESSAGES) {
            lv_obj_t* first_wrap = lv_obj_get_child(wechat_chat_content_, 0);
            if (first_wrap != nullptr) {
                lv_obj_del(first_wrap);
                child_count = lv_obj_get_child_cnt(wechat_chat_content_);
            }
        }

        // Collapse consecutive system messages
        if (strcmp(bubble_role, "system") == 0) {
            child_count = lv_obj_get_child_cnt(wechat_chat_content_);
            if (child_count > 0) {
                lv_obj_t* last_wrap = lv_obj_get_child(wechat_chat_content_, child_count - 1);
                if (last_wrap != nullptr && lv_obj_is_valid(last_wrap) && lv_obj_get_child_cnt(last_wrap) > 0) {
                    lv_obj_t* last_bubble = lv_obj_get_child(last_wrap, 0);
                    if (last_bubble != nullptr && lv_obj_is_valid(last_bubble)) {
                        void* ud = lv_obj_get_user_data(last_bubble);
                        if (ud != nullptr && strcmp(static_cast<const char*>(ud), "system") == 0) {
                            lv_obj_del(last_wrap);
                        }
                    }
                }
            }
        }

        lv_obj_t* wrap = lv_obj_create(wechat_chat_content_);
        lv_obj_set_width(wrap, LV_HOR_RES);
        lv_obj_set_height(wrap, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(wrap, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(wrap, 0, 0);
        lv_obj_set_style_pad_all(wrap, 0, 0);
        lv_obj_clear_flag(wrap, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scrollbar_mode(wrap, LV_SCROLLBAR_MODE_OFF);
        lv_obj_set_scroll_dir(wrap, LV_DIR_NONE);

        lv_obj_t* msg_bubble = lv_obj_create(wrap);
        const lv_coord_t bubble_pad = lvgl_theme->spacing(6);
        lv_obj_set_style_radius(msg_bubble, 10, 0);
        lv_obj_set_style_bg_opa(msg_bubble, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(msg_bubble, 0, 0);
        lv_obj_set_style_pad_all(msg_bubble, bubble_pad, 0);
        lv_obj_clear_flag(msg_bubble, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scrollbar_mode(msg_bubble, LV_SCROLLBAR_MODE_OFF);
        lv_obj_set_scroll_dir(msg_bubble, LV_DIR_NONE);

        // Bubble text
        lv_obj_t* msg_text = lv_label_create(msg_bubble);
        lv_label_set_text(msg_text, bubble_text);
        lv_label_set_long_mode(msg_text, LV_LABEL_LONG_WRAP);

        // Measure single-line width, then cap outer bubble so long lines wrap (narrower than screen).
        lv_obj_set_width(msg_text, LV_SIZE_CONTENT);
        lv_obj_update_layout(msg_text);
        lv_coord_t text_width = lv_obj_get_width(msg_text);

        const lv_coord_t max_outer =
            LV_MIN(LV_HOR_RES * 70 / 100, LV_HOR_RES - lvgl_theme->spacing(32));
        const lv_coord_t max_inner = LV_MAX(max_outer - 2 * bubble_pad, lvgl_theme->spacing(8));
        const lv_coord_t min_inner = 24;
        lv_coord_t inner_w = (text_width < min_inner) ? min_inner : text_width;
        if (inner_w > max_inner) {
            inner_w = max_inner;
        }
        const lv_coord_t outer_w = inner_w + 2 * bubble_pad;

        lv_obj_set_width(msg_text, inner_w);
        lv_obj_set_width(msg_bubble, outer_w);
        lv_obj_set_height(msg_bubble, LV_SIZE_CONTENT);

        if (strcmp(bubble_role, "user") == 0) {
            lv_obj_set_style_bg_color(msg_bubble, lvgl_theme->user_bubble_color(), 0);
            lv_obj_set_style_text_color(msg_text, lv_color_white(), 0);
            lv_obj_set_user_data(msg_bubble, (void*)"user");
            lv_obj_align(msg_bubble, LV_ALIGN_RIGHT_MID, -12, 0);
        } else if (strcmp(bubble_role, "assistant") == 0) {
            lv_obj_set_style_bg_color(msg_bubble, lvgl_theme->assistant_bubble_color(), 0);
            lv_obj_set_style_text_color(msg_text,
                                        dark_chat ? lv_color_white() : lvgl_theme->text_color(),
                                        0);
            lv_obj_set_user_data(msg_bubble, (void*)"assistant");
            lv_obj_align(msg_bubble, LV_ALIGN_LEFT_MID, 12, 0);
        } else {  // system
            lv_obj_set_style_bg_color(msg_bubble, lvgl_theme->system_bubble_color(), 0);
            lv_obj_set_style_text_color(msg_text, lvgl_theme->system_text_color(), 0);
            lv_obj_set_user_data(msg_bubble, (void*)"system");
            lv_obj_align(msg_bubble, LV_ALIGN_CENTER, 0, 0);
        }
        lv_obj_scroll_to_view_recursive(wrap, LV_ANIM_ON);

        ESP_LOGI(TAG, "Wechat bubble added: role=%s len=%u",
                 bubble_role, (unsigned)strlen(bubble_text));
    };

    if (content_str.rfind("%", 0) == 0) {
        return;
    }

    const char* safe_role = (role != nullptr) ? role : "system";

    if (strcmp(safe_role, "user") == 0 || strcmp(safe_role, "assistant") == 0 || strcmp(safe_role, "system") == 0) {
        add_bubble(safe_role, content);
    } else {
        add_bubble("system", content);
    }
}

void LcdDisplay::SetEmotion(const char* emotion) {
    if (ui_surface_ != UiSurface::AiSession) {
        return;
    }
    (void)emotion;
}

void LcdDisplay::SetTheme(Theme* theme) {
    DisplayLockGuard lock(this);
    
    auto lvgl_theme = static_cast<LvglTheme*>(theme);
    if (lvgl_theme == nullptr) {
        ESP_LOGE(TAG, "SetTheme: lvgl_theme is null");
        return;
    }
    
    if (lvgl_theme->text_font() == nullptr || 
        lvgl_theme->icon_font() == nullptr || 
        lvgl_theme->large_icon_font() == nullptr) {
        ESP_LOGE(TAG, "SetTheme: font is null");
        return;
    }
    
    lv_obj_t* screen = lv_screen_active();
    if (screen == nullptr) {
        ESP_LOGE(TAG, "SetTheme: screen is null");
        return;
    }

    auto text_font = lvgl_theme->text_font()->font();
    auto icon_font = lvgl_theme->icon_font()->font();
    auto large_icon_font = lvgl_theme->large_icon_font()->font();
    
    if (text_font == nullptr || icon_font == nullptr || large_icon_font == nullptr) {
        ESP_LOGE(TAG, "SetTheme: font pointer is null");
        return;
    }

    lvgl_ui_styles_apply_theme(lvgl_theme);

    LvglUiApplyMuteNetworkBatteryFonts(mute_label_, network_label_, battery_label_, lvgl_theme);

    lv_obj_enable_style_refresh(false);

    lv_display_t* disp = lv_obj_get_display(screen);
    const bool batch_inval = (disp != nullptr);
    if (batch_inval) {
        lv_display_enable_invalidation(disp, false);
    }

    lv_obj_set_style_text_font(screen, text_font, 0);
    lv_obj_set_style_text_color(screen, lvgl_theme->text_color(), 0);

    if (lvgl_theme->background_image() != nullptr) {
        lv_obj_set_style_bg_image_src(container_, lvgl_theme->background_image()->image_dsc(), 0);
    } else {
        lv_obj_set_style_bg_image_src(container_, nullptr, 0);
        lv_obj_set_style_bg_color(container_, lvgl_theme->background_color(), 0);
    }
    
    current_theme_ = lvgl_theme;
    UpdateStatusBarStyleLocked();

    if (wechat_chat_content_ != nullptr) {
        lv_obj_set_style_bg_color(wechat_chat_content_, lvgl_theme->chat_background_color(), 0);
        lv_obj_set_style_bg_opa(wechat_chat_content_, LV_OPA_TRANSP, 0);
    }
    
    lv_obj_set_style_text_color(emoji_label_, lvgl_theme->text_color(), 0);

    if (chat_message_label_ != nullptr) {
        lv_obj_set_style_text_color(chat_message_label_, lvgl_theme->text_color(), 0);
    }
    
    if (emoji_label_ != nullptr) {
        lv_obj_set_style_text_color(emoji_label_, lvgl_theme->text_color(), 0);
    }
    

    if (chat_ui_mode_ == ChatUIMode::Wechat) {
        UpdateWechatChatBubbleStylesLocked();
    }

    if (volume_icon_label_ != nullptr) {
        lv_obj_set_style_text_color(volume_icon_label_, lvgl_theme->text_color(), 0);
    }

    lv_obj_set_style_bg_color(low_battery_popup_, lvgl_theme->low_battery_color(), 0);

    if (clock_ui_ != nullptr) {
        clock_ui_->SetTheme(lvgl_theme);
    }
    
    if (settings_page_ui_ != nullptr) {
        settings_page_ui_->SetTheme(lvgl_theme);
    }

    if (music_player_ui_ != nullptr) {
        music_player_ui_->SetTheme(lvgl_theme);
    }

    if (perpetual_calendar_ui_ != nullptr) {
        perpetual_calendar_ui_->SetTheme(lvgl_theme);
    }

    Display::SetTheme(lvgl_theme);
    
    DeviceState current_state = Application::GetInstance().GetDeviceState();
    UpdateEmotionByState(current_state);

    if (batch_inval) {
        lv_display_enable_invalidation(disp, true);
    }
    lv_obj_enable_style_refresh(true);
    lv_obj_update_layout(screen);
    lv_obj_invalidate(screen);
}

void LcdDisplay::OnDeviceStateChanged(DeviceState previous_state, DeviceState current_state) {
    (void)previous_state;
    UpdateUiSurfaceForDeviceState(current_state);
    UpdateEmotionByState(current_state);
}

void LcdDisplay::RefreshEmotionForCurrentDeviceState() {
    UpdateEmotionByState(Application::GetInstance().GetDeviceState());
}

void LcdDisplay::UpdateEmotionByState(DeviceState state) {
    if (emoji_image_ == nullptr) {
        return;
    }

    if (ui_surface_ == UiSurface::Home) {
        return;
    }

    DisplayLockGuard lock(this);
    
    if (gif_controller_) {
        gif_controller_->Stop();
        gif_controller_.reset();
    }
    if (chat_message_gif_controller_) {
        chat_message_gif_controller_->Stop();
        chat_message_gif_controller_.reset();
    }
    
    const lv_img_dsc_t* main_gif_dsc = nullptr;

    if (state == kDeviceStateSpeaking) {
        if (emoji_image_ != nullptr) {
            lv_obj_add_flag(emoji_image_, LV_OBJ_FLAG_HIDDEN);
        }
        if (emoji_label_ != nullptr) {
            lv_obj_add_flag(emoji_label_, LV_OBJ_FLAG_HIDDEN);
        }
        if (chat_ui_mode_ == ChatUIMode::Wechat) {
            if (chat_message_image_ != nullptr) {
                lv_obj_add_flag(chat_message_image_, LV_OBJ_FLAG_HIDDEN);
            }
            if (chat_message_label_ != nullptr) {
                lv_obj_add_flag(chat_message_label_, LV_OBJ_FLAG_HIDDEN);
            }
            if (wechat_chat_content_ != nullptr && ui_surface_ == UiSurface::AiSession) {
                lv_obj_remove_flag(wechat_chat_content_, LV_OBJ_FLAG_HIDDEN);
                lv_obj_move_foreground(wechat_chat_content_);
                BringTopAndStatusBarToFront();
            }
        }
        return;
    } else if (state == kDeviceStateActivating) {
        if (Application::GetInstance().ActivationNeedsBindingQr()) {
            lv_image_set_src(emoji_image_, &qrcode);
            lv_obj_remove_flag(emoji_image_, LV_OBJ_FLAG_HIDDEN);
            auto* th = static_cast<LvglTheme*>(current_theme_);
            if (th != nullptr && th->text_font() != nullptr) {
                lv_obj_set_style_text_font(emoji_label_, th->text_font()->font(), 0);
            }
            lv_label_set_long_mode(emoji_label_, LV_LABEL_LONG_WRAP);
            lv_obj_set_width(emoji_label_, LV_HOR_RES - 40);
            lv_obj_set_style_text_align(emoji_label_, LV_TEXT_ALIGN_CENTER, 0);
            const std::string& cap = Application::GetInstance().GetActivationDisplayMessage();
            if (!cap.empty()) {
                lv_label_set_text(emoji_label_, cap.c_str());
                lv_obj_remove_flag(emoji_label_, LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_label_set_text(emoji_label_, "");
                lv_obj_add_flag(emoji_label_, LV_OBJ_FLAG_HIDDEN);
            }
            if (chat_ui_mode_ == ChatUIMode::Wechat && wechat_chat_content_ != nullptr) {
                lv_obj_add_flag(wechat_chat_content_, LV_OBJ_FLAG_HIDDEN);
            }
            return;
        }
        lv_obj_add_flag(emoji_label_, LV_OBJ_FLAG_HIDDEN);
        main_gif_dsc = &idle0;
    } else if (state == kDeviceStateListening && chat_ui_mode_ == ChatUIMode::Wechat &&
               ui_surface_ == UiSurface::AiSession && wechat_chat_content_ != nullptr) {
        if (emoji_image_ != nullptr) {
            lv_obj_add_flag(emoji_image_, LV_OBJ_FLAG_HIDDEN);
        }
        if (emoji_label_ != nullptr) {
            lv_obj_add_flag(emoji_label_, LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_remove_flag(wechat_chat_content_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(wechat_chat_content_);
        BringTopAndStatusBarToFront();
        // main_gif_dsc 保持 nullptr，下面不启动 gif_controller_
    } else if (state == kDeviceStateListening) {
        main_gif_dsc = &idle0;
    } else {
        main_gif_dsc = &idle0;
    }
    
    if (main_gif_dsc != nullptr) {
        gif_controller_ = std::make_unique<LvglGif>(main_gif_dsc);
        
        if (gif_controller_->IsLoaded()) {
            gif_controller_->SetFrameCallback([this]() {
                lv_image_set_src(emoji_image_, gif_controller_->image_dsc());
            });
            
            lv_image_set_src(emoji_image_, gif_controller_->image_dsc());
            gif_controller_->Start();
            
            lv_obj_add_flag(emoji_label_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(emoji_image_, LV_OBJ_FLAG_HIDDEN);
            if (chat_ui_mode_ == ChatUIMode::Wechat && ui_surface_ == UiSurface::AiSession &&
                wechat_chat_content_ != nullptr) {
                lv_obj_add_flag(wechat_chat_content_, LV_OBJ_FLAG_HIDDEN);
            }
            if (emoji_box_ != nullptr) {
                lv_obj_move_foreground(emoji_box_);
            }
            // 表情区置顶后会盖住顶栏，必须把顶栏再次提到最前
            if (ui_surface_ == UiSurface::AiSession) {
                BringTopAndStatusBarToFront();
            }
        } else {
            ESP_LOGE(TAG, "Failed to load GIF for state: %d", state);
            gif_controller_.reset();
        }
    }

    if (chat_ui_mode_ == ChatUIMode::Wechat) {
        // WeChat UI uses its own bubble list; keep the default bottom-bar components hidden.
        if (chat_message_image_ != nullptr) {
            lv_obj_add_flag(chat_message_image_, LV_OBJ_FLAG_HIDDEN);
        }
        if (chat_message_label_ != nullptr) {
            lv_obj_add_flag(chat_message_label_, LV_OBJ_FLAG_HIDDEN);
        }
        if (ui_surface_ == UiSurface::AiSession) {
            BringTopAndStatusBarToFront();
        }
        return;
    }

    if (chat_message_image_ != nullptr) {
        lv_obj_add_flag(chat_message_image_, LV_OBJ_FLAG_HIDDEN);
    }
    if (chat_message_label_ != nullptr) {
        if (state == kDeviceStateListening) {
            lv_obj_add_flag(chat_message_label_, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_remove_flag(chat_message_label_, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

void LcdDisplay::UpdateStatusBarStyleLocked() {
    if (top_bar_ == nullptr) {
        return;
    }

    auto lvgl_theme = static_cast<LvglTheme*>(current_theme_);
    if (top_bar_ != nullptr) {
        lv_obj_set_style_bg_opa(top_bar_, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(top_bar_, lvgl_theme->background_color(), 0);
    }
   
    lv_color_t text_color = lvgl_theme->text_color();
    if (network_label_ != nullptr) {
        lv_obj_set_style_text_color(network_label_, text_color, 0);
    }
    if (status_label_ != nullptr) {
        lv_obj_set_style_text_color(status_label_, text_color, 0);
    }
    if (notification_label_ != nullptr) {
        lv_obj_set_style_text_color(notification_label_, text_color, 0);
    }
    if (mute_label_ != nullptr) {
        lv_obj_set_style_text_color(mute_label_, text_color, 0);
    }
    if (battery_label_ != nullptr) {
        lv_obj_set_style_text_color(battery_label_, text_color, 0);
    }
    if (top_bar_back_label_ != nullptr) {
        auto* th = static_cast<LvglTheme*>(current_theme_);
        const lv_font_t* lf = (th != nullptr && th->large_icon_font() != nullptr &&
                                th->large_icon_font()->font() != nullptr)
            ? th->large_icon_font()->font()
            : (th != nullptr && th->icon_font() != nullptr ? th->icon_font()->font() : nullptr);
        if (lf != nullptr) {
            lv_obj_set_style_text_font(top_bar_back_label_, lf, 0);
        }
        lv_obj_set_style_text_color(top_bar_back_label_, text_color, 0);
    }
    if (lvgl_theme->text_font() != nullptr && lvgl_theme->text_font()->font() != nullptr) {
        const lv_font_t* tf = lvgl_theme->text_font()->font();
        if (status_label_ != nullptr) {
            lv_obj_set_style_text_font(status_label_, tf, 0);
        }
        if (notification_label_ != nullptr) {
            lv_obj_set_style_text_font(notification_label_, tf, 0);
        }
    }
}

void LcdDisplay::UpdateStatusBarStyle() {
    DisplayLockGuard lock(this);
    UpdateStatusBarStyleLocked();
}

void LcdDisplay::UpdateUILayoutLocked() {
    if (emoji_box_ == nullptr) {
        return;
    }
    
    lv_obj_set_style_bg_opa(emoji_box_, LV_OPA_TRANSP, 0);
    lv_obj_set_size(emoji_box_, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_center(emoji_box_);
    if (emoji_image_ != nullptr) {
        lv_obj_set_size(emoji_image_, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    }
    if (chat_ui_mode_ == ChatUIMode::Wechat) {
        if (wechat_chat_content_ != nullptr && ui_surface_ == UiSurface::AiSession) {
            lv_obj_remove_flag(wechat_chat_content_, LV_OBJ_FLAG_HIDDEN);
        }
        if (bottom_bar_ != nullptr) {
            lv_obj_add_flag(bottom_bar_, LV_OBJ_FLAG_HIDDEN);
        }
        if (chat_message_label_ != nullptr) {
            lv_obj_add_flag(chat_message_label_, LV_OBJ_FLAG_HIDDEN);
        }
        if (chat_message_image_ != nullptr) {
            lv_obj_add_flag(chat_message_image_, LV_OBJ_FLAG_HIDDEN);
        }
    } else {
        if (bottom_bar_ != nullptr) {
            if (hide_subtitle_) {
                lv_obj_add_flag(bottom_bar_, LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_remove_flag(bottom_bar_, LV_OBJ_FLAG_HIDDEN);
            }
        }
        if (chat_message_label_ != nullptr) {
            lv_obj_remove_flag(chat_message_label_, LV_OBJ_FLAG_HIDDEN);
        }
    }

    if (chat_ui_mode_ == ChatUIMode::Wechat && wechat_chat_content_ != nullptr && top_bar_ != nullptr) {
        auto* th = static_cast<LvglTheme*>(current_theme_);
        if (th != nullptr) {
            lv_obj_update_layout(top_bar_);
            lv_obj_set_style_pad_top(wechat_chat_content_,
                                     lv_obj_get_height(top_bar_) + th->spacing(8), 0);
        }
    }

    if (chat_ui_mode_ == ChatUIMode::Wechat && wechat_chat_content_ != nullptr &&
        !lv_obj_has_flag(wechat_chat_content_, LV_OBJ_FLAG_HIDDEN)) {
        BringTopAndStatusBarToFront();
    }

    UpdateStatusBarStyleLocked();
}

void LcdDisplay::UpdateUILayout() {
    DisplayLockGuard lock(this);
    UpdateUILayoutLocked();
}

void LcdDisplay::SetHideSubtitle(bool hide) {
    DisplayLockGuard lock(this);
    hide_subtitle_ = hide;
    
    // Immediately update UI visibility based on the setting
    if (chat_ui_mode_ == ChatUIMode::Wechat) {
        if (wechat_chat_content_ != nullptr) {
            if (hide) {
                lv_obj_add_flag(wechat_chat_content_, LV_OBJ_FLAG_HIDDEN);
            } else if (ui_surface_ == UiSurface::AiSession) {
                lv_obj_remove_flag(wechat_chat_content_, LV_OBJ_FLAG_HIDDEN);
                BringTopAndStatusBarToFront();
            }
        }
    } else if (bottom_bar_ != nullptr) {
        if (hide) {
            lv_obj_add_flag(bottom_bar_, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_remove_flag(bottom_bar_, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

void LcdDisplay::InitHomeSurfaceAfterChildUis() {
    // 必须在 LVGL 任务上下文中完成主页展示：lv_async_call 执行时已持有 lvgl_port 锁，
    // 若在此回调路径里再调用 clock_ui_->Show()（内部 DisplayLockGuard），会与当前线程重复加锁死锁。
    lv_async_call(
        [](void* p) {
            auto* self = static_cast<LcdDisplay*>(p);
            if (self != nullptr) {
                self->CompleteInitHomeSurfaceInLvglTask();
            }
        },
        this);
}

void LcdDisplay::CompleteInitHomeSurfaceInLvglTask() {
    ui_surface_ = UiSurface::Home;

    if (container_ != nullptr) {
        lv_obj_add_flag(container_, LV_OBJ_FLAG_HIDDEN);
    }
    if (emoji_box_ != nullptr) {
        lv_obj_add_flag(emoji_box_, LV_OBJ_FLAG_HIDDEN);
    }
    if (bottom_bar_ != nullptr) {
        lv_obj_add_flag(bottom_bar_, LV_OBJ_FLAG_HIDDEN);
    }
    if (top_bar_ != nullptr) {
        lv_obj_add_flag(top_bar_, LV_OBJ_FLAG_HIDDEN);
    }
    if (wechat_chat_content_ != nullptr) {
        lv_obj_add_flag(wechat_chat_content_, LV_OBJ_FLAG_HIDDEN);
    }

    if (clock_ui_ != nullptr) {
        clock_ui_->ShowInLvglContext();
        SyncClockHomeStatusText();
    }

    ESP_LOGI(TAG, "InitHomeSurface complete (LVGL async)");
}

void LcdDisplay::UpdateUiSurfaceForDeviceState(DeviceState state) {
    if (state == kDeviceStateIdle) {
        SetUiSurface(UiSurface::Home);
    } else if (state == kDeviceStateListening || state == kDeviceStateSpeaking) {
        SetUiSurface(UiSurface::AiSession);
    } else if (state == kDeviceStateActivating) {
        // Only leave Home when server requires device binding (ActivationNeedsBindingQr / ShowActivationCode path).
        // Version check and non-binding activation stay on clock home; QR + caption need AiSession (UpdateEmotionByState).
        if (Application::GetInstance().ActivationNeedsBindingQr()) {
            SetUiSurface(UiSurface::AiSession);
        } else {
            SetUiSurface(UiSurface::Home);
        }
    } else if (state == kDeviceStateConnecting) {
        // Opening the audio channel is background work; keep the clock/launcher visible.
        SetUiSurface(UiSurface::Home);
    }
}

void LcdDisplay::SetUiSurface(UiSurface surface) {
    const bool entering_ai = (surface == UiSurface::AiSession && ui_surface_ != UiSurface::AiSession);
    const bool leaving_ai = (surface == UiSurface::Home && ui_surface_ == UiSurface::AiSession);
    if (entering_ai || leaving_ai) {
        DismissAllLauncherOverlays();
    }

    if (surface == UiSurface::AiSession) {
        if (clock_ui_ != nullptr) {
            clock_ui_->Hide();
        }
        if (ui_surface_ != UiSurface::AiSession) {
            chat_ui_mode_saved_for_ai_ = chat_ui_mode_;
            chat_ui_mode_saved_valid_ = true;
            SetChatUIMode(ChatUIMode::Wechat);
        }
    } else {
        if (ui_surface_ == UiSurface::AiSession && chat_ui_mode_saved_valid_) {
            chat_ui_mode_saved_valid_ = false;
            SetChatUIMode(chat_ui_mode_saved_for_ai_);
        }
    }

    ui_surface_ = surface;

    {
        DisplayLockGuard lock(this);
        if (entering_ai || leaving_ai) {
            ClearAiSessionChatHistoryLocked();
        }
        if (ui_surface_ == UiSurface::Home) {
            if (container_ != nullptr) {
                lv_obj_add_flag(container_, LV_OBJ_FLAG_HIDDEN);
            }
            if (emoji_box_ != nullptr) {
                lv_obj_add_flag(emoji_box_, LV_OBJ_FLAG_HIDDEN);
            }
            if (bottom_bar_ != nullptr) {
                lv_obj_add_flag(bottom_bar_, LV_OBJ_FLAG_HIDDEN);
            }
            if (top_bar_ != nullptr) {
                lv_obj_add_flag(top_bar_, LV_OBJ_FLAG_HIDDEN);
            }
            if (wechat_chat_content_ != nullptr) {
                lv_obj_add_flag(wechat_chat_content_, LV_OBJ_FLAG_HIDDEN);
            }
        } else {
            if (container_ != nullptr) {
                lv_obj_remove_flag(container_, LV_OBJ_FLAG_HIDDEN);
            }
            if (emoji_box_ != nullptr) {
                lv_obj_remove_flag(emoji_box_, LV_OBJ_FLAG_HIDDEN);
            }
            if (chat_ui_mode_ == ChatUIMode::Wechat) {
                if (wechat_chat_content_ != nullptr) {
                    lv_obj_remove_flag(wechat_chat_content_, LV_OBJ_FLAG_HIDDEN);
                    lv_obj_move_foreground(wechat_chat_content_);
                }
            } else if (bottom_bar_ != nullptr) {
                lv_obj_remove_flag(bottom_bar_, LV_OBJ_FLAG_HIDDEN);
            }
            if (top_bar_ != nullptr) {
                lv_obj_remove_flag(top_bar_, LV_OBJ_FLAG_HIDDEN);
            }
            BringTopAndStatusBarToFront();
        }
        if (entering_ai || leaving_ai) {
            RefreshScreenAssumeLvglLocked();
        }
    }

    if (surface == UiSurface::Home && clock_ui_ != nullptr) {
        clock_ui_->Show();
        {
            DisplayLockGuard lock(this);
            SyncClockHomeStatusText();
        }
#if defined(CONFIG_USE_MUSIC_PLAYER)
        if (white_noise_ui_ != nullptr && white_noise_ui_->IsVisible() && MusicPlayer::IsWhiteNoiseActive()) {
            white_noise_ui_->RaiseToForeground();
        }
#endif
    }

    if (surface == UiSurface::AiSession) {
        UpdateUILayout();
    }
}

void LcdDisplay::DismissLauncherOverlayPagesExcept(LauncherOverlayKind keep) {
    if (keep != LauncherOverlayKind::kMusicPlayer && music_player_ui_ != nullptr) {
        music_player_ui_->Hide();
    }
    if (keep != LauncherOverlayKind::kSettings && settings_page_ui_ != nullptr) {
        settings_page_ui_->Hide();
    }
    if (keep != LauncherOverlayKind::kScheduleAlarm && schedule_alarm_ui_ != nullptr) {
        schedule_alarm_ui_->Hide();
    }
    if (keep != LauncherOverlayKind::kLightControl && light_control_ui_ != nullptr) {
        light_control_ui_->Hide();
    }
    if (keep != LauncherOverlayKind::kWhiteNoise && white_noise_ui_ != nullptr) {
        white_noise_ui_->Hide();
    }
    if (keep != LauncherOverlayKind::kPerpetualCalendar && perpetual_calendar_ui_ != nullptr) {
        perpetual_calendar_ui_->Hide();
    }
}

void LcdDisplay::DismissAllLauncherOverlays() {
    if (music_player_ui_ != nullptr) {
        music_player_ui_->Hide();
    }
    if (settings_page_ui_ != nullptr) {
        settings_page_ui_->Hide();
    }
    if (schedule_alarm_ui_ != nullptr) {
        schedule_alarm_ui_->Hide();
    }
    if (light_control_ui_ != nullptr) {
        light_control_ui_->Hide();
    }
    if (perpetual_calendar_ui_ != nullptr) {
        perpetual_calendar_ui_->Hide();
    }
#if defined(CONFIG_USE_MUSIC_PLAYER)
    /* 语音下发 play_white_noise 后会 Close 音频通道并回到 Home；勿收起正在播的白噪音页 */
    if (white_noise_ui_ != nullptr && !MusicPlayer::IsWhiteNoiseActive()) {
        white_noise_ui_->Hide();
    }
#else
    if (white_noise_ui_ != nullptr) {
        white_noise_ui_->Hide();
    }
#endif
}

void LcdDisplay::RefreshScreenAssumeLvglLocked() {
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(nullptr);
}

void LcdDisplay::NotifyLauncherAction(int slot) {
    if (slot == -1) {
        Application::GetInstance().EnterAiSession();
        return;
    }

    switch (slot) {
        case 0: {
            auto* lcd = dynamic_cast<LcdDisplay*>(Board::GetInstance().GetDisplay());
            if (lcd != nullptr && lcd->GetScheduleAlarmUI() != nullptr) {
                lcd->GetScheduleAlarmUI()->Show();
            }
            break;
        }
        case 1: {
#if defined(CONFIG_USE_MUSIC_PLAYER)
            auto* lcd = dynamic_cast<LcdDisplay*>(Board::GetInstance().GetDisplay());
            if (lcd != nullptr && lcd->GetMusicPlayerUI() != nullptr) {
                lcd->GetMusicPlayerUI()->Show();
            }
#else
            ESP_LOGI(TAG, "Launcher: BT music (music player disabled)");
#endif
            break;
        }
        case 2: {
            auto* lcd = dynamic_cast<LcdDisplay*>(Board::GetInstance().GetDisplay());
            if (lcd != nullptr && lcd->GetLightControlUI() != nullptr) {
                lcd->GetLightControlUI()->Show();
            }
            break;
        }
        case 3: {
            auto* lcd = dynamic_cast<LcdDisplay*>(Board::GetInstance().GetDisplay());
            if (lcd != nullptr && lcd->GetPerpetualCalendarUI() != nullptr) {
                lcd->GetPerpetualCalendarUI()->Show();
            }
            break;
        }
        case 4: {
            auto* lcd = dynamic_cast<LcdDisplay*>(Board::GetInstance().GetDisplay());
            if (lcd != nullptr && lcd->GetWhiteNoiseUI() != nullptr) {
                lcd->GetWhiteNoiseUI()->Show();
            }
            break;
        }
        case 5: {
            auto* lcd = dynamic_cast<LcdDisplay*>(Board::GetInstance().GetDisplay());
            if (lcd != nullptr && lcd->GetSettingsPageUI() != nullptr) {
                lcd->GetSettingsPageUI()->Show();
            }
            break;
        }
        default:
            break;
    }
}

#if defined(CONFIG_ENABLE_SCHEDULE_REMINDER) && CONFIG_ENABLE_SCHEDULE_REMINDER

void LcdDisplay::ScheduleReminderPopupConfirmCb(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    Application::GetInstance().DismissScheduleReminderPopup();
}

void LcdDisplay::HideScheduleReminderPopupInLvglTask() {
    if (schedule_reminder_popup_ != nullptr && lv_obj_is_valid(schedule_reminder_popup_)) {
        lv_obj_del(schedule_reminder_popup_);
    }
    schedule_reminder_popup_ = nullptr;
    schedule_reminder_message_label_ = nullptr;
}

void LcdDisplay::ShowScheduleReminderPopup(const std::string& message) {
    LvglTheme* theme = static_cast<LvglTheme*>(GetTheme());
    const lv_font_t* text_font =
        theme != nullptr && theme->text_font() != nullptr ? theme->text_font()->font() : LV_FONT_DEFAULT;

    if (schedule_reminder_popup_ != nullptr && lv_obj_is_valid(schedule_reminder_popup_)) {
        if (schedule_reminder_message_label_ != nullptr && lv_obj_is_valid(schedule_reminder_message_label_)) {
            lv_label_set_text(schedule_reminder_message_label_, message.c_str());
        }
        lv_obj_move_foreground(schedule_reminder_popup_);
        return;
    }

    lv_obj_t* scr = lv_screen_active();
    schedule_reminder_popup_ = lv_obj_create(scr);
    lv_obj_set_size(schedule_reminder_popup_, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_style_radius(schedule_reminder_popup_, 0, 0);
    lv_obj_set_style_pad_all(schedule_reminder_popup_, 0, 0);
    lv_obj_set_style_border_width(schedule_reminder_popup_, 0, 0);
    lv_obj_set_style_bg_color(schedule_reminder_popup_, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(schedule_reminder_popup_, LV_OPA_60, 0);
    lv_obj_clear_flag(schedule_reminder_popup_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(schedule_reminder_popup_, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* card = lv_obj_create(schedule_reminder_popup_);
    lv_obj_set_width(card, LV_PCT(86));
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_center(card);
    lv_obj_set_style_bg_color(card, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 20, 0);
    lv_obj_set_style_border_width(card, 0, 0);
    lv_obj_set_style_shadow_width(card, 28, 0);
    lv_obj_set_style_shadow_ofs_y(card, 10, 0);
    lv_obj_set_style_shadow_opa(card, LV_OPA_40, 0);
    lv_obj_set_style_shadow_color(card, lv_color_hex(0x000000), 0);
    lv_obj_set_style_pad_all(card, 24, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(card, 14, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(card, LV_OBJ_FLAG_EVENT_BUBBLE);

    lv_obj_t* img = lv_image_create(card);
    lv_image_set_src(img, &ico0);
    lv_obj_set_size(img, 56, 56);
    lv_obj_clear_flag(img, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* caption_lb = lv_label_create(card);
    lv_label_set_text(caption_lb, "最近提醒");
    lv_obj_set_style_text_font(caption_lb, text_font, 0);
    lv_obj_set_style_text_align(caption_lb, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(caption_lb, lv_color_hex(0x9E9E9E), 0);

    lv_obj_t* title_lb = lv_label_create(card);
    lv_label_set_text(title_lb, "日程提醒");
    lv_obj_set_style_text_font(title_lb, text_font, 0);
    lv_obj_set_style_text_align(title_lb, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(title_lb, lv_color_hex(0xC62828), 0);

    schedule_reminder_message_label_ = lv_label_create(card);
    lv_label_set_text(schedule_reminder_message_label_, message.c_str());
    lv_obj_set_width(schedule_reminder_message_label_, LV_PCT(100));
    lv_label_set_long_mode(schedule_reminder_message_label_, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(schedule_reminder_message_label_, text_font, 0);
    lv_obj_set_style_text_align(schedule_reminder_message_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(schedule_reminder_message_label_, lv_color_hex(0x424242), 0);
    lv_obj_set_style_pad_top(schedule_reminder_message_label_, 4, 0);

    lv_obj_t* ok_btn = lv_btn_create(card);
    lv_obj_set_width(ok_btn, LV_PCT(100));
    lv_obj_set_height(ok_btn, 46);
    lv_obj_set_style_bg_color(ok_btn, lv_color_hex(0xE53935), 0);
    lv_obj_set_style_bg_opa(ok_btn, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(ok_btn, 23, 0);
    lv_obj_set_style_border_width(ok_btn, 0, 0);
    lv_obj_set_style_shadow_width(ok_btn, 0, 0);
    lv_obj_set_style_pad_all(ok_btn, 0, 0);
    lv_obj_set_style_margin_top(ok_btn, 10, 0);
    lv_obj_add_event_cb(ok_btn, ScheduleReminderPopupConfirmCb, LV_EVENT_CLICKED, nullptr);

    lv_obj_t* ok_lbl = lv_label_create(ok_btn);
    lv_label_set_text(ok_lbl, "确定");
    lv_obj_set_style_text_font(ok_lbl, text_font, 0);
    lv_obj_set_style_text_color(ok_lbl, lv_color_white(), 0);
    lv_obj_center(ok_lbl);

    lv_obj_move_foreground(schedule_reminder_popup_);
}

#endif  // CONFIG_ENABLE_SCHEDULE_REMINDER

