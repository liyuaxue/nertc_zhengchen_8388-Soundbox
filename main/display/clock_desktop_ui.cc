#include "clock_desktop_ui.h"
#include "display.h"
#include "display/lvgl_display/lvgl_ui_styles.h"
#include "display/lcd_display.h"
#include "application.h"

static void IdleMascotClickHandler(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    Application::GetInstance().Schedule([]() {
        Application::GetInstance().EnterAiSession();
    });
}
#include "display/settings_page_ui.h"
#include "settings.h"
#include "board.h"
#include "device_state.h"
#include "music_player/music_player.h"
#include "assets/lang_config.h"

#if defined(CONFIG_ENABLE_SCHEDULE_REMINDER) && CONFIG_ENABLE_SCHEDULE_REMINDER
#include "schedule_reminder.h"
#endif

#include <cJSON.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <cstdlib>
#include <ctime>
#include <cstring>
#include <cstdio>
#include <string>
#include <font_awesome.h>
#include <lvgl.h>

#define TAG "ClockDesktopUI"

namespace {
/// 顶栏高度：与下方时钟区 / 宫格区留白一致（状态栏浮在 pager 之上，两页均可见）
constexpr lv_coord_t k_home_status_bar_h = 32;
}  // namespace

// 声明时间字体
LV_FONT_DECLARE(time_font);

// 宫格页 / 时钟页背景（与主页滑页同级）
extern const lv_image_dsc_t blackground;
extern const lv_img_dsc_t idle0;
extern const lv_image_dsc_t ico0;
extern const lv_image_dsc_t ico1;
extern const lv_image_dsc_t ico2;
extern const lv_image_dsc_t ico3;
extern const lv_image_dsc_t ico4;
extern const lv_image_dsc_t ico5;

static void LauncherGridButtonCallback(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    const intptr_t slot = reinterpret_cast<intptr_t>(lv_event_get_user_data(e));
    auto* display = Board::GetInstance().GetDisplay();
    auto* lcd = dynamic_cast<LcdDisplay*>(display);
    if (lcd != nullptr) {
        lcd->NotifyLauncherAction(static_cast<int>(slot));
    }
}

static void HomePagerHintClickHandler(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    lv_obj_t* grid = static_cast<lv_obj_t*>(lv_event_get_user_data(e));
    if (grid == nullptr || !lv_obj_is_valid(grid)) {
        return;
    }
    lv_obj_scroll_to_view(grid, LV_ANIM_ON);
}

// 星期名称（中文）
static const char* weekdays[] = {
    "周日", "周一", "周二", "周三", "周四", "周五", "周六"
};

static constexpr const char* kUapisWeatherUrl = "https://uapis.cn/api/v1/misc/weather";

struct WeatherUapisPost {
    ClockDesktopUI* ui;
    char text[288];
};

static bool NetworkIconSuggestsConnected(const char* icon) {
    if (icon == nullptr || icon[0] == '\0') {
        return false;
    }
    return strcmp(icon, FONT_AWESOME_WIFI_SLASH) != 0 && strcmp(icon, FONT_AWESOME_SIGNAL_OFF) != 0;
}

ClockDesktopUI::ClockDesktopUI(LvglDisplay* display) 
    : display_(display), theme_(nullptr) {
    
    // 创建更新定时器（每秒更新一次）
    esp_timer_create_args_t timer_args = {
        .callback = TimerCallback,
        .arg = this,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "clock_desktop_update",
        .skip_unhandled_events = true,
    };
    ESP_ERROR_CHECK(esp_timer_create(&timer_args, &update_timer_));
    
    // 创建延迟显示定时器（10秒后显示）
    esp_timer_create_args_t delay_timer_args = {
        .callback = DelayShowTimerCallback,
        .arg = this,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "clock_desktop_delay_show",
        .skip_unhandled_events = true,
    };
    ESP_ERROR_CHECK(esp_timer_create(&delay_timer_args, &delay_show_timer_));

    {
        Settings ds("display", false);
        clock_24h_for_display_.store(ds.GetBool("clock_24h", true), std::memory_order_relaxed);
    }

    // lv_timer 必须在 LVGL 上下文中创建；主线程持 DisplayLockGuard 可能与 lvgl 任务互相阻塞
    lv_async_call(
        [](void* p) {
            auto* ui = static_cast<ClockDesktopUI*>(p);
            if (ui == nullptr) {
                return;
            }
            ui->state_check_lv_timer_ = lv_timer_create(
                [](lv_timer_t* timer) {
                    auto* self = static_cast<ClockDesktopUI*>(lv_timer_get_user_data(timer));
                    if (self != nullptr) {
                        self->CheckChargingAndStandbyState();
                    }
                },
                1000,
                ui);
        },
        this);
}

ClockDesktopUI::~ClockDesktopUI() {
    Hide();
    
    if (update_timer_ != nullptr) {
        esp_timer_stop(update_timer_);
        esp_timer_delete(update_timer_);
    }
    
    if (delay_show_timer_ != nullptr) {
        esp_timer_stop(delay_show_timer_);
        esp_timer_delete(delay_show_timer_);
    }
    
    if (display_ != nullptr) {
        DisplayLockGuard lock(display_);
        LvglUiDeleteTimerSafe(state_check_lv_timer_);
    }
}

bool ClockDesktopUI::CanOpenClockUI() const {
    if (is_visible_) {
        return false;
    }
#ifdef CONFIG_USE_MUSIC_PLAYER
    if (MusicPlayer::IsMusicUIActive()) {
        ESP_LOGI(TAG, "Music UI is active, cannot show clock UI");
        return false;
    }
#endif
    auto* lcd_display = dynamic_cast<LcdDisplay*>(display_);
    if (lcd_display != nullptr) {
        auto* settings_ui = lcd_display->GetSettingsPageUI();
        if (settings_ui != nullptr && settings_ui->IsVisible()) {
            ESP_LOGI(TAG, "Settings UI is visible, cannot show clock UI");
            return false;
        }
    }
    return true;
}

void ClockDesktopUI::BuildClockFaceUi() {
    if (theme_ == nullptr) {
        theme_ = static_cast<LvglTheme*>(display_->GetTheme());
    }
    if (theme_ == nullptr) {
        ESP_LOGE(TAG, "Theme is null, cannot create UI");
        return;
    }
    CreateUI();
    is_visible_ = true;
    if (pager_ != nullptr) {
        lv_obj_move_foreground(pager_);
    }
    if (status_bar_ != nullptr) {
        lv_obj_move_foreground(status_bar_);
    }
    UpdateLockedInner();
}

void ClockDesktopUI::StartClockUpdateTimer() {
    ESP_ERROR_CHECK(esp_timer_start_periodic(update_timer_, 1000000));
}

void ClockDesktopUI::Show() {
    if (!CanOpenClockUI()) {
        return;
    }
    {
        DisplayLockGuard lock(display_);
        BuildClockFaceUi();
    }
    if (!is_visible_) {
        return;
    }
    StartClockUpdateTimer();
}

void ClockDesktopUI::ShowInLvglContext() {
    if (!CanOpenClockUI()) {
        return;
    }
    BuildClockFaceUi();
    if (!is_visible_) {
        return;
    }
    StartClockUpdateTimer();
}

void ClockDesktopUI::ShowByCharging() {
    // 标记为通过充电状态自动显示
    auto_shown_by_charging_ = true;
    Show();
}

void ClockDesktopUI::Hide() {
    if (!is_visible_) {
        return;
    }
    
    DisplayLockGuard lock(display_);
    
    // 停止定时器
    if (update_timer_ != nullptr) {
        esp_timer_stop(update_timer_);
    }
    if (idle0_gif_) {
        idle0_gif_->Stop();
        idle0_gif_.reset();
    }
    
    DestroyUI();
    is_visible_ = false;
    // 清除自动显示标记（因为UI已被隐藏）
    auto_shown_by_charging_ = false;
}

void ClockDesktopUI::Update() {
    if (!is_visible_) {
        return;
    }
    
    DisplayLockGuard lock(display_);
    UpdateLockedInner();
}

void ClockDesktopUI::SetHomeStatusText(const char* text) {
    if (!is_visible_ || status_label_ == nullptr) {
        return;
    }
    const char* s = (text != nullptr && text[0] != '\0') ? text : Lang::Strings::STANDBY;
    lv_label_set_text(status_label_, s);
}

void ClockDesktopUI::UpdateLockedInner() {
    if (!is_visible_) {
        return;
    }
    UpdateTime();
    UpdateDate();
    UpdateDah11Env();
#if defined(CONFIG_ENABLE_SCHEDULE_REMINDER) && CONFIG_ENABLE_SCHEDULE_REMINDER
    UpdateScheduleLine();
#endif

    auto& board = Board::GetInstance();

    const char* network_icon = board.GetNetworkStateIcon();
    if (network_label_ != nullptr && network_icon != nullptr) {
        lv_label_set_text(network_label_, network_icon);
    }

    int battery_level;
    bool charging, discharging;
    if (board.GetBatteryLevel(battery_level, charging, discharging)) {
        const char* battery_icon = nullptr;
        if (charging) {
            battery_icon = FONT_AWESOME_BATTERY_BOLT;
        } else {
            const char* levels[] = {
                FONT_AWESOME_BATTERY_EMPTY,
                FONT_AWESOME_BATTERY_QUARTER,
                FONT_AWESOME_BATTERY_HALF,
                FONT_AWESOME_BATTERY_THREE_QUARTERS,
                FONT_AWESOME_BATTERY_FULL,
                FONT_AWESOME_BATTERY_FULL,
            };
            battery_icon = levels[battery_level / 20];
        }
        if (battery_label_ != nullptr && battery_icon != nullptr) {
            lv_label_set_text(battery_label_, battery_icon);
        }
    }

    MaybeTriggerUapisWeatherFetch();
}

void ClockDesktopUI::LayoutWakeHintBubbleToTextLocked() {
    if (wake_hint_label_ == nullptr || theme_ == nullptr || theme_->text_font() == nullptr) {
        return;
    }
    const lv_font_t* font = theme_->text_font()->font();
    const char* txt = lv_label_get_text(wake_hint_label_);
    if (txt == nullptr) {
        txt = "";
    }
    constexpr lv_coord_t k_row_h_margin = 16;
    constexpr lv_coord_t k_gap_avatar_bubble = 4;
    constexpr lv_coord_t k_tail_reserve = 20;
    lv_coord_t av_w = 56;
    if (idle_mascot_img_ != nullptr) {
        lv_obj_update_layout(idle_mascot_img_);
        av_w = lv_obj_get_width(idle_mascot_img_);
        if (av_w < 1 && idle0_gif_ && idle0_gif_->IsLoaded()) {
            av_w = static_cast<lv_coord_t>(idle0_gif_->width());
        }
        if (av_w < 1) {
            av_w = 56;
        }
    }
    lv_coord_t max_line_w = LV_HOR_RES - k_row_h_margin - av_w - k_gap_avatar_bubble - k_tail_reserve;
    if (max_line_w < 48) {
        max_line_w = 48;
    }
    lv_point_t sz{};
    lv_text_get_size(&sz, txt, font, 0, 0, max_line_w, LV_TEXT_FLAG_NONE);
    lv_obj_set_width(wake_hint_label_, sz.x);
    lv_obj_set_height(wake_hint_label_, sz.y);
    lv_label_set_long_mode(wake_hint_label_, LV_LABEL_LONG_CLIP);
    if (idle_hint_row_ != nullptr) {
        lv_obj_update_layout(idle_hint_row_);
    }
}

void ClockDesktopUI::SetTheme(LvglTheme* theme) {
    theme_ = theme;
    
    if (!is_visible_ || theme_ == nullptr) {
        return;
    }
    
    DisplayLockGuard lock(display_);

    lvgl_ui_styles_apply_theme(theme_);
    
    lv_color_t text_color = theme_->text_color();
    
    if (pager_ != nullptr) {
        if (theme_->background_image() != nullptr) {
            lv_obj_set_style_bg_image_src(pager_, theme_->background_image()->image_dsc(), 0);
        } else {
            lv_obj_set_style_bg_image_src(pager_, &blackground, 0);
        }
        lv_obj_set_style_bg_opa(pager_, LV_OPA_COVER, 0);
    }
    if (clock_page_ != nullptr) {
        lv_obj_set_style_bg_image_src(clock_page_, nullptr, 0);
        lv_obj_set_style_bg_opa(clock_page_, LV_OPA_TRANSP, 0);
    }
    if (container_ != nullptr) {
        lv_obj_set_style_bg_image_src(container_, nullptr, 0);
        lv_obj_set_style_bg_opa(container_, LV_OPA_TRANSP, 0);
    }
    if (grid_page_ != nullptr) {
        lv_obj_set_style_bg_image_src(grid_page_, nullptr, 0);
        lv_obj_set_style_bg_opa(grid_page_, LV_OPA_TRANSP, 0);
    }
    const lv_color_t assistant_bubble = theme_->assistant_bubble_color();
    const lv_color_t bubble_border = theme_->border_color();
    if (wake_hint_bubble_ != nullptr) {
        lv_obj_set_style_bg_color(wake_hint_bubble_, assistant_bubble, 0);
        lv_obj_set_style_bg_opa(wake_hint_bubble_, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(wake_hint_bubble_, 1, 0);
        lv_obj_set_style_border_color(wake_hint_bubble_, bubble_border, 0);
    }
    if (wake_bubble_tail_ != nullptr) {
        lv_obj_set_style_bg_color(wake_bubble_tail_, assistant_bubble, 0);
    }
    if (wake_hint_label_ != nullptr) {
        lv_obj_set_style_text_color(wake_hint_label_, text_color, 0);
    }
    
    if (status_bar_ != nullptr) {
        lv_obj_set_style_bg_opa(status_bar_, LV_OPA_TRANSP, 0);
        lv_obj_set_style_text_color(status_bar_, text_color, 0);
    }
    if (status_label_ != nullptr && theme_->text_font() != nullptr) {
        lv_obj_set_style_text_font(status_label_, theme_->text_font()->font(), 0);
        lv_obj_set_style_text_color(status_label_, text_color, 0);
    }

    // 更新文字颜色
    if (date_label_ != nullptr) {
        lv_obj_set_style_text_color(date_label_, text_color, 0);
    }
    if (dah11_env_label_ != nullptr) {
        lv_obj_set_style_text_color(dah11_env_label_, text_color, 0);
    }
    if (weather_uapis_label_ != nullptr) {
        lv_obj_set_style_text_color(weather_uapis_label_, text_color, 0);
        if (theme_->text_font() != nullptr) {
            lv_obj_set_style_text_font(weather_uapis_label_, theme_->text_font()->font(), 0);
        }
    }
#if defined(CONFIG_ENABLE_SCHEDULE_REMINDER) && CONFIG_ENABLE_SCHEDULE_REMINDER
    if (schedule_line_label_ != nullptr) {
        lv_obj_set_style_text_color(schedule_line_label_, text_color, 0);
        if (theme_->text_font() != nullptr) {
            lv_obj_set_style_text_font(schedule_line_label_, theme_->text_font()->font(), 0);
        }
    }
#endif
    
    // 时间数字与冒号：白色，时分外框透明
    if (hour_tens_label_ != nullptr) {
        lv_obj_set_style_text_color(hour_tens_label_, lv_color_hex(0xFFFFFF), 0);
    }
    if (hour_ones_label_ != nullptr) {
        lv_obj_set_style_text_color(hour_ones_label_, lv_color_hex(0xFFFFFF), 0);
    }
    if (minute_tens_label_ != nullptr) {
        lv_obj_set_style_text_color(minute_tens_label_, lv_color_hex(0xFFFFFF), 0);
    }
    if (minute_ones_label_ != nullptr) {
        lv_obj_set_style_text_color(minute_ones_label_, lv_color_hex(0xFFFFFF), 0);
    }
    
    if (colon_label_ != nullptr) {
        lv_obj_set_style_text_color(colon_label_, lv_color_hex(0xFFFFFF), 0);
    }
    
    // 天气和空气质量文字颜色
    if (weather_text_label_ != nullptr) {
        lv_obj_set_style_text_color(weather_text_label_, text_color, 0);
    }
    if (air_quality_label_ != nullptr) {
        // 空气质量标签保持独立颜色（绿色）
        lv_obj_set_style_text_color(air_quality_label_, lv_color_hex(0x00FF00), 0);
        lv_obj_set_style_bg_color(air_quality_label_, lv_color_hex(0x00FF00), 0);
        lv_obj_set_style_bg_opa(air_quality_label_, LV_OPA_30, 0);
    }
    
    // 天气图标颜色
    if (weather_icon_label_ != nullptr) {
        lv_obj_set_style_text_color(weather_icon_label_, text_color, 0);
    }
    
    LvglUiApplyNetworkBatteryFonts(network_label_, battery_label_, theme_, text_color);
    
    // 时分外框保持透明背景
    if (hour_tens_label_ != nullptr) {
        lv_obj_t* hour_container = lv_obj_get_parent(hour_tens_label_);
        if (hour_container != nullptr) {
            lv_obj_set_style_bg_opa(hour_container, LV_OPA_TRANSP, 0);
        }
    }
    if (minute_tens_label_ != nullptr) {
        lv_obj_t* minute_container = lv_obj_get_parent(minute_tens_label_);
        if (minute_container != nullptr) {
            lv_obj_set_style_bg_opa(minute_container, LV_OPA_TRANSP, 0);
        }
    }

    if (home_pager_hint_btn_ != nullptr) {
        const bool dark_bg = (theme_->name() == "dark");
        if (dark_bg) {
            lv_obj_set_style_bg_color(home_pager_hint_btn_, lv_color_hex(0xFFFFFF), 0);
            lv_obj_set_style_bg_opa(home_pager_hint_btn_, LV_OPA_30, LV_STATE_DEFAULT);
            lv_obj_set_style_bg_opa(home_pager_hint_btn_, LV_OPA_50, LV_STATE_PRESSED);
            lv_obj_set_style_border_width(home_pager_hint_btn_, 1, 0);
            lv_obj_set_style_border_color(home_pager_hint_btn_, lv_color_hex(0xFFFFFF), 0);
            lv_obj_set_style_border_opa(home_pager_hint_btn_, LV_OPA_40, 0);
        } else {
            lv_obj_set_style_bg_color(home_pager_hint_btn_, lv_color_hex(0x000000), 0);
            lv_obj_set_style_bg_opa(home_pager_hint_btn_, LV_OPA_20, LV_STATE_DEFAULT);
            lv_obj_set_style_bg_opa(home_pager_hint_btn_, LV_OPA_40, LV_STATE_PRESSED);
            lv_obj_set_style_border_width(home_pager_hint_btn_, 1, 0);
            lv_obj_set_style_border_color(home_pager_hint_btn_, lv_color_hex(0x000000), 0);
            lv_obj_set_style_border_opa(home_pager_hint_btn_, LV_OPA_30, 0);
        }
        if (home_pager_hint_lbl_ != nullptr) {
            const lv_font_t* tf =
                (theme_->text_font() != nullptr) ? theme_->text_font()->font() : nullptr;
            const lv_font_t* hint_icon_font =
                (tf != nullptr && tf->line_height >= 40 && theme_->large_icon_font() != nullptr)
                    ? theme_->large_icon_font()->font()
                    : (theme_->icon_font() != nullptr ? theme_->icon_font()->font() : nullptr);
            if (hint_icon_font != nullptr) {
                lv_obj_set_style_text_font(home_pager_hint_lbl_, hint_icon_font, 0);
            }
            lv_label_set_text(home_pager_hint_lbl_, FONT_AWESOME_ANGLE_LEFT);
            lv_obj_set_style_text_color(home_pager_hint_lbl_,
                                        dark_bg ? lv_color_hex(0xFFFFFF) : lv_color_hex(0x2A2A2C), 0);
            lv_obj_set_style_text_opa(home_pager_hint_lbl_, dark_bg ? LV_OPA_COVER : LV_OPA_70, 0);
            lv_obj_update_layout(home_pager_hint_lbl_);
            lv_obj_set_style_transform_pivot_x(home_pager_hint_lbl_, lv_obj_get_width(home_pager_hint_lbl_) / 2, 0);
            lv_obj_set_style_transform_pivot_y(home_pager_hint_lbl_, lv_obj_get_height(home_pager_hint_lbl_) / 2, 0);
            lv_obj_set_style_transform_rotation(home_pager_hint_lbl_, 1800, 0);
        }
    }
}

void ClockDesktopUI::SetWeather(const std::string& condition, int temp_high, int temp_low) {
    weather_condition_ = condition;
    weather_temp_high_ = temp_high;
    weather_temp_low_ = temp_low;
    
    if (!is_visible_) {
        return;
    }
    
    DisplayLockGuard lock(display_);
    
    if (weather_text_label_ != nullptr) {
        char text[64];
        snprintf(text, sizeof(text), "%s %d℃/%d℃", condition.c_str(), temp_high, temp_low);
        lv_label_set_text(weather_text_label_, text);
    }
}

void ClockDesktopUI::SetWeatherIcon(const char* icon) {
    if (!is_visible_ || weather_icon_label_ == nullptr) {
        return;
    }
    
    DisplayLockGuard lock(display_);
    lv_label_set_text(weather_icon_label_, icon != nullptr ? icon : "");
}

void ClockDesktopUI::SetAirQuality(const std::string& quality) {
    air_quality_ = quality;
    
    if (!is_visible_) {
        return;
    }
    
    DisplayLockGuard lock(display_);
    
    if (air_quality_label_ != nullptr) {
        lv_label_set_text(air_quality_label_, quality.c_str());
    }
}

void ClockDesktopUI::CreateUI() {
    if (theme_ == nullptr) {
        theme_ = static_cast<LvglTheme*>(display_->GetTheme());
    }
    
    if (theme_ == nullptr) {
        ESP_LOGE(TAG, "Theme is null, cannot create UI");
        return;
    }

    lvgl_ui_styles_apply_theme(theme_);
    
    auto text_font = theme_->text_font()->font();
    auto icon_font = theme_->icon_font()->font();
    auto large_icon_font = theme_->large_icon_font()->font();
    const lv_font_t* pager_hint_icon_font =
        (text_font != nullptr && text_font->line_height >= 40) ? large_icon_font : icon_font;
    
    // 获取当前屏幕
    screen_ = lv_screen_active();

    pager_ = lv_obj_create(screen_);
    lv_obj_set_size(pager_, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_pos(pager_, 0, 0);
    lv_obj_set_style_radius(pager_, 0, 0);
    lv_obj_set_style_pad_all(pager_, 0, 0);
    lv_obj_set_style_border_width(pager_, 0, 0);
    // 整屏背景只画在 pager 上，避免时钟/宫格两页各铺一张图导致滑动时双重刷新与闪烁
    lv_obj_set_style_bg_opa(pager_, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_image_src(pager_, &blackground, 0);
    lv_obj_set_scroll_dir(pager_, LV_DIR_HOR);
    lv_obj_set_scroll_snap_x(pager_, LV_SCROLL_SNAP_START);
    lv_obj_set_scrollbar_mode(pager_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_flex_flow(pager_, LV_FLEX_FLOW_ROW);
    lv_obj_add_flag(pager_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_anim_duration(pager_, 180, 0);

    clock_page_ = lv_obj_create(pager_);
    lv_obj_set_size(clock_page_, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_style_radius(clock_page_, 0, 0);
    lv_obj_set_style_pad_all(clock_page_, 0, 0);
    lv_obj_set_style_border_width(clock_page_, 0, 0);
    lv_obj_set_style_bg_opa(clock_page_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_image_src(clock_page_, nullptr, 0);
    lv_obj_clear_flag(clock_page_, LV_OBJ_FLAG_SCROLLABLE);

    grid_page_ = lv_obj_create(pager_);
    lv_obj_set_size(grid_page_, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_style_radius(grid_page_, 0, 0);
    lv_obj_set_style_pad_all(grid_page_, 0, 0);
    lv_obj_set_style_border_width(grid_page_, 0, 0);
    lv_obj_set_style_bg_opa(grid_page_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_image_src(grid_page_, nullptr, 0);
    lv_obj_clear_flag(grid_page_, LV_OBJ_FLAG_SCROLLABLE);

    lv_coord_t grid_pad = 8;
    const lv_coord_t grid_area_h = LV_VER_RES - 2 * grid_pad - k_home_status_bar_h;

    lv_obj_t* grid_wrap = lv_obj_create(grid_page_);
    lv_obj_set_size(grid_wrap, LV_HOR_RES - 2 * grid_pad, grid_area_h);
    lv_obj_align(grid_wrap, LV_ALIGN_TOP_MID, 0, grid_pad + k_home_status_bar_h);
    lv_obj_set_style_radius(grid_wrap, 0, 0);
    lv_obj_set_style_pad_all(grid_wrap, 0, 0);
    lv_obj_set_style_border_width(grid_wrap, 0, 0);
    lv_obj_set_style_bg_opa(grid_wrap, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(grid_wrap, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(grid_wrap, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(grid_wrap, 16, 0);
    lv_obj_clear_flag(grid_wrap, LV_OBJ_FLAG_SCROLLABLE);

    const lv_coord_t row_gap = 16;
    const lv_coord_t col_gap = 14;
    const lv_coord_t cell_w = (LV_HOR_RES - 2 * grid_pad - 2 * col_gap) / 3;
    const lv_coord_t min_cell_h = 56;
    lv_coord_t cell_h = (grid_area_h - row_gap) / 2;
    if (cell_h < min_cell_h) {
        cell_h = min_cell_h;
    }

    // 与参考图一致的 3×2 文案；图标资源见 emo_gif/ico0..ico5
    static const char* k_launcher_labels[] = {
        "闹钟日程", "音乐", "灯光",
        "万年历", "白噪音", "设置",
    };
    static const lv_image_dsc_t* k_launcher_icons[] = {
        &ico0, &ico1, &ico2,
        &ico3, &ico4, &ico5,
    };

    const lv_coord_t caption_h = text_font->line_height + 6;
    lv_coord_t icon_side = cell_w - 12;
    {
        const lv_coord_t max_icon_by_h = cell_h - caption_h - 10;
        if (max_icon_by_h < icon_side) {
            icon_side = max_icon_by_h;
        }
        if (icon_side < 40) {
            icon_side = 40;
        }
    }

    for (int row = 0; row < 2; ++row) {
        lv_obj_t* row_box = lv_obj_create(grid_wrap);
        lv_obj_set_size(row_box, LV_HOR_RES - 2 * grid_pad, cell_h);
        lv_obj_set_style_radius(row_box, 0, 0);
        lv_obj_set_style_pad_all(row_box, 0, 0);
        lv_obj_set_style_border_width(row_box, 0, 0);
        lv_obj_set_style_bg_opa(row_box, LV_OPA_TRANSP, 0);
        lv_obj_set_flex_flow(row_box, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row_box, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(row_box, col_gap, 0);
        lv_obj_clear_flag(row_box, LV_OBJ_FLAG_SCROLLABLE);
        for (int col = 0; col < 3; ++col) {
            const int i = row * 3 + col;
            lv_obj_t* btn = lv_btn_create(row_box);
            lv_obj_set_size(btn, cell_w, cell_h);
            lv_obj_set_style_bg_opa(btn, LV_OPA_TRANSP, 0);
            lv_obj_set_style_border_width(btn, 0, 0);
            lv_obj_set_style_shadow_width(btn, 0, 0);
            lv_obj_set_style_pad_all(btn, 0, 0);
            lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_COLUMN);
            lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            lv_obj_set_style_pad_row(btn, 6, 0);

            lv_obj_t* tile = lv_obj_create(btn);
            lv_obj_set_size(tile, icon_side, icon_side);
            lv_obj_set_style_radius(tile, 20, 0);
            lv_obj_set_style_bg_opa(tile, LV_OPA_TRANSP, 0);
            lv_obj_set_style_border_width(tile, 0, 0);
            lv_obj_set_style_clip_corner(tile, true, 0);
            lv_obj_clear_flag(tile, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_remove_flag(tile, LV_OBJ_FLAG_CLICKABLE);

            lv_obj_t* icon_img = lv_image_create(tile);
            lv_obj_set_size(icon_img, icon_side, icon_side);
            lv_image_set_src(icon_img, k_launcher_icons[i]);
            lv_obj_center(icon_img);
            lv_obj_remove_flag(icon_img, LV_OBJ_FLAG_CLICKABLE);

            lv_obj_t* lb = lv_label_create(btn);
            lv_label_set_text(lb, k_launcher_labels[i]);
            lv_obj_set_style_text_font(lb, text_font, 0);
            lv_obj_set_style_text_color(lb, lv_color_hex(0xFFFFFF), 0);
            lv_obj_set_style_text_align(lb, LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_set_width(lb, cell_w);
            lv_label_set_long_mode(lb, LV_LABEL_LONG_CLIP);
            lv_obj_remove_flag(lb, LV_OBJ_FLAG_CLICKABLE);

            lv_obj_add_event_cb(btn, LauncherGridButtonCallback, LV_EVENT_CLICKED,
                                reinterpret_cast<void*>(static_cast<intptr_t>(i)));
            lvgl_ui_styles_bind_grid_button(btn);
        }
    }

    lv_obj_update_layout(pager_);

    // 顶栏浮在 pager 之上，时钟页与 3×2 宫格页共用（网络 / 设备状态 / 电量）
    status_bar_ = lv_obj_create(screen_);
    lv_obj_set_size(status_bar_, LV_HOR_RES, k_home_status_bar_h);
    lv_obj_align(status_bar_, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_radius(status_bar_, 0, 0);
    lv_obj_set_style_bg_opa(status_bar_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(status_bar_, 0, 0);
    lv_obj_set_style_text_color(status_bar_, theme_->text_color(), 0);
    lv_obj_set_flex_flow(status_bar_, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_all(status_bar_, 0, 0);
    lv_obj_set_style_pad_column(status_bar_, 0, 0);
    lv_obj_set_style_pad_top(status_bar_, 4, 0);
    lv_obj_set_style_pad_bottom(status_bar_, 4, 0);
    lv_obj_set_style_pad_left(status_bar_, 8, 0);
    lv_obj_set_style_pad_right(status_bar_, 8, 0);
    lv_obj_set_flex_align(status_bar_, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(status_bar_, LV_OBJ_FLAG_SCROLLABLE);

    network_label_ = lv_label_create(status_bar_);
    lv_label_set_text(network_label_, "");
    lv_obj_set_style_text_font(network_label_,
                               (text_font->line_height >= 40) ? large_icon_font : icon_font, 0);
    lv_obj_set_style_text_color(network_label_, theme_->text_color(), 0);

    status_label_ = lv_label_create(status_bar_);
    lv_obj_set_flex_grow(status_label_, 1);
    lv_obj_set_style_text_align(status_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(status_label_, theme_->text_color(), 0);
    lv_obj_set_style_text_font(status_label_, text_font, 0);
    lv_label_set_text(status_label_, Lang::Strings::STANDBY);

    battery_label_ = lv_label_create(status_bar_);
    lv_label_set_text(battery_label_, "");
    lv_obj_set_style_text_font(battery_label_,
                               (text_font->line_height >= 40) ? large_icon_font : icon_font, 0);
    lv_obj_set_style_text_color(battery_label_, theme_->text_color(), 0);

    // 创建主容器（时钟页内容）
    container_ = lv_obj_create(clock_page_);
    lv_obj_set_size(container_, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_style_radius(container_, 0, 0);
    lv_obj_set_style_pad_all(container_, 0, 0);
    lv_obj_set_style_border_width(container_, 0, 0);
    lv_obj_set_style_bg_opa(container_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_image_src(container_, nullptr, 0);
    // 禁用滚动
    lv_obj_clear_flag(container_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(container_, LV_DIR_NONE);

    // 创建内容区域（顶栏已移出 container，整体下移）
    lv_obj_t* content = lv_obj_create(container_);
    lv_obj_set_size(content, LV_HOR_RES, LV_VER_RES - k_home_status_bar_h);
    lv_obj_set_y(content, k_home_status_bar_h);
    lv_obj_set_style_radius(content, 0, 0);
    lv_obj_set_style_pad_all(content, 0, 0);
    lv_obj_set_style_border_width(content, 0, 0);
    lv_obj_set_style_bg_opa(content, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(content, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(content, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
    lv_obj_clear_flag(content, LV_OBJ_FLAG_SCROLLABLE);
    
    // 计算布局位置（日期行与下方大块时钟、天气之间用固定间距，见 k_clock_stack_gap_px）
    constexpr lv_coord_t k_clock_stack_gap_px = 0;
    int content_height = LV_VER_RES - k_home_status_bar_h;
    int remaining_height = content_height - 86 - 30;
    // 整体略上移：在原先 /4 基础上减少顶边距（不同分辨率成比例留底）
    int date_margin_top = remaining_height / 4 - 28;
    if (date_margin_top < 0) {
        date_margin_top = 0;
    }

    // 「日期+星期」与温湿度同一行；行宽为内容宽度，由 content 列的 cross-axis 居中（与原先整行居中日期一致）
    lv_obj_t* date_row = lv_obj_create(content);
    lv_obj_set_width(date_row, LV_SIZE_CONTENT);
    lv_obj_set_height(date_row, LV_SIZE_CONTENT);
    lv_obj_set_style_margin_top(date_row, date_margin_top, 0);
    lv_obj_set_style_margin_bottom(date_row, k_clock_stack_gap_px, 0);
    lv_obj_set_style_bg_opa(date_row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(date_row, 0, 0);
    lv_obj_set_style_pad_all(date_row, 0, 0);
    lv_obj_set_style_pad_column(date_row, 10, 0);
    lv_obj_set_flex_flow(date_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(date_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(date_row, LV_OBJ_FLAG_SCROLLABLE);

    date_label_ = lv_label_create(date_row);
    lv_obj_set_style_text_font(date_label_, text_font, 0);
    lv_obj_set_style_text_color(date_label_, theme_->text_color(), 0);
    lv_obj_set_style_text_align(date_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(date_label_, "12/10 周三");

    dah11_env_label_ = lv_label_create(date_row);
    lv_obj_set_style_text_font(dah11_env_label_, text_font, 0);
    lv_obj_set_style_text_color(dah11_env_label_, theme_->text_color(), 0);
    lv_obj_set_style_text_align(dah11_env_label_, LV_TEXT_ALIGN_LEFT, 0);
    lv_label_set_text(dah11_env_label_, "--");
    
    // 时钟容器（高度勿大于内部时分框：原先固定 100px 而 digit 区只有 86px，行 flex 垂直居中会在上下各留出空白，
    // 透明背景仍会占位，视觉上像「日期/天气离时分很远」。改为紧贴内容高度）
    lv_obj_t* clock_container = lv_obj_create(content);
    lv_obj_set_width(clock_container, 270);
    lv_obj_set_height(clock_container, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(clock_container, 0, 0);
    lv_obj_set_style_pad_all(clock_container, 0, 0);
    lv_obj_set_style_border_width(clock_container, 0, 0);
    lv_obj_set_style_bg_opa(clock_container, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(clock_container, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(clock_container, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(clock_container, 10, 0);
    lv_obj_set_style_margin_top(clock_container, 0, 0);
    lv_obj_set_style_margin_bottom(clock_container, k_clock_stack_gap_px, 0);
    
    // 小时容器
    lv_obj_t* hour_container = lv_obj_create(clock_container);
    lv_obj_set_size(hour_container, 105, 86);
    lv_obj_set_style_radius(hour_container, 18, 0); 
    lv_obj_set_style_bg_opa(hour_container, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(hour_container, 0, 0);
    lv_obj_set_style_border_width(hour_container, 0, 0);
    lv_obj_set_style_clip_corner(hour_container, true, 0);
    lv_obj_set_flex_flow(hour_container, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(hour_container, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    
    // 小时十位
    hour_tens_label_ = lv_label_create(hour_container);
    lv_obj_set_style_text_font(hour_tens_label_, &time_font, 0);
    lv_obj_set_style_text_color(hour_tens_label_, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(hour_tens_label_, LV_OPA_TRANSP, 0);
    lv_label_set_text(hour_tens_label_, "1");
    
    // 小时个位
    hour_ones_label_ = lv_label_create(hour_container);
    lv_obj_set_style_text_font(hour_ones_label_, &time_font, 0);
    lv_obj_set_style_text_color(hour_ones_label_, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(hour_ones_label_, LV_OPA_TRANSP, 0);
    lv_label_set_text(hour_ones_label_, "2");
    
   
    colon_label_ = lv_label_create(clock_container);
    lv_obj_set_style_text_font(colon_label_, &time_font, 0);
    lv_obj_set_style_text_color(colon_label_, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(colon_label_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_text_align(colon_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(colon_label_, ":");
    
    // 分钟容器
    lv_obj_t* minute_container = lv_obj_create(clock_container);
    lv_obj_set_size(minute_container, 105, 86);
    lv_obj_set_style_radius(minute_container, 18, 0);
    lv_obj_set_style_bg_opa(minute_container, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(minute_container, 0, 0);
    lv_obj_set_style_border_width(minute_container, 0, 0);
    lv_obj_set_style_clip_corner(minute_container, true, 0);
    lv_obj_set_flex_flow(minute_container, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(minute_container, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    
    // 分钟十位
    minute_tens_label_ = lv_label_create(minute_container);
    lv_obj_set_style_text_font(minute_tens_label_, &time_font, 0);
    lv_obj_set_style_text_color(minute_tens_label_, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(minute_tens_label_, LV_OPA_TRANSP, 0);
    lv_label_set_text(minute_tens_label_, "3");
    
    // 分钟个位
    minute_ones_label_ = lv_label_create(minute_container);
    lv_obj_set_style_text_font(minute_ones_label_, &time_font, 0);
    lv_obj_set_style_text_color(minute_ones_label_, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(minute_ones_label_, LV_OPA_TRANSP, 0);
    lv_label_set_text(minute_ones_label_, "4");

    weather_uapis_label_ = lv_label_create(content);
    lv_obj_set_style_text_font(weather_uapis_label_, text_font, 0);
    lv_obj_set_style_text_color(weather_uapis_label_, theme_->text_color(), 0);
    lv_obj_set_style_text_align(weather_uapis_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(weather_uapis_label_, LV_PCT(92));
    lv_obj_set_style_margin_top(weather_uapis_label_, 0, 0);
    lv_obj_set_style_margin_bottom(weather_uapis_label_, 0, 0);
    lv_label_set_long_mode(weather_uapis_label_, LV_LABEL_LONG_SCROLL_CIRCULAR);
    if (!weather_uapis_cached_line_.empty()) {
        lv_label_set_text(weather_uapis_label_, weather_uapis_cached_line_.c_str());
    } else {
        lv_label_set_text(weather_uapis_label_, "");
    }

#if defined(CONFIG_ENABLE_SCHEDULE_REMINDER) && CONFIG_ENABLE_SCHEDULE_REMINDER
    schedule_line_label_ = lv_label_create(content);
    lv_obj_set_style_text_font(schedule_line_label_, text_font, 0);
    lv_obj_set_style_text_color(schedule_line_label_, theme_->text_color(), 0);
    lv_obj_set_style_text_align(schedule_line_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(schedule_line_label_, LV_PCT(100));
    lv_obj_set_style_margin_top(schedule_line_label_, 2, 0);
    lv_obj_set_style_margin_bottom(schedule_line_label_, 2, 0);
    lv_label_set_long_mode(schedule_line_label_, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_label_set_text(schedule_line_label_, "");
#endif

    // 左下角：idle0 原尺寸完整显示（无额外容器）+ 微信式气泡（左侧三角尾 + 浅灰圆角框）；气泡宽度紧贴文案并靠近头像
    idle_hint_row_ = lv_obj_create(clock_page_);
    lv_obj_align(idle_hint_row_, LV_ALIGN_BOTTOM_LEFT, 8, -8);
    lv_obj_set_width(idle_hint_row_, LV_SIZE_CONTENT);
    lv_obj_set_height(idle_hint_row_, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(idle_hint_row_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(idle_hint_row_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(idle_hint_row_, 4, 0);
    lv_obj_set_style_bg_opa(idle_hint_row_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(idle_hint_row_, 0, 0);
    lv_obj_set_style_pad_all(idle_hint_row_, 0, 0);
    lv_obj_clear_flag(idle_hint_row_, LV_OBJ_FLAG_SCROLLABLE);

    idle_mascot_img_ = lv_image_create(idle_hint_row_);
    lv_obj_add_flag(idle_mascot_img_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(idle_mascot_img_, IdleMascotClickHandler, LV_EVENT_CLICKED, nullptr);
    idle0_gif_ = std::make_unique<LvglGif>(&idle0);
    if (idle0_gif_->IsLoaded()) {
        idle0_gif_->SetFrameCallback([this]() {
            if (idle_mascot_img_ != nullptr && idle0_gif_) {
                lv_image_set_src(idle_mascot_img_, idle0_gif_->image_dsc());
            }
        });
        lv_image_set_src(idle_mascot_img_, idle0_gif_->image_dsc());
        lv_image_set_scale(idle_mascot_img_, 256);
        idle0_gif_->Start();
    }

    wake_hint_bubble_shell_ = lv_obj_create(idle_hint_row_);
    lv_obj_set_width(wake_hint_bubble_shell_, LV_SIZE_CONTENT);
    lv_obj_set_height(wake_hint_bubble_shell_, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(wake_hint_bubble_shell_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(wake_hint_bubble_shell_, 0, 0);
    lv_obj_set_style_pad_all(wake_hint_bubble_shell_, 0, 0);
    lv_obj_set_flex_flow(wake_hint_bubble_shell_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(wake_hint_bubble_shell_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(wake_hint_bubble_shell_, LV_OBJ_FLAG_SCROLLABLE);

    const lv_color_t assistant_bubble = theme_->assistant_bubble_color();
    const lv_color_t bubble_border = theme_->border_color();

    wake_bubble_tail_ = lv_obj_create(wake_hint_bubble_shell_);
    lv_obj_set_size(wake_bubble_tail_, 10, 10);
    lv_obj_set_style_radius(wake_bubble_tail_, 2, 0);
    lv_obj_set_style_bg_color(wake_bubble_tail_, assistant_bubble, 0);
    lv_obj_set_style_bg_opa(wake_bubble_tail_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(wake_bubble_tail_, 0, 0);
    lv_obj_set_style_margin_right(wake_bubble_tail_, -6, 0);
    lv_obj_set_style_transform_pivot_x(wake_bubble_tail_, 5, 0);
    lv_obj_set_style_transform_pivot_y(wake_bubble_tail_, 5, 0);
    lv_obj_set_style_transform_rotation(wake_bubble_tail_, 450, 0);
    lv_obj_remove_flag(wake_bubble_tail_, LV_OBJ_FLAG_CLICKABLE);

    wake_hint_bubble_ = lv_obj_create(wake_hint_bubble_shell_);
    lv_obj_set_width(wake_hint_bubble_, LV_SIZE_CONTENT);
    lv_obj_set_height(wake_hint_bubble_, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(wake_hint_bubble_, 8, 0);
    lv_obj_set_style_bg_color(wake_hint_bubble_, assistant_bubble, 0);
    lv_obj_set_style_bg_opa(wake_hint_bubble_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(wake_hint_bubble_, 1, 0);
    lv_obj_set_style_border_color(wake_hint_bubble_, bubble_border, 0);
    lv_obj_set_style_pad_ver(wake_hint_bubble_, 8, 0);
    lv_obj_set_style_pad_hor(wake_hint_bubble_, 10, 0);
    lv_obj_clear_flag(wake_hint_bubble_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(wake_hint_bubble_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(wake_hint_bubble_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    wake_hint_label_ = lv_label_create(wake_hint_bubble_);
    lv_obj_set_style_text_font(wake_hint_label_, text_font, 0);
    lv_obj_set_style_text_color(wake_hint_label_, theme_->text_color(), 0);
    lv_obj_set_style_text_align(wake_hint_label_, LV_TEXT_ALIGN_LEFT, 0);
    lv_label_set_text(wake_hint_label_, "试着「你好小麦」唤醒我");
    LayoutWakeHintBubbleToTextLocked();

    constexpr lv_coord_t k_home_pager_hint_right_inset = 36;
    home_pager_hint_btn_ = lv_obj_create(clock_page_);
    lv_obj_add_flag(home_pager_hint_btn_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(home_pager_hint_btn_, 52, 52);
    lv_obj_align(home_pager_hint_btn_, LV_ALIGN_RIGHT_MID, -k_home_pager_hint_right_inset, 0);
    lv_obj_set_style_radius(home_pager_hint_btn_, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_all(home_pager_hint_btn_, 0, 0);
    lv_obj_set_style_shadow_width(home_pager_hint_btn_, 0, 0);
    lv_obj_clear_flag(home_pager_hint_btn_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(home_pager_hint_btn_, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(home_pager_hint_btn_, LV_OPA_30, LV_STATE_DEFAULT);
    lv_obj_set_style_bg_opa(home_pager_hint_btn_, LV_OPA_50, LV_STATE_PRESSED);
    lv_obj_set_style_border_width(home_pager_hint_btn_, 1, 0);
    lv_obj_set_style_border_color(home_pager_hint_btn_, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(home_pager_hint_btn_, LV_OPA_40, 0);

    home_pager_hint_lbl_ = lv_label_create(home_pager_hint_btn_);
    lv_label_set_text(home_pager_hint_lbl_, FONT_AWESOME_ANGLE_LEFT);
    lv_obj_set_style_text_font(home_pager_hint_lbl_, pager_hint_icon_font, 0);
    lv_obj_set_style_text_color(home_pager_hint_lbl_, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_opa(home_pager_hint_lbl_, LV_OPA_COVER, 0);
    lv_obj_set_style_text_align(home_pager_hint_lbl_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(home_pager_hint_lbl_);
    lv_obj_update_layout(home_pager_hint_lbl_);
    lv_obj_set_style_transform_pivot_x(home_pager_hint_lbl_, lv_obj_get_width(home_pager_hint_lbl_) / 2, 0);
    lv_obj_set_style_transform_pivot_y(home_pager_hint_lbl_, lv_obj_get_height(home_pager_hint_lbl_) / 2, 0);
    lv_obj_set_style_transform_rotation(home_pager_hint_lbl_, 1800, 0);

    lv_obj_add_event_cb(home_pager_hint_btn_, HomePagerHintClickHandler, LV_EVENT_CLICKED, grid_page_);
    lv_obj_move_foreground(home_pager_hint_btn_);

    /* // 获取时钟容器宽度，用于对齐其他容器
    int clock_container_width = 270; 

     // 天气和空气质量容器 - 与时钟容器宽度对齐
     lv_obj_t* info_container = lv_obj_create(content);
     lv_obj_set_size(info_container, clock_container_width, 30);  
     lv_obj_set_x(info_container, (LV_HOR_RES - clock_container_width) / 2); 
     lv_obj_set_y(info_container, content_height - 40);
     lv_obj_set_style_radius(info_container, 0, 0);
     lv_obj_set_style_pad_all(info_container, 0, 0);
     lv_obj_set_style_border_width(info_container, 0, 0);
     lv_obj_set_style_bg_opa(info_container, LV_OPA_TRANSP, 0);
     lv_obj_set_flex_flow(info_container, LV_FLEX_FLOW_ROW);
     lv_obj_set_flex_align(info_container, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
     lv_obj_set_style_pad_column(info_container, 10, 0);  
     
     // 天气容器
     weather_container_ = lv_obj_create(info_container);
     int air_quality_width = 80;
     int spacing = 10;
     int weather_container_width = clock_container_width - air_quality_width - spacing;
     
     lv_obj_set_width(weather_container_, weather_container_width);
     lv_obj_set_height(weather_container_, 30);
     lv_obj_set_style_radius(weather_container_, 0, 0);
     lv_obj_set_style_pad_all(weather_container_, 0, 0);
     lv_obj_set_style_border_width(weather_container_, 0, 0);
     lv_obj_set_style_bg_opa(weather_container_, LV_OPA_TRANSP, 0);
     lv_obj_set_flex_flow(weather_container_, LV_FLEX_FLOW_ROW);
     lv_obj_set_flex_align(weather_container_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
     lv_obj_set_style_pad_column(weather_container_, 8, 0);
     
     // 天气图标
     weather_icon_label_ = lv_label_create(weather_container_);
     lv_obj_set_style_text_font(weather_icon_label_, icon_font, 0);
     lv_obj_set_style_text_color(weather_icon_label_, theme_->text_color(), 0);
     lv_label_set_text(weather_icon_label_, "☀️");
     
     // 天气文本 - 启用滚动
     weather_text_label_ = lv_label_create(weather_container_);
     lv_obj_set_flex_grow(weather_text_label_, 1);
     lv_obj_set_style_text_font(weather_text_label_, text_font, 0);
     lv_obj_set_style_text_color(weather_text_label_, theme_->text_color(), 0);
     lv_obj_set_style_text_align(weather_text_label_, LV_TEXT_ALIGN_LEFT, 0);
     lv_label_set_text(weather_text_label_, "晴 25/19℃");
     lv_label_set_long_mode(weather_text_label_, LV_LABEL_LONG_SCROLL_CIRCULAR);  
     
     // 空气质量标签
     air_quality_label_ = lv_label_create(info_container);
     lv_obj_set_width(air_quality_label_, air_quality_width); 
     lv_obj_set_height(air_quality_label_, 30);
     lv_obj_set_style_text_font(air_quality_label_, text_font, 0);
     lv_obj_set_style_text_color(air_quality_label_, lv_color_hex(0x00FF00), 0);
     lv_obj_set_style_bg_color(air_quality_label_, lv_color_hex(0x00FF00), 0);
     lv_obj_set_style_bg_opa(air_quality_label_, LV_OPA_30, 0);
     lv_obj_set_style_pad_hor(air_quality_label_, 8, 0);
     lv_obj_set_style_pad_ver(air_quality_label_, 4, 0);
     lv_obj_set_style_radius(air_quality_label_, 15, 0);
     lv_obj_set_style_text_align(air_quality_label_, LV_TEXT_ALIGN_CENTER, 0);
     lv_label_set_text(air_quality_label_, "空气优"); */
}

void ClockDesktopUI::DestroyUI() {
    if (screen_ == nullptr) {
        return;
    }

    idle_mascot_img_ = nullptr;
    wake_hint_bubble_shell_ = nullptr;
    wake_bubble_tail_ = nullptr;
    wake_hint_bubble_ = nullptr;
    wake_hint_label_ = nullptr;
    idle_hint_row_ = nullptr;
    home_pager_hint_lbl_ = nullptr;
    if (idle0_gif_) {
        idle0_gif_->Stop();
        idle0_gif_.reset();
    }

    if (status_bar_ != nullptr) {
        lv_obj_del(status_bar_);
        status_bar_ = nullptr;
    }
    network_label_ = nullptr;
    status_label_ = nullptr;
    battery_label_ = nullptr;

    if (pager_ != nullptr) {
        lv_obj_del(pager_);
        pager_ = nullptr;
        clock_page_ = nullptr;
        grid_page_ = nullptr;
        container_ = nullptr;
        home_pager_hint_btn_ = nullptr;
        home_pager_hint_lbl_ = nullptr;
    }
    date_label_ = nullptr;
    dah11_env_label_ = nullptr;
    hour_tens_label_ = nullptr;
    hour_ones_label_ = nullptr;
    minute_tens_label_ = nullptr;
    minute_ones_label_ = nullptr;
    colon_label_ = nullptr;
    weather_uapis_label_ = nullptr;
#if defined(CONFIG_ENABLE_SCHEDULE_REMINDER) && CONFIG_ENABLE_SCHEDULE_REMINDER
    schedule_line_label_ = nullptr;
#endif
    weather_container_ = nullptr;
    weather_icon_label_ = nullptr;
    weather_text_label_ = nullptr;
    air_quality_label_ = nullptr;
}

void ClockDesktopUI::UpdateTime() {
    if (hour_tens_label_ == nullptr || hour_ones_label_ == nullptr ||
        minute_tens_label_ == nullptr || minute_ones_label_ == nullptr) {
        return;
    }
    
    time_t now = time(NULL);
    struct tm tm_buf {};
    if (localtime_r(&now, &tm_buf) == nullptr) {
        return;
    }

    if (tm_buf.tm_year < 2025 - 1900) {
        return; // 时间未设置
    }

    const bool use_24h = clock_24h_for_display_.load(std::memory_order_relaxed);
    int hour = tm_buf.tm_hour;
    if (!use_24h) {
        hour = hour % 12;
        if (hour == 0) {
            hour = 12;
        }
    }
    char hour_tens = '0' + (hour / 10);
    char hour_ones = '0' + (hour % 10);
    char hour_tens_str[2] = {hour_tens, '\0'};
    char hour_ones_str[2] = {hour_ones, '\0'};
    lv_label_set_text(hour_tens_label_, hour_tens_str);
    lv_label_set_text(hour_ones_label_, hour_ones_str);
    
    // 更新分钟（翻页式，每个数字独立显示）
    int minute = tm_buf.tm_min;
    char minute_tens = '0' + (minute / 10);
    char minute_ones = '0' + (minute % 10);
    char minute_tens_str[2] = {minute_tens, '\0'};
    char minute_ones_str[2] = {minute_ones, '\0'};
    lv_label_set_text(minute_tens_label_, minute_tens_str);
    lv_label_set_text(minute_ones_label_, minute_ones_str);
}

void ClockDesktopUI::UpdateDah11Env() {
    if (dah11_env_label_ == nullptr) {
        return;
    }
    float t = 0.0f;
    float h = 0.0f;
    if (Board::GetInstance().GetIndoorTemperatureHumidity(t, h)) {
        char buf[40];
        snprintf(buf, sizeof(buf), "%.0f°C %.0f%%", static_cast<double>(t), static_cast<double>(h));
        lv_label_set_text(dah11_env_label_, buf);
    } else {
        lv_label_set_text(dah11_env_label_, "--");
    }
}

void ClockDesktopUI::UpdateDate() {
    if (date_label_ == nullptr) {
        return;
    }
    
    time_t now = time(NULL);
    struct tm tm_buf {};
    if (localtime_r(&now, &tm_buf) == nullptr) {
        return;
    }

    if (tm_buf.tm_year < 2025 - 1900) {
        return; // 时间未设置
    }

    char date_str[32];
    snprintf(date_str, sizeof(date_str), "%02d/%02d %s",
             tm_buf.tm_mon + 1, tm_buf.tm_mday, weekdays[tm_buf.tm_wday]);
    lv_label_set_text(date_label_, date_str);
}

#if defined(CONFIG_ENABLE_SCHEDULE_REMINDER) && CONFIG_ENABLE_SCHEDULE_REMINDER

void ClockDesktopUI::UpdateScheduleLine() {
    if (schedule_line_label_ == nullptr) {
        return;
    }

    time_t now = time(nullptr);
    if (now < 1609459200) {
        lv_label_set_text(schedule_line_label_, "");
        return;
    }

    ScheduleItem* next = ScheduleReminder::GetInstance().GetNextSchedule();
    if (next == nullptr) {
        lv_label_set_text(schedule_line_label_, "");
        return;
    }

    struct tm stm;
    localtime_r(&next->trigger_time, &stm);
    struct tm ntm;
    localtime_r(&now, &ntm);

    const bool same_day =
        (stm.tm_year == ntm.tm_year && stm.tm_mon == ntm.tm_mon && stm.tm_mday == ntm.tm_mday);

    char when[48];
    if (same_day) {
        snprintf(when, sizeof(when), "今天 %02d:%02d", stm.tm_hour, stm.tm_min);
    } else {
        snprintf(when, sizeof(when), "%02d/%02d %02d:%02d",
                 stm.tm_mon + 1, stm.tm_mday, stm.tm_hour, stm.tm_min);
    }

    const char* title = next->title.empty() ? "提醒" : next->title.c_str();
    char line[128];
    snprintf(line, sizeof(line), "最近提醒：%s  %s", when, title);
    lv_label_set_text(schedule_line_label_, line);
}

#endif

void ClockDesktopUI::WeatherUapisApplyLvCb(void* user_data) {
    auto* post = static_cast<WeatherUapisPost*>(user_data);
    if (post != nullptr) {
        if (post->ui != nullptr && post->ui->weather_uapis_label_ != nullptr) {
            lv_label_set_text(post->ui->weather_uapis_label_, post->text);
        }
        std::free(post);
    }
}

void ClockDesktopUI::MaybeTriggerUapisWeatherFetch() {
    if (!is_visible_ || weather_uapis_label_ == nullptr) {
        return;
    }
    if (weather_http_in_progress_) {
        return;
    }
    if (Application::GetInstance().GetDeviceState() != kDeviceStateIdle) {
        return;
    }
    const char* net_icon = Board::GetInstance().GetNetworkStateIcon();
    if (!NetworkIconSuggestsConnected(net_icon)) {
        return;
    }
    const uint64_t now = esp_timer_get_time();
    if (!Application::GetInstance().IsBackgroundWeatherFetchAllowed()) {
        return;
    }
    constexpr uint64_t kMinRetryUs = 5ULL * 60ULL * 1000000ULL;
    constexpr uint64_t kRefreshOkUs = 45ULL * 60ULL * 1000000ULL;
    if (last_weather_success_us_ != 0ULL && (now - last_weather_success_us_) < kRefreshOkUs) {
        return;
    }
    if (last_weather_attempt_us_ != 0ULL && (now - last_weather_attempt_us_) < kMinRetryUs) {
        return;
    }
    last_weather_attempt_us_ = now;
    weather_http_in_progress_ = true;
    ESP_LOGI(TAG, "uapis weather: GET %s (scheduled on main loop)", kUapisWeatherUrl);
    Application::GetInstance().Schedule([this]() { DoUapisWeatherHttp(); });
}

void ClockDesktopUI::DoUapisWeatherHttp() {
    struct InFlightClear {
        ClockDesktopUI* self;
        ~InFlightClear() {
            if (self != nullptr) {
                self->weather_http_in_progress_ = false;
            }
        }
    } guard{this};

    auto* network = Board::GetInstance().GetNetwork();
    if (network == nullptr) {
        ESP_LOGW(TAG, "uapis weather: GetNetwork() is null");
        return;
    }
    auto http = network->CreateHttp(0);
    if (http == nullptr || !http->Open("GET", kUapisWeatherUrl)) {
        ESP_LOGW(TAG, "uapis weather: HTTP open failed (CreateHttp or Open)");
        return;
    }
    const int code = http->GetStatusCode();
    if (code != 200) {
        ESP_LOGW(TAG, "uapis weather: HTTP status %d", code);
        http->Close();
        return;
    }
    const std::string body = http->ReadAll();
    http->Close();

    cJSON* root = cJSON_Parse(body.c_str());
    if (root == nullptr) {
        ESP_LOGW(TAG, "uapis weather: JSON parse failed, body len=%u first=%.120s",
                 static_cast<unsigned>(body.size()),
                 body.c_str());
        return;
    }
    const cJSON* jw = cJSON_GetObjectItemCaseSensitive(root, "weather");
    const char* weather = (cJSON_IsString(jw) && jw->valuestring != nullptr) ? jw->valuestring : nullptr;
    if (weather == nullptr || weather[0] == '\0') {
        ESP_LOGW(TAG, "uapis weather: missing or empty \"weather\" in response");
        cJSON_Delete(root);
        return;
    }
    const cJSON* jc = cJSON_GetObjectItemCaseSensitive(root, "city");
    const cJSON* jd = cJSON_GetObjectItemCaseSensitive(root, "district");
    const cJSON* jwdir = cJSON_GetObjectItemCaseSensitive(root, "wind_direction");
    const cJSON* jwpwr = cJSON_GetObjectItemCaseSensitive(root, "wind_power");
    const char* city = (cJSON_IsString(jc) && jc->valuestring != nullptr) ? jc->valuestring : nullptr;
    const char* district = (cJSON_IsString(jd) && jd->valuestring != nullptr) ? jd->valuestring : nullptr;
    const char* wind_dir = (cJSON_IsString(jwdir) && jwdir->valuestring != nullptr) ? jwdir->valuestring : nullptr;
    const char* wind_pwr = (cJSON_IsString(jwpwr) && jwpwr->valuestring != nullptr) ? jwpwr->valuestring : nullptr;
    // 必须先拷贝字符串再 cJSON_Delete：否则 valuestring 随树释放，后续为悬空指针（日志/界面乱码）
    std::string weather_str(weather);
    std::string city_s = (city != nullptr && city[0] != '\0') ? city : "";
    std::string district_s = (district != nullptr && district[0] != '\0') ? district : "";
    std::string wind_dir_s = (wind_dir != nullptr && wind_dir[0] != '\0') ? wind_dir : "";
    std::string wind_pwr_s = (wind_pwr != nullptr && wind_pwr[0] != '\0') ? wind_pwr : "";
    cJSON_Delete(root);

    std::string place = city_s + district_s;

    std::string wind;
    if (!wind_dir_s.empty() && !wind_pwr_s.empty()) {
        wind = wind_dir_s + wind_pwr_s;
    } else if (!wind_dir_s.empty()) {
        wind = std::move(wind_dir_s);
    } else {
        wind = std::move(wind_pwr_s);
    }

    // 例：深圳市宝安区   多云 西北风1级（不显示省份）
    std::string line;
    if (!place.empty()) {
        line = place + "   " + weather_str;
    } else {
        line = weather_str;
    }
    if (!wind.empty()) {
        line += " ";
        line += wind;
    }

    weather_uapis_cached_line_ = line;
    last_weather_success_us_ = esp_timer_get_time();
    ESP_LOGI(TAG, "uapis weather: ok \"%s\"", line.c_str());

    auto* post = static_cast<WeatherUapisPost*>(malloc(sizeof(WeatherUapisPost)));
    if (post == nullptr) {
        ESP_LOGW(TAG, "uapis weather: malloc WeatherUapisPost failed");
        return;
    }
    post->ui = this;
    snprintf(post->text, sizeof(post->text), "%s", line.c_str());
    lv_async_call(&ClockDesktopUI::WeatherUapisApplyLvCb, post);
}

void ClockDesktopUI::TimerCallback(void* arg) {
    auto* ui = static_cast<ClockDesktopUI*>(arg);
    if (ui == nullptr) {
        return;
    }
    // 让 LVGL 相关操作在 LVGL 线程执行，避免占用 esp_timer 任务栈导致溢出
    lv_async_call([](void* data) {
        auto* ui = static_cast<ClockDesktopUI*>(data);
        if (ui != nullptr) {
            // LVGL 任务内可能已持有 lvgl_port 锁，勿再套 DisplayLockGuard
            ui->UpdateLockedInner();
        }
    }, ui);
}

void ClockDesktopUI::DelayShowTimerCallback(void* arg) {
    auto* ui = static_cast<ClockDesktopUI*>(arg);
    if (ui == nullptr) {
        return;
    }
    lv_async_call([](void* data) {
        auto* ui = static_cast<ClockDesktopUI*>(data);
        if (ui != nullptr) {
            ui->delay_show_timer_started_ = false;
            ui->ShowByCharging();
        }
    }, ui);
}

void ClockDesktopUI::CheckChargingAndStandbyState() {
    if (display_ == nullptr) {
        return;
    }
    // 检查设置UI是否正在显示，如果是则禁止显示时钟UI
    auto* lcd_display = dynamic_cast<LcdDisplay*>(display_);
    if (lcd_display != nullptr) {
        auto* settings_ui = lcd_display->GetSettingsPageUI();
        if (settings_ui != nullptr && settings_ui->IsVisible()) {
            // 如果设置UI正在显示，停止延迟显示定时器
            if (delay_show_timer_ != nullptr && delay_show_timer_started_) {
                esp_timer_stop(delay_show_timer_);
                delay_show_timer_started_ = false;
            }
            // 如果时钟UI正在显示且是由充电状态自动显示的，则隐藏
            if (is_visible_ && auto_shown_by_charging_) {
                Hide();
            }
            return;  // 禁止显示时钟UI
        }
    }

#ifdef CONFIG_USE_MUSIC_PLAYER
    // 如果音乐 UI 正在激活，同样不允许自动显示时钟 UI
    if (MusicPlayer::IsMusicUIActive()) {
        if (delay_show_timer_ != nullptr && delay_show_timer_started_) {
            esp_timer_stop(delay_show_timer_);
            delay_show_timer_started_ = false;
        }
        if (is_visible_ && auto_shown_by_charging_) {
            Hide();
        }
        return;
    }
#endif
    
    auto& board = Board::GetInstance();
    auto& app = Application::GetInstance();
    
    // 获取充电状态
    int battery_level;
    bool charging, discharging;
    bool has_battery = board.GetBatteryLevel(battery_level, charging, discharging);
    
    // 获取设备状态
    DeviceState device_state = app.GetDeviceState();
    bool is_standby = (device_state == kDeviceStateIdle);
    
    // 更新充电状态
    bool was_charging = is_charging_;
    is_charging_ = has_battery && charging;
    
    // 如果非待命状态，只隐藏由充电状态自动显示的UI，不影响其他方式显示的UI（如睡眠模式）
    if (!is_standby) {
        if (is_visible_ && auto_shown_by_charging_) {
            Hide();
        }
        // 停止延迟显示定时器
        if (delay_show_timer_ != nullptr && delay_show_timer_started_) {
            esp_timer_stop(delay_show_timer_);
            delay_show_timer_started_ = false;
        }
        return;
    }
    
    // 如果是待命状态
    if (is_standby) {
        // 如果正在充电
        if (is_charging_) {
            // 如果充电状态刚变化（从非充电变为充电），启动10秒延迟定时器
            if (!was_charging && !delay_show_timer_started_) {
                if (delay_show_timer_ != nullptr) {
                    ESP_ERROR_CHECK(esp_timer_start_once(delay_show_timer_, 10000000)); // 10秒
                    delay_show_timer_started_ = true;
                    ESP_LOGI(TAG, "Charging detected, will show clock UI in 10 seconds");
                }
            }
            // 如果已经在充电且定时器未启动，启动定时器
            else if (!delay_show_timer_started_ && !is_visible_) {
                if (delay_show_timer_ != nullptr) {
                    ESP_ERROR_CHECK(esp_timer_start_once(delay_show_timer_, 10000000)); // 10秒
                    delay_show_timer_started_ = true;
                    ESP_LOGI(TAG, "Charging detected, will show clock UI in 10 seconds");
                }
            }
        } else {
            // 如果停止充电，只隐藏由充电状态自动显示的UI，不影响其他方式显示的UI
            if (is_visible_ && auto_shown_by_charging_) {
                Hide();
                auto_shown_by_charging_ = false;
            }
            // 停止延迟显示定时器
            if (delay_show_timer_ != nullptr && delay_show_timer_started_) {
                esp_timer_stop(delay_show_timer_);
                delay_show_timer_started_ = false;
            }
        }
    }
}

void ClockDesktopUI::GoToClockPage() {
    if (!is_visible_ || pager_ == nullptr || clock_page_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(display_);
    // 从设置/音乐返回等：立即对齐，避免再跑一段滚动动画造成「慢、闪」
    lv_obj_scroll_to_view(clock_page_, LV_ANIM_OFF);
}

