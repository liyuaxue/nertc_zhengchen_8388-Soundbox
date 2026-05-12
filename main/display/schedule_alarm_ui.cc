#include "schedule_alarm_ui.h"

#include "application.h"
#include "board.h"
#include "display.h"
#include "display/lcd_display.h"
#include "display/lvgl_display/lvgl_ui_styles.h"

#include <esp_log.h>
#include <font_awesome.h>
#include <lvgl.h>
#include <algorithm>
#include <cstdio>
#include <ctime>
#include <string>

#if defined(CONFIG_ENABLE_SCHEDULE_REMINDER) && CONFIG_ENABLE_SCHEDULE_REMINDER
#include "schedule_reminder.h"
#endif

static const char* TAG = "ScheduleAlarmUI";

namespace {

static const char* kVoiceTipExamples[] = {
    "30分钟后提醒我关火",
    "每天早上8点叫我起床",
    "下午6点提醒我写作业",
    "明天早上7点提醒我跑步",
    "早上9点提醒我开会",
};

static const uint32_t kChipColors[] = {
    0xFFE5395E,
    0xFF00ACC1,
    0xFF3949AB,
    0xFF7B1FA2,
    0xFF00897B,
};

/** LVGL 9：LABEL_LONG_SCROLL_CIRCULAR 需配合 style anim 才会持续滚动（同 oled_display） */
constexpr int kChipLabelAnimSlots = 8;
lv_anim_t g_wake_hint_scroll_anim;
lv_anim_t g_chip_label_scroll_anims[kChipLabelAnimSlots];

void InitLabelCircularScrollAnim(lv_anim_t* a, uint32_t delay_ms) {
    lv_anim_init(a);
    lv_anim_set_delay(a, delay_ms);
    lv_anim_set_repeat_count(a, LV_ANIM_REPEAT_INFINITE);
}

void ApplyLabelCircularMarquee(lv_obj_t* lab, lv_anim_t* anim_storage, uint32_t delay_ms) {
    InitLabelCircularScrollAnim(anim_storage, delay_ms);
    lv_obj_set_style_anim(lab, anim_storage, LV_PART_MAIN);
    lv_obj_set_style_anim_duration(lab, lv_anim_speed_clamped(40, 200, 60000), LV_PART_MAIN);
}

}  // namespace

ScheduleAlarmUI::ScheduleAlarmUI(LvglDisplay* display) : display_(display) {}

ScheduleAlarmUI::~ScheduleAlarmUI() {
    Hide();
    if (display_ != nullptr) {
        DisplayLockGuard lock(display_);
        LvglUiDeleteTimerSafe(chip_marquee_timer_);
        LvglUiDeleteTimerSafe(clock_timer_);
    }
}

#if defined(CONFIG_ENABLE_SCHEDULE_REMINDER) && CONFIG_ENABLE_SCHEDULE_REMINDER

std::vector<ScheduleItem> ScheduleAlarmUI::SortedSchedulesSnapshot() {
    auto items = ScheduleReminder::GetInstance().GetSchedules();
    std::sort(items.begin(), items.end(),
              [](const ScheduleItem& a, const ScheduleItem& b) { return a.trigger_time < b.trigger_time; });
    return items;
}

std::string ScheduleAlarmUI::FormatWhenLine(time_t trigger) {
    struct tm tt {};
    localtime_r(&trigger, &tt);
    char hm[16];
    snprintf(hm, sizeof(hm), "%02d\xef\xbc\x9a%02d", tt.tm_hour, tt.tm_min);

    time_t now = time(nullptr);
    struct tm tn {};
    localtime_r(&now, &tn);

    if (tt.tm_year == tn.tm_year && tt.tm_mon == tn.tm_mon && tt.tm_mday == tn.tm_mday) {
        return std::string("今天 ") + hm;
    }
    if (tt.tm_year == tn.tm_year) {
        char buf[48];
        snprintf(buf, sizeof(buf), "%d月%d日 %s", tt.tm_mon + 1, tt.tm_mday, hm);
        return std::string(buf);
    }
    char buf[56];
    snprintf(buf, sizeof(buf), "%d年%d月%d日 %s", tt.tm_year + 1900, tt.tm_mon + 1, tt.tm_mday, hm);
    return std::string(buf);
}

std::string ScheduleAlarmUI::FormatReminderLine(const ScheduleItem& item) {
    std::string body = item.title;
    if (body.empty()) {
        body = item.description;
    }
    if (body.empty()) {
        body = "无标题";
    }
    return std::string("闹钟提醒：") + body;
}

bool ScheduleAlarmUI::IsDailyAlarm(const ScheduleItem& item) {
    constexpr int kSecondsPerDay = 86400;
    return item.recurring && item.repeat_interval == kSecondsPerDay;
}

std::string ScheduleAlarmUI::FormatWhenLine(const ScheduleItem& item) {
    if (IsDailyAlarm(item)) {
        struct tm tt {};
        localtime_r(&item.trigger_time, &tt);
        char hm[16];
        snprintf(hm, sizeof(hm), "%02d\xef\xbc\x9a%02d", tt.tm_hour, tt.tm_min);
        return std::string("\xe6\xaf\x8f\xe5\xa4\xa9 ") + hm;
    }
    return FormatWhenLine(item.trigger_time);
}

#endif

void ScheduleAlarmUI::SetTheme(LvglTheme* theme) {
    theme_ = theme;
    if (!is_visible_ || theme_ == nullptr || container_ == nullptr || !lv_obj_is_valid(container_)) {
        return;
    }
    DisplayLockGuard lock(display_);
    lvgl_ui_styles_apply_theme(theme_);
    lv_color_t bg = theme_->background_color();
    lv_color_t tc = theme_->text_color();
    if (theme_->background_image() != nullptr) {
        lv_obj_set_style_bg_image_src(container_, theme_->background_image()->image_dsc(), 0);
    } else {
        lv_obj_set_style_bg_image_src(container_, nullptr, 0);
        lv_obj_set_style_bg_color(container_, bg, 0);
    }
    if (title_time_label_ != nullptr) {
        lv_obj_set_style_text_color(title_time_label_, tc, 0);
    }
    if (back_label_ != nullptr) {
        const lv_font_t* bf = theme_->large_icon_font() != nullptr && theme_->large_icon_font()->font() != nullptr
            ? theme_->large_icon_font()->font()
            : (theme_->icon_font() != nullptr ? theme_->icon_font()->font() : LV_FONT_DEFAULT);
        lv_obj_set_style_text_font(back_label_, bf, 0);
        lv_obj_set_style_text_color(back_label_, tc, 0);
    }
    if (status_bar_ != nullptr) {
        lv_obj_set_style_text_color(status_bar_, tc, 0);
    }
    LvglUiApplyNetworkBatteryFonts(network_label_, battery_label_, theme_, tc);
    if (empty_label_ != nullptr && lv_obj_is_valid(empty_label_)) {
        lv_obj_set_style_text_color(empty_label_, tc, 0);
    }
    RefreshAlarmRowsLocked();
}

void ScheduleAlarmUI::UpdateTitleTime() {
    if (title_time_label_ == nullptr || !lv_obj_is_valid(title_time_label_)) {
        return;
    }
    time_t now = time(nullptr);
    struct tm tmlocal {};
    localtime_r(&now, &tmlocal);
    char buf[8];
    strftime(buf, sizeof(buf), "%H:%M", &tmlocal);
    lv_label_set_text(title_time_label_, buf);
}

void ScheduleAlarmUI::RefreshAlarmRowsLocked() {
    if (list_area_ == nullptr || !lv_obj_is_valid(list_area_)) {
        return;
    }
    for (lv_obj_t* row : alarm_rows_) {
        if (row != nullptr && lv_obj_is_valid(row)) {
            lv_obj_del(row);
        }
    }
    alarm_rows_.clear();

    if (empty_label_ != nullptr && lv_obj_is_valid(empty_label_)) {
        lv_obj_del(empty_label_);
        empty_label_ = nullptr;
    }

    auto* text_font = theme_ != nullptr ? theme_->text_font()->font() : LV_FONT_DEFAULT;
    lv_color_t tc = theme_ != nullptr ? theme_->text_color() : lv_color_white();
    lv_color_t bg = theme_ != nullptr ? theme_->background_color() : lv_color_black();
    lv_color_t sub = lv_color_mix(tc, bg, 200);

#if defined(CONFIG_ENABLE_SCHEDULE_REMINDER) && CONFIG_ENABLE_SCHEDULE_REMINDER
    const std::vector<ScheduleItem> items = SortedSchedulesSnapshot();
    if (items.empty()) {
#else
    if (true) {
#endif
        empty_label_ = lv_label_create(list_area_);
        lv_label_set_text(empty_label_, "暂无闹钟");
        lv_obj_set_width(empty_label_, LV_PCT(100));
        lv_obj_set_style_text_font(empty_label_, text_font, 0);
        lv_obj_set_style_text_color(empty_label_, tc, 0);
        lv_obj_set_style_text_align(empty_label_, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_pad_ver(empty_label_, 24, 0);
        return;
    }

#if defined(CONFIG_ENABLE_SCHEDULE_REMINDER) && CONFIG_ENABLE_SCHEDULE_REMINDER
    for (size_t i = 0; i < items.size(); ++i) {
        const ScheduleItem& sch = items[i];
        lv_obj_t* card = lv_obj_create(list_area_);
        alarm_rows_.push_back(card);
        lv_obj_set_width(card, LV_PCT(100));
        lv_obj_set_height(card, LV_SIZE_CONTENT);
        lv_obj_set_style_radius(card, 18, 0);
        lv_obj_set_style_bg_color(card, lv_color_hex(0x1A1A1A), 0);
        lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(card, 0, 0);
        lv_obj_set_style_pad_all(card, 12, 0);
        lv_obj_set_flex_flow(card, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(card, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t* left = lv_obj_create(card);
        lv_obj_set_flex_grow(left, 1);
        lv_obj_set_height(left, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(left, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(left, 0, 0);
        lv_obj_set_style_pad_all(left, 0, 0);
        lv_obj_set_flex_flow(left, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(left, 4, 0);
        lv_obj_clear_flag(left, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t* time_lb = lv_label_create(left);
        lv_label_set_text(time_lb, FormatWhenLine(sch).c_str());
        lv_obj_set_style_text_font(time_lb, text_font, 0);
        lv_obj_set_style_text_color(time_lb, tc, 0);

        lv_obj_t* sub_lb = lv_label_create(left);
        lv_label_set_text(sub_lb, FormatReminderLine(sch).c_str());
        lv_obj_set_width(sub_lb, LV_PCT(100));
        lv_label_set_long_mode(sub_lb, LV_LABEL_LONG_SCROLL_CIRCULAR);
        lv_obj_set_style_text_font(sub_lb, text_font, 0);
        lv_obj_set_style_text_color(sub_lb, sub, 0);

        if (!sch.enabled) {
            lv_obj_set_style_text_opa(time_lb, LV_OPA_50, 0);
            lv_obj_set_style_text_opa(sub_lb, LV_OPA_50, 0);
        }

        auto make_delete_btn = [&](lv_obj_t* parent) {
            lv_obj_t* del_btn = lv_btn_create(parent);
            lv_obj_set_size(del_btn, 56, 36);
            lv_obj_set_style_bg_color(del_btn, lv_color_hex(0xE53935), 0);
            lv_obj_set_style_bg_opa(del_btn, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(del_btn, 8, 0);
            lv_obj_set_style_border_width(del_btn, 0, 0);
            lv_obj_set_style_shadow_width(del_btn, 0, 0);
            lv_obj_set_style_pad_all(del_btn, 4, 0);
            lv_obj_set_user_data(del_btn, reinterpret_cast<void*>(static_cast<uintptr_t>(i)));
            lv_obj_add_event_cb(del_btn, AlarmDeleteCallback, LV_EVENT_CLICKED, this);
            lv_obj_t* del_lbl = lv_label_create(del_btn);
            lv_label_set_text(del_lbl, "删除");
            lv_obj_set_style_text_font(del_lbl, text_font, 0);
            lv_obj_set_style_text_color(del_lbl, lv_color_white(), 0);
            lv_obj_center(del_lbl);
            return del_btn;
        };

        if (IsDailyAlarm(sch)) {
            lv_obj_t* actions = lv_obj_create(card);
            lv_obj_set_height(actions, LV_SIZE_CONTENT);
            lv_obj_set_width(actions, LV_SIZE_CONTENT);
            lv_obj_set_style_bg_opa(actions, LV_OPA_TRANSP, 0);
            lv_obj_set_style_border_width(actions, 0, 0);
            lv_obj_set_style_pad_all(actions, 0, 0);
            lv_obj_set_flex_flow(actions, LV_FLEX_FLOW_COLUMN);
            lv_obj_set_flex_align(actions, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            lv_obj_set_style_pad_row(actions, 8, 0);
            lv_obj_clear_flag(actions, LV_OBJ_FLAG_SCROLLABLE);

            lv_obj_t* sw = lv_switch_create(actions);
            if (sch.enabled) {
                lv_obj_add_state(sw, LV_STATE_CHECKED);
            }
            lv_obj_set_user_data(sw, reinterpret_cast<void*>(static_cast<uintptr_t>(i)));
            lv_obj_add_event_cb(sw, AlarmSwitchCallback, LV_EVENT_VALUE_CHANGED, this);

            make_delete_btn(actions);
        } else {
            make_delete_btn(card);
        }
    }
#endif
}

void ScheduleAlarmUI::AlarmSwitchCallback(lv_event_t* e) {
    auto* ui = static_cast<ScheduleAlarmUI*>(lv_event_get_user_data(e));
    lv_obj_t* sw = static_cast<lv_obj_t*>(lv_event_get_target(e));
    if (ui == nullptr || sw == nullptr) {
        return;
    }
#if defined(CONFIG_ENABLE_SCHEDULE_REMINDER) && CONFIG_ENABLE_SCHEDULE_REMINDER
    const size_t idx = static_cast<size_t>(reinterpret_cast<uintptr_t>(lv_obj_get_user_data(sw)));
    const auto items = ScheduleAlarmUI::SortedSchedulesSnapshot();
    if (idx >= items.size()) {
        return;
    }
    ScheduleItem updated = items[idx];
    if (!IsDailyAlarm(updated)) {
        return;
    }
    updated.enabled = lv_obj_has_state(sw, LV_STATE_CHECKED);
    // NVS 不可在 LVGL 任务栈上执行（会触发 esp_task_stack_is_sane_cache_disabled 断言）。
    lv_obj_t* sw_ref = sw;
    Application::GetInstance().Schedule([ui, updated, sw_ref]() {
        const ScheduleError err = ScheduleReminder::GetInstance().UpdateSchedule(updated.id, updated);
        if (ui == nullptr || ui->display_ == nullptr) {
            return;
        }
        DisplayLockGuard lock(ui->display_);
        if (err != ScheduleError::kSuccess) {
            ESP_LOGW(TAG, "UpdateSchedule (daily enabled) failed: %d", static_cast<int>(err));
            if (lv_obj_is_valid(sw_ref)) {
                if (updated.enabled) {
                    lv_obj_clear_state(sw_ref, LV_STATE_CHECKED);
                } else {
                    lv_obj_add_state(sw_ref, LV_STATE_CHECKED);
                }
            }
            return;
        }
        ui->RefreshAlarmRowsLocked();
    });
#else
    (void)e;
#endif
}

void ScheduleAlarmUI::AlarmDeleteCallback(lv_event_t* e) {
    auto* ui = static_cast<ScheduleAlarmUI*>(lv_event_get_user_data(e));
    lv_obj_t* btn = static_cast<lv_obj_t*>(lv_event_get_target(e));
    if (ui == nullptr || btn == nullptr) {
        return;
    }
#if defined(CONFIG_ENABLE_SCHEDULE_REMINDER) && CONFIG_ENABLE_SCHEDULE_REMINDER
    const size_t idx = static_cast<size_t>(reinterpret_cast<uintptr_t>(lv_obj_get_user_data(btn)));
    const auto items = ScheduleAlarmUI::SortedSchedulesSnapshot();
    if (idx >= items.size()) {
        return;
    }
    const std::string id = items[idx].id;
    Application::GetInstance().Schedule([ui, id]() {
        const ScheduleError err = ScheduleReminder::GetInstance().RemoveSchedule(id);
        if (err != ScheduleError::kSuccess) {
            ESP_LOGW(TAG, "RemoveSchedule failed: %d", static_cast<int>(err));
            return;
        }
        if (ui == nullptr || ui->display_ == nullptr) {
            return;
        }
        DisplayLockGuard lock(ui->display_);
        ui->RefreshAlarmRowsLocked();
    });
#else
    (void)e;
#endif
}

void ScheduleAlarmUI::MaybeRefreshAlarmsForClockLocked() {
#if !defined(CONFIG_ENABLE_SCHEDULE_REMINDER) || !CONFIG_ENABLE_SCHEDULE_REMINDER
    return;
#endif
    time_t now = time(nullptr);
    struct tm t {};
    localtime_r(&now, &t);
    if (last_refresh_min_ == t.tm_min && last_refresh_yday_ == t.tm_yday && last_refresh_year_ == t.tm_year) {
        return;
    }
    last_refresh_min_ = t.tm_min;
    last_refresh_yday_ = t.tm_yday;
    last_refresh_year_ = t.tm_year;
    RefreshAlarmRowsLocked();
}

void ScheduleAlarmUI::ChipMarqueeTimerCb(lv_timer_t* t) {
    auto* ui = static_cast<ScheduleAlarmUI*>(lv_timer_get_user_data(t));
    if (ui == nullptr || ui->display_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(ui->display_);
    if (!ui->is_visible_) {
        return;
    }
    lv_obj_t* sc = ui->chip_scroll_;
    if (sc == nullptr || !lv_obj_is_valid(sc)) {
        return;
    }
    lv_obj_update_layout(sc);
    const lv_coord_t right = lv_obj_get_scroll_right(sc);
    if (right <= 3) {
        lv_obj_scroll_to_x(sc, 0, LV_ANIM_OFF);
    } else {
        lv_obj_scroll_by(sc, -4, 0, LV_ANIM_OFF);
    }
}

void ScheduleAlarmUI::TimeTickCallback(lv_timer_t* t) {
    auto* ui = static_cast<ScheduleAlarmUI*>(lv_timer_get_user_data(t));
    if (ui == nullptr || ui->display_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(ui->display_);
    if (!ui->is_visible_) {
        return;
    }
    if (ui->title_time_label_ == nullptr || !lv_obj_is_valid(ui->title_time_label_) ||
        ui->network_label_ == nullptr || !lv_obj_is_valid(ui->network_label_) ||
        ui->battery_label_ == nullptr || !lv_obj_is_valid(ui->battery_label_)) {
        return;
    }
    ui->UpdateTitleTime();
    ui->MaybeRefreshAlarmsForClockLocked();
    auto& board = Board::GetInstance();
    const char* network_icon = board.GetNetworkStateIcon();
    if (ui->network_label_ != nullptr && network_icon != nullptr) {
        lv_label_set_text(ui->network_label_, network_icon);
    }
    int battery_level = 0;
    bool charging = false;
    bool discharging = false;
    if (board.GetBatteryLevel(battery_level, charging, discharging) && ui->battery_label_ != nullptr) {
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
        lv_label_set_text(ui->battery_label_, battery_icon);
    }
}

void ScheduleAlarmUI::BackButtonCallback(lv_event_t* e) {
    auto* ui = static_cast<ScheduleAlarmUI*>(lv_event_get_user_data(e));
    if (ui != nullptr) {
        ui->RequestNavigateBack();
    }
}

void ScheduleAlarmUI::OnSwipeRightNavigateBack() {
    Hide();
}

void ScheduleAlarmUI::RequestNavigateBack() {
    if (!is_visible_) {
        return;
    }
    OnSwipeRightNavigateBack();
}

void ScheduleAlarmUI::Show() {
    if (is_visible_) {
        return;
    }
    if (display_ == nullptr) {
        return;
    }
    if (auto* lcd = dynamic_cast<LcdDisplay*>(display_)) {
        lcd->DismissLauncherOverlayPagesExcept(LauncherOverlayKind::kScheduleAlarm);
    }

    DisplayLockGuard lock(display_);

    if (theme_ == nullptr) {
        theme_ = static_cast<LvglTheme*>(display_->GetTheme());
    }
    if (theme_ == nullptr) {
        ESP_LOGE(TAG, "Theme is null");
        return;
    }

    last_refresh_min_ = -1;
    last_refresh_yday_ = -1;
    last_refresh_year_ = -1;

    lvgl_ui_styles_apply_theme(theme_);
    auto* text_font = theme_->text_font()->font();
    auto* icon_font = theme_->icon_font()->font();
    const lv_font_t* back_icon_font = theme_->large_icon_font() != nullptr && theme_->large_icon_font()->font() != nullptr
        ? theme_->large_icon_font()->font()
        : icon_font;

    screen_ = lv_screen_active();
    container_ = lv_obj_create(screen_);
    lv_obj_set_size(container_, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_style_radius(container_, 0, 0);
    lv_obj_set_style_pad_all(container_, 0, 0);
    lv_obj_set_style_border_width(container_, 0, 0);
    lv_obj_set_style_bg_opa(container_, LV_OPA_COVER, 0);
    lv_obj_clear_flag(container_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(container_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(container_, LV_OBJ_FLAG_GESTURE_BUBBLE);
    if (theme_->background_image() != nullptr) {
        lv_obj_set_style_bg_image_src(container_, theme_->background_image()->image_dsc(), 0);
    } else {
        lv_obj_set_style_bg_color(container_, lv_color_hex(0x000000), 0);
    }
    lv_obj_move_foreground(container_);

    status_bar_ = lv_obj_create(container_);
    lv_obj_set_size(status_bar_, LV_HOR_RES, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(status_bar_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(status_bar_, 0, 0);
    lv_obj_set_flex_flow(status_bar_, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_left(status_bar_, 8, 0);
    lv_obj_set_style_pad_right(status_bar_, 8, 0);
    lv_obj_set_style_pad_top(status_bar_, 6, 0);
    lv_obj_set_style_pad_bottom(status_bar_, 6, 0);
    lv_obj_set_flex_align(status_bar_, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(status_bar_, LV_OBJ_FLAG_SCROLLABLE);

    back_btn_ = lv_btn_create(status_bar_);
    lv_obj_set_size(back_btn_, 64, 48);
    lv_obj_set_style_bg_opa(back_btn_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(back_btn_, 0, 0);
    lv_obj_set_style_shadow_width(back_btn_, 0, 0);
    lv_obj_set_style_pad_all(back_btn_, 0, 0);
    lv_obj_add_event_cb(back_btn_, BackButtonCallback, LV_EVENT_CLICKED, this);
    back_label_ = lv_label_create(back_btn_);
    lv_obj_set_style_text_font(back_label_, back_icon_font, 0);
    lv_label_set_text(back_label_, FONT_AWESOME_ANGLE_LEFT);
    lv_obj_set_style_text_color(back_label_, theme_->text_color(), 0);
    lv_obj_center(back_label_);

    title_time_label_ = lv_label_create(status_bar_);
    lv_obj_set_flex_grow(title_time_label_, 1);
    lv_obj_set_style_text_align(title_time_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(title_time_label_, text_font, 0);
    lv_obj_set_style_text_color(title_time_label_, theme_->text_color(), 0);

    network_label_ = lv_label_create(status_bar_);
    battery_label_ = lv_label_create(status_bar_);
    LvglUiApplyNetworkBatteryFonts(network_label_, battery_label_, theme_, theme_->text_color());

    lv_obj_update_layout(status_bar_);
    const lv_coord_t sb_h = lv_obj_get_height(status_bar_);

    lv_obj_t* content = lv_obj_create(container_);
    lv_obj_set_size(content, LV_HOR_RES, LV_VER_RES - sb_h);
    lv_obj_set_pos(content, 0, sb_h);
    lv_obj_set_style_radius(content, 0, 0);
    lv_obj_set_style_pad_all(content, 10, 0);
    lv_obj_set_style_border_width(content, 0, 0);
    lv_obj_set_style_bg_opa(content, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(content, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(content, 10, 0);
    lv_obj_clear_flag(content, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(content, LV_OBJ_FLAG_GESTURE_BUBBLE);

    list_area_ = lv_obj_create(content);
    lv_obj_set_width(list_area_, LV_PCT(100));
    lv_obj_set_flex_grow(list_area_, 1);
    lv_obj_set_style_radius(list_area_, 0, 0);
    lv_obj_set_style_pad_all(list_area_, 0, 0);
    lv_obj_set_style_border_width(list_area_, 0, 0);
    lv_obj_set_style_bg_opa(list_area_, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(list_area_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(list_area_, 10, 0);
    lv_obj_add_flag(list_area_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(list_area_, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list_area_, LV_SCROLLBAR_MODE_OFF);

    lv_obj_t* wake_hint = lv_label_create(content);
    lv_label_set_text(wake_hint, "对我说：“你好小麦”");
    lv_obj_set_width(wake_hint, LV_PCT(100));
    lv_label_set_long_mode(wake_hint, LV_LABEL_LONG_SCROLL_CIRCULAR);
    ApplyLabelCircularMarquee(wake_hint, &g_wake_hint_scroll_anim, 700);
    lv_obj_set_style_text_font(wake_hint, text_font, 0);
    lv_obj_set_style_text_color(wake_hint, lv_color_hex(0x64E5FF), 0);

    lv_obj_t* chip_sc = lv_obj_create(content);
    lv_obj_set_width(chip_sc, LV_PCT(100));
    lv_obj_set_height(chip_sc, 44);
    lv_obj_set_style_bg_opa(chip_sc, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(chip_sc, 0, 0);
    lv_obj_set_style_pad_all(chip_sc, 0, 0);
    lv_obj_set_flex_flow(chip_sc, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(chip_sc, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(chip_sc, 8, 0);
    lv_obj_add_flag(chip_sc, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(chip_sc, LV_DIR_HOR);
    lv_obj_set_scrollbar_mode(chip_sc, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clear_flag(chip_sc, LV_OBJ_FLAG_SCROLL_ONE);

    chip_scroll_ = chip_sc;
    const lv_coord_t chip_max_w = std::min<lv_coord_t>(280, LV_HOR_RES - 48);
    const lv_coord_t chip_label_w = chip_max_w - 24;
    const size_t nchips = sizeof(kVoiceTipExamples) / sizeof(kVoiceTipExamples[0]);
    for (size_t ci = 0; ci < nchips; ++ci) {
        lv_obj_t* chip = lv_obj_create(chip_sc);
        lv_obj_set_width(chip, LV_SIZE_CONTENT);
        lv_obj_set_height(chip, 36);
        lv_obj_set_style_pad_hor(chip, 12, 0);
        lv_obj_set_style_pad_ver(chip, 4, 0);
        lv_obj_set_style_radius(chip, 18, 0);
        lv_obj_set_style_bg_color(chip, lv_color_hex(kChipColors[ci % (sizeof(kChipColors) / sizeof(kChipColors[0]))]), 0);
        lv_obj_set_style_bg_opa(chip, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(chip, 0, 0);
        lv_obj_clear_flag(chip, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_t* t = lv_label_create(chip);
        lv_label_set_text(t, kVoiceTipExamples[ci]);
        lv_obj_set_width(t, chip_label_w);
        lv_obj_set_style_text_font(t, text_font, 0);
        lv_obj_set_style_text_color(t, lv_color_white(), 0);
        lv_label_set_long_mode(t, LV_LABEL_LONG_SCROLL_CIRCULAR);
        if (ci < static_cast<size_t>(kChipLabelAnimSlots)) {
            ApplyLabelCircularMarquee(t, &g_chip_label_scroll_anims[ci], 400 + static_cast<uint32_t>(ci) * 120U);
        }
        lv_obj_center(t);
    }

    lv_obj_update_layout(chip_sc);
    if (lv_obj_get_scroll_right(chip_sc) > 8) {
        chip_marquee_timer_ = lv_timer_create(ChipMarqueeTimerCb, 100, this);
    }

    RefreshAlarmRowsLocked();
    time_t now0 = time(nullptr);
    struct tm t0 {};
    localtime_r(&now0, &t0);
    last_refresh_min_ = t0.tm_min;
    last_refresh_yday_ = t0.tm_yday;
    last_refresh_year_ = t0.tm_year;

    clock_timer_ = lv_timer_create(TimeTickCallback, 1000, this);
    UpdateTitleTime();
    TimeTickCallback(clock_timer_);

    is_visible_ = true;
    if (auto* lcd = dynamic_cast<LcdDisplay*>(display_)) {
        lcd->RefreshScreenAssumeLvglLocked();
    }
}

void ScheduleAlarmUI::Hide() {
    if (!is_visible_) {
        return;
    }
    DisplayLockGuard lock(display_);
    LvglUiDeleteTimerSafe(chip_marquee_timer_);
    LvglUiDeleteTimerSafe(clock_timer_);
    DestroyUI();
    is_visible_ = false;
}

void ScheduleAlarmUI::DestroyUI() {
    chip_scroll_ = nullptr;
    alarm_rows_.clear();
    empty_label_ = nullptr;
    back_btn_ = nullptr;
    back_label_ = nullptr;
    title_time_label_ = nullptr;
    network_label_ = nullptr;
    battery_label_ = nullptr;
    status_bar_ = nullptr;
    list_area_ = nullptr;
    if (container_ != nullptr && lv_obj_is_valid(container_)) {
        lv_obj_del(container_);
    }
    container_ = nullptr;
    screen_ = nullptr;
}
