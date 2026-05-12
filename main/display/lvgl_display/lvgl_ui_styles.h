#pragma once

#include "lvgl_theme.h"

#include <lvgl.h>

void lvgl_ui_styles_init(void);

void lvgl_ui_styles_apply_theme(const LvglTheme* theme);

void lvgl_ui_styles_bind_slider(lv_obj_t* slider);
void lvgl_ui_styles_bind_semi_overlay(lv_obj_t* obj);
void lvgl_ui_styles_bind_controls_panel(lv_obj_t* panel);
void lvgl_ui_styles_bind_grid_button(lv_obj_t* btn);
void lvgl_ui_styles_bind_music_progress_bar(lv_obj_t* bar);

void LvglUiApplyNetworkBatteryFonts(lv_obj_t* network_label, lv_obj_t* battery_label,
                                    const LvglTheme* theme, lv_color_t text_color);

void LvglUiApplyMuteNetworkBatteryFonts(lv_obj_t* mute_label, lv_obj_t* network_label,
                                        lv_obj_t* battery_label, const LvglTheme* theme);

#ifdef __cplusplus
/** 删除 lv_timer 前暂停并清空 user_data，减轻与 Hide/DestroyUI 的竞态（须在已持有 lvgl_port 锁时调用） */
inline void LvglUiDeleteTimerSafe(lv_timer_t*& t) {
    if (t != nullptr) {
        lv_timer_pause(t);
        lv_timer_set_user_data(t, nullptr);
        lv_timer_del(t);
        t = nullptr;
    }
}
#endif
