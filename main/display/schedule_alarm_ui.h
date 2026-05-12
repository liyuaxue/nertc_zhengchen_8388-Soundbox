#ifndef SCHEDULE_ALARM_UI_H
#define SCHEDULE_ALARM_UI_H

#include "lvgl_display.h"
#include "lvgl_theme.h"

#include <lvgl.h>
#include <string>
#include <vector>

#if defined(CONFIG_ENABLE_SCHEDULE_REMINDER) && CONFIG_ENABLE_SCHEDULE_REMINDER
#include "schedule_reminder.h"
#endif

class ScheduleAlarmUI {
public:
    explicit ScheduleAlarmUI(LvglDisplay* display);
    ~ScheduleAlarmUI();

    void Show();
    void Hide();
    bool IsVisible() const { return is_visible_; }
    void SetTheme(LvglTheme* theme);
    void RequestNavigateBack();

private:
    void DestroyUI();
    void OnSwipeRightNavigateBack();
    static void BackButtonCallback(lv_event_t* e);
    static void TimeTickCallback(lv_timer_t* t);
    static void ChipMarqueeTimerCb(lv_timer_t* t);
    static void AlarmDeleteCallback(lv_event_t* e);
    static void AlarmSwitchCallback(lv_event_t* e);
    void RefreshAlarmRowsLocked();
    void UpdateTitleTime();
    void MaybeRefreshAlarmsForClockLocked();

#if defined(CONFIG_ENABLE_SCHEDULE_REMINDER) && CONFIG_ENABLE_SCHEDULE_REMINDER
    static std::vector<ScheduleItem> SortedSchedulesSnapshot();
    static std::string FormatWhenLine(time_t trigger);
    static std::string FormatWhenLine(const ScheduleItem& item);
    static std::string FormatReminderLine(const ScheduleItem& item);
    static bool IsDailyAlarm(const ScheduleItem& item);
#endif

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
    lv_obj_t* list_area_ = nullptr;
    lv_obj_t* empty_label_ = nullptr;
    lv_timer_t* clock_timer_ = nullptr;
    lv_timer_t* chip_marquee_timer_ = nullptr;
    lv_obj_t* chip_scroll_ = nullptr;

    std::vector<lv_obj_t*> alarm_rows_;

    int last_refresh_min_ = -1;
    int last_refresh_yday_ = -1;
    int last_refresh_year_ = -1;

    bool is_visible_ = false;
};

#endif
