#ifndef PERPETUAL_CALENDAR_UI_H
#define PERPETUAL_CALENDAR_UI_H

#include "lvgl_display.h"
#include "lvgl_theme.h"

#include <lvgl.h>

#include <atomic>
#include <cstdint>
#include <string>

class PerpetualCalendarUI {
public:
    explicit PerpetualCalendarUI(LvglDisplay* display);
    ~PerpetualCalendarUI();

    void Show();
    void Hide();
    bool IsVisible() const { return is_visible_; }
    void SetTheme(LvglTheme* theme);
    void RequestNavigateBack();


    lv_obj_t* FortuneCardImageSlotColor() const { return fortune_img_slot_color_; }
    lv_obj_t* FortuneCardImageSlotNum() const { return fortune_img_slot_num_; }
    lv_obj_t* FortuneCardImageSlotMatch() const { return fortune_img_slot_match_; }

    struct HuangLiPayload {
        std::string solar;
        std::string lunar;
        std::string ganzhi;
        std::string jieqi;
        std::string shichen;
        std::string quote;
        /// 综合运势星级 0–5（用于五星显示）
        int overall = 0;
        /// 综合运势分数 0–100（大字展示；与 overall 由 JSON 解析推导）
        int fortune_score = 0;
        std::string lucky_color;
        std::string lucky_num;
        std::string match_sign;
    };

private:
    void DestroyUI();
    void UpdateTitleTime();
    void UpdateStatusBarTick();
    static void BackButtonCallback(lv_event_t* e);
    static void TimeTickCallback(lv_timer_t* t);
    bool ScheduleFetchHuangli(uint32_t epoch);
    void RunFetchHuangli(uint32_t epoch);
    void ApplyHuangliToUiLocked(uint32_t epoch, bool success, const char* err_msg, const HuangLiPayload& d);
    void SyncFortuneScrollLocked();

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
    lv_obj_t* scroll_ = nullptr;
    lv_obj_t* loading_label_ = nullptr;

    lv_obj_t* fortune_card_ = nullptr;
    lv_obj_t* fortune_score_slot_ = nullptr;
    lv_obj_t* lbl_fortune_score_ = nullptr;
    lv_obj_t* score_stars_right_ = nullptr;
    lv_obj_t* fortune_card_meta_right_ = nullptr;
    lv_obj_t* lbl_fortune_dup_lunar_ = nullptr;
    lv_obj_t* lbl_fortune_dup_ganzhi_ = nullptr;
    lv_obj_t* lbl_fortune_dup_jieqi_ = nullptr;
    lv_obj_t* lbl_overall_ = nullptr;
    lv_obj_t* stars_row_ = nullptr;
    lv_obj_t* star_lbl_[5] = {nullptr, nullptr, nullptr, nullptr, nullptr};

    lv_obj_t* lucky_row_ = nullptr;
    lv_obj_t* lucky_color_dot_ = nullptr;
    lv_obj_t* lbl_lucky_color_val_ = nullptr;
    lv_obj_t* lbl_lucky_color_cap_ = nullptr;
    lv_obj_t* img_lucky_num_frame_ = nullptr;
    lv_obj_t* lbl_lucky_num_val_ = nullptr;
    lv_obj_t* lbl_lucky_num_cap_ = nullptr;
    lv_obj_t* img_match_zodiac_ = nullptr;
    lv_obj_t* lbl_match_sign_val_ = nullptr;
    lv_obj_t* lbl_match_cap_ = nullptr;

    lv_obj_t* fortune_img_slot_color_ = nullptr;
    lv_obj_t* fortune_img_slot_num_ = nullptr;
    lv_obj_t* fortune_img_slot_match_ = nullptr;

    lv_obj_t* quote_row_ = nullptr;
    lv_obj_t* lbl_quote_mark_l_ = nullptr;
    lv_obj_t* lbl_quote_title_ = nullptr;
    lv_obj_t* lbl_quote_ = nullptr;
    lv_obj_t* lbl_quote_mark_r_ = nullptr;

    lv_timer_t* clock_timer_ = nullptr;

    uint32_t ui_epoch_ = 0;
    std::atomic<bool> http_in_progress_{false};
    bool is_visible_ = false;
    /// 上次成功拉取的黄历「综合运势」星级 0–5，供 SetTheme 重绘五星
    int fortune_overall_stars_ = 0;
    /// 上次展示的运势分数 0–100，供 SetTheme 同步分数槽宽度
    int fortune_last_score_ = 0;
};

#endif
