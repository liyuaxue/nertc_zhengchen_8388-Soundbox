#ifndef LIGHT_CONTROL_UI_H
#define LIGHT_CONTROL_UI_H

#include "lvgl_display.h"
#include "lvgl_theme.h"

#include <lvgl.h>
#include <cstdint>

class LightControlUI {
public:
    explicit LightControlUI(LvglDisplay* display);
    ~LightControlUI();

    void Show();
    void Hide();
    bool IsVisible() const { return is_visible_; }
    void SetTheme(LvglTheme* theme);
    void RequestNavigateBack();

private:
    void OnSwipeRightNavigateBack();
    static void BackButtonCallback(lv_event_t* e);
    static void TimeTickCallback(lv_timer_t* t);
    static void BrightnessSliderCallback(lv_event_t* e);
    static void PresetBtnClicked(lv_event_t* e);
    static void ColorWheelInteract(lv_event_t* e);
    static void MusicRgbModeCycleCallback(lv_event_t* e);
    void ApplyPresetLocked(int preset_index);
    void ClearPresetHighlightLocked();
    void ApplyHueToLedLocked();
    void SyncWidgetsFromHardwareLocked();
    void UpdateTitleTime();
    void UpdateBrightnessPercentLabelLocked();
    void UpdateKnobFromHueLocked();
    void SyncHueFromRgbLocked(uint8_t r, uint8_t g, uint8_t b);
    void UpdateMusicRgbModeLabelLocked();
    /// 切换：关灯 → 静态(当前色环) → 各动态模式 → … → 再关灯。
    void AdvanceRgbLightCycleLocked();
    bool IsWhiteNoiseRgbRestrictionActive() const;
    void ApplySleepAidSolidLocked();
    void ApplySleepAidBreatheLocked();
    void DestroyUI();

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
    lv_obj_t* wheel_wrap_ = nullptr;
    lv_obj_t* color_canvas_ = nullptr;
    lv_obj_t* knob_ = nullptr;
    lv_obj_t* brightness_slider_ = nullptr;
    lv_obj_t* brightness_pct_label_ = nullptr;
    lv_obj_t* music_rgb_mode_panel_ = nullptr;
    lv_obj_t* music_rgb_cycle_btn_ = nullptr;
    lv_obj_t* music_rgb_mode_label_ = nullptr;
    lv_obj_t* brightness_capsule_ = nullptr;
    lv_obj_t* preset_panel_ = nullptr;
    lv_obj_t* preset_btns_[4] = {};
    lv_timer_t* clock_timer_ = nullptr;

    /// Canvas pixel buffer (PSRAM when available); freed in DestroyUI.
    lv_color_t* wheel_buf_ = nullptr;

    int selected_preset_ = -1;
    uint16_t hue_ = 30;
    bool is_visible_ = false;
};

#endif
