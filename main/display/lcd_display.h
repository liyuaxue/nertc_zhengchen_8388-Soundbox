#ifndef LCD_DISPLAY_H
#define LCD_DISPLAY_H

#include "lvgl_display.h"
#include "gif/lvgl_gif.h"
#include "device_state.h"

#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <font_emoji.h>

#include <memory>
#include <string>

#define PREVIEW_IMAGE_DURATION_MS 5000

// Forward declaration
class ClockDesktopUI;
class SettingsPageUI;
class MusicPlayerUI;
class ScheduleAlarmUI;
class LightControlUI;
class WhiteNoiseUI;
class PerpetualCalendarUI;

/// 全屏启动器/设置类页面互斥时用于保留当前页
enum class LauncherOverlayKind {
    kMusicPlayer,
    kSettings,
    kScheduleAlarm,
    kLightControl,
    kWhiteNoise,
    kPerpetualCalendar,
};

class LcdDisplay : public LvglDisplay {
public:
    enum class ChatUIMode {
        Default = 0,
        Wechat = 1,
    };

    /// 主界面（时钟+宫格）与 AI 会话全屏层
    enum class UiSurface {
        Home = 0,
        AiSession = 1,
    };

protected:
    esp_lcd_panel_io_handle_t panel_io_ = nullptr;
    esp_lcd_panel_handle_t panel_ = nullptr;
    
    lv_draw_buf_t draw_buf_;
    lv_obj_t* top_bar_ = nullptr;
    lv_obj_t* top_bar_back_btn_ = nullptr;
    lv_obj_t* top_bar_back_label_ = nullptr;
    lv_obj_t* container_ = nullptr;
    lv_obj_t* side_bar_ = nullptr;
    lv_obj_t* bottom_bar_ = nullptr;
    lv_obj_t* preview_image_ = nullptr;
    lv_obj_t* emoji_label_ = nullptr;
    lv_obj_t* emoji_image_ = nullptr;
    std::unique_ptr<LvglGif> gif_controller_ = nullptr;
    std::unique_ptr<LvglGif> chat_message_gif_controller_ = nullptr;  
    lv_obj_t* emoji_box_ = nullptr;
    lv_obj_t* chat_message_label_ = nullptr;
    lv_obj_t* chat_message_image_ = nullptr;   
    esp_timer_handle_t preview_timer_ = nullptr;
    std::unique_ptr<LvglImage> preview_image_cached_ = nullptr;
    ClockDesktopUI* clock_ui_ = nullptr;
    SettingsPageUI* settings_page_ui_ = nullptr;
    MusicPlayerUI* music_player_ui_ = nullptr;
    ScheduleAlarmUI* schedule_alarm_ui_ = nullptr;
    LightControlUI* light_control_ui_ = nullptr;
    WhiteNoiseUI* white_noise_ui_ = nullptr;
    PerpetualCalendarUI* perpetual_calendar_ui_ = nullptr;

#if defined(CONFIG_ENABLE_SCHEDULE_REMINDER) && CONFIG_ENABLE_SCHEDULE_REMINDER
    lv_obj_t* schedule_reminder_popup_ = nullptr;
    lv_obj_t* schedule_reminder_message_label_ = nullptr;
    static void ScheduleReminderPopupConfirmCb(lv_event_t* e);
#endif
    
    bool hide_subtitle_ = false;

    // Chat UI mode (runtime switch via MCP)
    ChatUIMode chat_ui_mode_ = ChatUIMode::Default;
    ChatUIMode chat_ui_mode_saved_for_ai_ = ChatUIMode::Default;
    bool chat_ui_mode_saved_valid_ = false;
    lv_obj_t* wechat_chat_content_ = nullptr;  // Scrollable bubble list

    UiSurface ui_surface_ = UiSurface::Home;

    void SetChatMessageWechatLocked(const char* role, const char* content);
    void ClearWechatChatMessagesLocked();
    void ClearAiSessionChatHistoryLocked();
    void PauseCenterEmotionGifsForTextOverlayLocked();
    void UpdateWechatChatBubbleStylesLocked();
    void BringTopAndStatusBarToFront();

    void InitializeLcdThemes();
    void SetupUI();
    void UpdateUILayout();
    void UpdateUILayoutLocked();
    void UpdateStatusBarStyle();
    void UpdateStatusBarStyleLocked();
    void OnDeviceStateChanged(DeviceState previous_state, DeviceState current_state);
    void UpdateEmotionByState(DeviceState state);
    void UpdateUiSurfaceForDeviceState(DeviceState state);
    void CompleteInitHomeSurfaceInLvglTask();
    void SyncClockHomeStatusText();
    virtual bool Lock(int timeout_ms = 0) override;
    virtual void Unlock() override;
    void OnNotificationTimerDismissedLocked() override;

protected:
    // 添加protected构造函数
    LcdDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel, int width, int height);
    
public:
    ~LcdDisplay();
    virtual void SetEmotion(const char* emotion) override;
    virtual void SetChatMessage(const char* role, const char* content) override; 
    virtual void SetPreviewImage(std::unique_ptr<LvglImage> image) override;
    virtual void SetStatus(const char* status) override;
    void ShowNotification(const char* notification, int duration_ms = 3000) override;
    void ShowNotification(const std::string& notification, int duration_ms = 3000) override;

    // Add theme switching function
    virtual void SetTheme(Theme* theme) override;
    
    // Get clock desktop UI
    ClockDesktopUI* GetClockDesktopUI() { return clock_ui_; }

    /// 同步时钟桌面 12/24h 显示（与 NVS 一致）；可在主循环 / Schedule 中调用，勿依赖 LVGL 内读 NVS
    void ApplyClock24HourDisplayPreference(bool use_24h);
    
    // Get settings page UI
    SettingsPageUI* GetSettingsPageUI() { return settings_page_ui_; }
    
    // Get music player UI
    MusicPlayerUI* GetMusicPlayerUI() { return music_player_ui_; }

    ScheduleAlarmUI* GetScheduleAlarmUI() { return schedule_alarm_ui_; }
    LightControlUI* GetLightControlUI() { return light_control_ui_; }
    WhiteNoiseUI* GetWhiteNoiseUI() { return white_noise_ui_; }
    PerpetualCalendarUI* GetPerpetualCalendarUI() { return perpetual_calendar_ui_; }

    /// 隐藏除 @p keep 外的全屏叠加页（音乐 / 设置 / 闹钟 / 灯光 / 白噪音 / 万年历）
    void DismissLauncherOverlayPagesExcept(LauncherOverlayKind keep);
    /// 关闭所有启动器全屏叠加页（进入/离开 AI 会话等）
    void DismissAllLauncherOverlays();
    /** 调用方已持有 DisplayLockGuard（lvgl 锁）时使用，避免残影 */
    void RefreshScreenAssumeLvglLocked();
    
    void SetHideSubtitle(bool hide);

    // Switch between the default single-line chat UI and WeChat bubble UI.
    void SetChatUIMode(ChatUIMode mode);
    ChatUIMode GetChatUIMode() const { return chat_ui_mode_; }

    void SetUiSurface(UiSurface surface);
    UiSurface GetUiSurface() const { return ui_surface_; }

    /// 启动器宫格槽位 0..5；slot == -1 表示时钟页 AI 按钮
    void NotifyLauncherAction(int slot);

    /// 在 clock_ui / settings / music 等创建完成后调用，显示主页时钟层
    void InitHomeSurfaceAfterChildUis();

    /// 按需创建子页面，减轻启动后内部 SRAM 中 LVGL 小块占用
    void EnsureScheduleAlarmUI();
    void EnsureLightControlUI();
    void EnsureWhiteNoiseUI();

    /// OTA 刷新「是否需绑定二维码」后同步表情区（主线程 / LVGL 安全）
    void RefreshEmotionForCurrentDeviceState();

#if defined(CONFIG_ENABLE_SCHEDULE_REMINDER) && CONFIG_ENABLE_SCHEDULE_REMINDER
    /** 全屏日程提醒弹窗（参考设计稿）；须在持有 DisplayLockGuard 时调用 */
    void ShowScheduleReminderPopup(const std::string& message);
    /** 仅在 LVGL 任务 / lv_async_call 内调用，内部不加锁 */
    void HideScheduleReminderPopupInLvglTask();
    bool IsScheduleReminderPopupVisible() const { return schedule_reminder_popup_ != nullptr; }
#endif
};

// SPI LCD显示器
class SpiLcdDisplay : public LcdDisplay {
public:
    SpiLcdDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel,
                  int width, int height, int offset_x, int offset_y,
                  bool mirror_x, bool mirror_y, bool swap_xy);
};

// RGB LCD显示器
class RgbLcdDisplay : public LcdDisplay {
public:
    RgbLcdDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel,
                  int width, int height, int offset_x, int offset_y,
                  bool mirror_x, bool mirror_y, bool swap_xy);
};

// MIPI LCD显示器
class MipiLcdDisplay : public LcdDisplay {
public:
    MipiLcdDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel,
                   int width, int height, int offset_x, int offset_y,
                   bool mirror_x, bool mirror_y, bool swap_xy);
};

#endif // LCD_DISPLAY_H
