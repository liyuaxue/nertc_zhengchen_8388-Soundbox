#ifndef CLOCK_DESKTOP_UI_H
#define CLOCK_DESKTOP_UI_H

#include "lvgl_display.h"
#include "lvgl_theme.h"
#include "gif/lvgl_gif.h"

#include <lvgl.h>
#include <esp_timer.h>
#include <atomic>
#include <memory>
#include <string>

/**
 * 时钟桌面UI类
 * 独立代码，不混合现有显示代码
 * 功能：
 * 1. 正常显示状态栏
 * 2. 显示日期和时间（翻页式数字时钟）
 * 3. 显示天气信息
 * 4. 显示空气质量
 * 5. 背景支持兼容显示assets资源背景
 */
class ClockDesktopUI {
public:
    ClockDesktopUI(LvglDisplay* display);
    ~ClockDesktopUI();

    // 显示时钟桌面UI
    void Show();
    
    // 通过充电状态自动显示时钟UI（内部使用）
    void ShowByCharging();
    
    /// 仅在与 LVGL 相同的 lvgl_port 互斥环境调用（如 lv_async_call），内部不再调用 DisplayLockGuard。
    void ShowInLvglContext();

    // 隐藏时钟桌面UI
    void Hide();

    bool IsVisible() const { return is_visible_; }

    // 更新UI（时间、日期等）
    void Update();
    
    // 设置主题（用于背景图片）
    void SetTheme(LvglTheme* theme);
    
    // 设置天气信息
    void SetWeather(const std::string& condition, int temp_high, int temp_low);
    
    // 设置天气图标（可选，使用Font Awesome图标字符串）
    void SetWeatherIcon(const char* icon);
    
    // 设置空气质量
    void SetAirQuality(const std::string& quality);
    
    /// 横向主页滑页回到时钟页（scroll 到第一页）
    void GoToClockPage();

    /// 与 LcdDisplay::SetStatus 同步中间状态文案；须在已持有 lvgl_port 锁时调用
    void SetHomeStatusText(const char* text);

    /// 12/24 小时显示偏好（与 NVS `display/clock_24h` 一致）；勿在 LVGL 任务内调用 NVS，仅用本缓存刷新 UI。
    /// 使用 atomic：应用线程写、LVGL 定时器里读，避免偶发错格式（如 24 小时仍显示 12:xx）。
    void SetClock24HourDisplay(bool use_24h) {
        clock_24h_for_display_.store(use_24h, std::memory_order_relaxed);
    }
    bool GetClock24HourDisplay() const {
        return clock_24h_for_display_.load(std::memory_order_relaxed);
    }

private:
    bool CanOpenClockUI() const;
    void BuildClockFaceUi();
    void StartClockUpdateTimer();
    void CreateUI();
    void DestroyUI();
    void UpdateLockedInner();
    void UpdateTime();
    void UpdateDate();
    void UpdateDah11Env();
#if defined(CONFIG_ENABLE_SCHEDULE_REMINDER) && CONFIG_ENABLE_SCHEDULE_REMINDER
    void UpdateScheduleLine();
#endif
    void MaybeTriggerUapisWeatherFetch();
    void DoUapisWeatherHttp();
    static void WeatherUapisApplyLvCb(void* user_data);
    void LayoutWakeHintBubbleToTextLocked();
    static void TimerCallback(void* arg);
    static void DelayShowTimerCallback(void* arg);
    void CheckChargingAndStandbyState();
    
    LvglDisplay* display_;
    LvglTheme* theme_;
    
    // UI对象（pager：时钟页 | 应用宫格页）
    lv_obj_t* screen_ = nullptr;
    lv_obj_t* pager_ = nullptr;
    lv_obj_t* clock_page_ = nullptr;
    lv_obj_t* grid_page_ = nullptr;
    lv_obj_t* idle_hint_row_ = nullptr;
    lv_obj_t* home_pager_hint_btn_ = nullptr;
    lv_obj_t* home_pager_hint_lbl_ = nullptr;
    lv_obj_t* idle_mascot_img_ = nullptr;
    lv_obj_t* wake_hint_bubble_shell_ = nullptr;
    lv_obj_t* wake_bubble_tail_ = nullptr;
    lv_obj_t* wake_hint_bubble_ = nullptr;
    lv_obj_t* wake_hint_label_ = nullptr;
    std::unique_ptr<LvglGif> idle0_gif_;
    lv_obj_t* container_ = nullptr;  // 时钟内容根（位于 clock_page_ 内）
    lv_obj_t* status_bar_ = nullptr;
    lv_obj_t* date_label_ = nullptr;
    lv_obj_t* dah11_env_label_ = nullptr;
    lv_obj_t* hour_tens_label_ = nullptr;
    lv_obj_t* hour_ones_label_ = nullptr;
    lv_obj_t* minute_tens_label_ = nullptr;
    lv_obj_t* minute_ones_label_ = nullptr;
    lv_obj_t* colon_label_ = nullptr;
    /// uapis.cn 天气：时分下方「城市 天气」
    lv_obj_t* weather_uapis_label_ = nullptr;
#if defined(CONFIG_ENABLE_SCHEDULE_REMINDER) && CONFIG_ENABLE_SCHEDULE_REMINDER
    lv_obj_t* schedule_line_label_ = nullptr;
#endif
    lv_obj_t* weather_container_ = nullptr;
    lv_obj_t* weather_icon_label_ = nullptr;
    lv_obj_t* weather_text_label_ = nullptr;
    lv_obj_t* air_quality_label_ = nullptr;
    
    // 状态栏对象（复用现有状态栏）
    lv_obj_t* network_label_ = nullptr;
    lv_obj_t* status_label_ = nullptr;
    lv_obj_t* battery_label_ = nullptr;
    
    // 定时器
    esp_timer_handle_t update_timer_ = nullptr;
    esp_timer_handle_t delay_show_timer_ = nullptr;  // 延迟显示定时器（10秒）
    lv_timer_t* state_check_lv_timer_ = nullptr;      // 使用 LVGL 定时器进行状态检查
    
    // 数据
    std::string weather_condition_;
    int weather_temp_high_ = 0;
    int weather_temp_low_ = 0;
    std::string air_quality_;
    
    bool is_visible_ = false;
    /// 与设置页 `clock_24h` 同步；在构造函数（主线程）读 NVS 初始化，禁止在 UpdateTime（LVGL）里读 NVS
    std::atomic<bool> clock_24h_for_display_{true};
    bool weather_http_in_progress_ = false;
    uint64_t last_weather_attempt_us_ = 0;
    uint64_t last_weather_success_us_ = 0;
    std::string weather_uapis_cached_line_;
    bool is_charging_ = false;  // 当前充电状态
    bool delay_show_timer_started_ = false;  // 延迟显示定时器是否已启动
    bool auto_shown_by_charging_ = false;  // UI是否由充电状态自动显示
};

#endif // CLOCK_DESKTOP_UI_H

