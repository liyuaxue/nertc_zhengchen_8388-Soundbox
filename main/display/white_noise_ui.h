#ifndef WHITE_NOISE_UI_H
#define WHITE_NOISE_UI_H

#include "lvgl_display.h"
#include "lvgl_theme.h"

#include <lvgl.h>
#include <array>
#include <ctime>

class WhiteNoiseUI {
public:
    explicit WhiteNoiseUI(LvglDisplay* display);
    ~WhiteNoiseUI();

    void Show();
    /// 已显示时把全屏容器再次提到最前（避免从 AiSession 回 Home 时 clock_ui_->Show 把时钟 pager 盖在白噪音上）。
    void RaiseToForeground();
    void Hide();
    bool IsVisible() const { return is_visible_; }
    void SetTheme(LvglTheme* theme);
    void RequestNavigateBack();
    void SetNoiseCardBackground(int index, const lv_image_dsc_t* img);
    /// 与 MCP 等外部入口同步种类与定时（分钟 1–120）；若界面未显示则只更新内部状态。
    void ApplyExternalSession(const char* key, int minutes);

private:
    void CreateUI();
    void DestroyUI();
    void OnSwipeRightNavigateBack();
    static void BackButtonCallback(lv_event_t* e);
    static void TimeTickCallback(lv_timer_t* t);
    static void NoiseCardCallback(lv_event_t* e);
    static void PlayPauseCallback(lv_event_t* e);
    static void TimerChipCallback(lv_event_t* e);
    static void WhiteNoisePollTimer(lv_timer_t* t);
    void UpdateTitleTime();
    void RefreshSelectionLocked();
    void RefreshTransportLocked();
    void ApplyTimerSelectionLocked();
    void UpdateSessionProgressLabelsLocked();
    void RefreshSessionProgressSliderLocked();

    LvglDisplay* display_ = nullptr;
    LvglTheme* theme_ = nullptr;
    lv_obj_t* screen_ = nullptr;
    lv_obj_t* container_ = nullptr;
    lv_obj_t* status_bar_ = nullptr;
    lv_obj_t* back_btn_ = nullptr;
    lv_obj_t* back_label_ = nullptr;
    lv_obj_t* title_time_label_ = nullptr;
    lv_obj_t* network_label_ = nullptr;
    lv_obj_t* battery_label_ = nullptr;
    lv_obj_t* grid_ = nullptr;
    std::array<lv_obj_t*, 6> noise_cards_{};
    std::array<lv_obj_t*, 6> noise_card_bg_imgs_{};
    std::array<const lv_image_dsc_t*, 6> card_bg_src_{};
    lv_obj_t* play_pause_btn_ = nullptr;
    lv_obj_t* play_pause_lbl_ = nullptr;
    lv_obj_t* timer_chips_[3] = {};
    lv_obj_t* session_progress_slider_ = nullptr;
    lv_obj_t* vol_label_left_ = nullptr;
    lv_obj_t* vol_label_right_ = nullptr;
    lv_timer_t* clock_timer_ = nullptr;
    lv_timer_t* state_poll_timer_ = nullptr;

    int selected_index_ = 0;
    int timer_choice_index_ = 0;
    int timer_minutes_ = 10;
    /// 当前正在播的宫格索引（与 selected 可能一致；-1 表示未播）
    int playing_noise_index_ = -1;
    /// 白噪音本次播放开始时刻（用于左侧已播时长）；未播放为 0
    time_t play_session_start_ = 0;
    bool is_visible_ = false;
};

#endif
