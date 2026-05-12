#include "lvgl_ui_styles.h"

static lv_style_t g_style_slider_main;
static lv_style_t g_style_slider_indicator;
static lv_style_t g_style_semi_overlay;
static lv_style_t g_style_controls_panel;
static lv_style_t g_style_grid_pressed;
static lv_style_t g_style_music_bar_main;
static lv_style_t g_style_music_bar_ind;
static lv_style_t g_style_music_slider_knob;
static bool g_styles_inited = false;

static void lvgl_ui_styles_ensure_init(void) {
    if (g_styles_inited) {
        return;
    }
    lv_style_init(&g_style_slider_main);
    lv_style_init(&g_style_slider_indicator);
    lv_style_init(&g_style_semi_overlay);
    lv_style_init(&g_style_controls_panel);
    lv_style_init(&g_style_grid_pressed);
    lv_style_init(&g_style_music_bar_main);
    lv_style_init(&g_style_music_bar_ind);
    lv_style_init(&g_style_music_slider_knob);
    g_styles_inited = true;
}

void lvgl_ui_styles_init(void) {
    lvgl_ui_styles_ensure_init();
}

void lvgl_ui_styles_apply_theme(const LvglTheme* theme) {
    if (theme == nullptr) {
        return;
    }
    lvgl_ui_styles_ensure_init();

    const lv_color_t bg = theme->background_color();
    const lv_color_t text = theme->text_color();
    const lv_color_t accent = lv_color_hex(0x64e5ff);
    /* 音乐页进度已填段：青蓝（与 music_player_ui 播控图标一致） */
    const lv_color_t music_cyan = lv_color_hex(0x00ACC1);

    lv_style_set_bg_opa(&g_style_semi_overlay, LV_OPA_50);
    lv_style_set_bg_color(&g_style_semi_overlay, bg);
    lv_style_set_border_width(&g_style_semi_overlay, 0);

    lv_style_set_bg_opa(&g_style_controls_panel, LV_OPA_30);
    lv_style_set_bg_color(&g_style_controls_panel, bg);
    lv_style_set_radius(&g_style_controls_panel, 10);
    lv_style_set_border_width(&g_style_controls_panel, 0);

    lv_style_set_bg_opa(&g_style_slider_main, LV_OPA_60);
    lv_style_set_bg_color(&g_style_slider_main, text);
    lv_style_set_border_width(&g_style_slider_main, 1);
    lv_style_set_border_opa(&g_style_slider_main, LV_OPA_70);
    lv_style_set_border_color(&g_style_slider_main, text);
    lv_style_set_radius(&g_style_slider_main, 8);
    lv_style_set_pad_all(&g_style_slider_main, 0);

    lv_style_set_bg_color(&g_style_slider_indicator, accent);
    lv_style_set_bg_opa(&g_style_slider_indicator, LV_OPA_COVER);
    lv_style_set_radius(&g_style_slider_indicator, 8);

    lv_style_set_bg_opa(&g_style_grid_pressed, LV_OPA_50);
    lv_style_set_bg_color(&g_style_grid_pressed, lv_color_mix(text, bg, 128));

    // 轨道：随主题略透明，避免死灰条；指示条与设置页滑块等同色强调
    lv_style_set_bg_color(&g_style_music_bar_main, lv_color_mix(text, bg, 215));
    lv_style_set_bg_opa(&g_style_music_bar_main, LV_OPA_80);
    lv_style_set_radius(&g_style_music_bar_main, 8);

    lv_style_set_bg_color(&g_style_music_bar_ind, music_cyan);
    lv_style_set_radius(&g_style_music_bar_ind, 8);
    lv_style_set_bg_opa(&g_style_music_bar_ind, LV_OPA_COVER);

    // 进度滑块「盖帽」：白色圆点随播放推进（需用 lv_slider + LV_PART_KNOB）
    lv_style_set_bg_color(&g_style_music_slider_knob, lv_color_white());
    lv_style_set_bg_opa(&g_style_music_slider_knob, LV_OPA_COVER);
    lv_style_set_radius(&g_style_music_slider_knob, 32);
    lv_style_set_border_width(&g_style_music_slider_knob, 1);
    lv_style_set_border_color(&g_style_music_slider_knob, lv_color_mix(text, bg, 120));
    lv_style_set_border_opa(&g_style_music_slider_knob, LV_OPA_70);
    lv_style_set_shadow_width(&g_style_music_slider_knob, 3);
    lv_style_set_shadow_ofs_y(&g_style_music_slider_knob, 1);
    lv_style_set_shadow_opa(&g_style_music_slider_knob, LV_OPA_40);
    lv_style_set_shadow_color(&g_style_music_slider_knob, lv_color_mix(text, bg, 100));
    lv_style_set_width(&g_style_music_slider_knob, 12);
    lv_style_set_height(&g_style_music_slider_knob, 12);
}

void lvgl_ui_styles_bind_slider(lv_obj_t* slider) {
    if (slider == nullptr) {
        return;
    }
    lvgl_ui_styles_ensure_init();
    lv_obj_add_style(slider, &g_style_slider_main, LV_PART_MAIN);
    lv_obj_add_style(slider, &g_style_slider_indicator, LV_PART_INDICATOR);
}

void lvgl_ui_styles_bind_semi_overlay(lv_obj_t* obj) {
    if (obj == nullptr) {
        return;
    }
    lvgl_ui_styles_ensure_init();
    lv_obj_add_style(obj, &g_style_semi_overlay, LV_PART_MAIN);
}

void lvgl_ui_styles_bind_controls_panel(lv_obj_t* panel) {
    if (panel == nullptr) {
        return;
    }
    lvgl_ui_styles_ensure_init();
    lv_obj_add_style(panel, &g_style_controls_panel, LV_PART_MAIN);
}

void lvgl_ui_styles_bind_grid_button(lv_obj_t* btn) {
    if (btn == nullptr) {
        return;
    }
    lvgl_ui_styles_ensure_init();
    lv_obj_add_style(btn, &g_style_grid_pressed,
                     (lv_style_selector_t)((uint32_t)LV_PART_MAIN | (uint32_t)LV_STATE_PRESSED));
}

void lvgl_ui_styles_bind_music_progress_bar(lv_obj_t* bar) {
    if (bar == nullptr) {
        return;
    }
    lvgl_ui_styles_ensure_init();
    /* 音乐页请使用 lv_slider（非 lv_bar）以便绘制 LV_PART_KNOB 白色拖把头 */
    lv_obj_add_style(bar, &g_style_music_bar_main, LV_PART_MAIN);
    lv_obj_add_style(bar, &g_style_music_bar_ind, LV_PART_INDICATOR);
    lv_obj_add_style(bar, &g_style_music_slider_knob, LV_PART_KNOB);
}

void LvglUiApplyNetworkBatteryFonts(lv_obj_t* network_label, lv_obj_t* battery_label,
                                    const LvglTheme* theme, lv_color_t text_color) {
    if (theme == nullptr) {
        return;
    }
    const lv_font_t* text_font = theme->text_font()->font();
    const lv_font_t* icon_font = theme->icon_font()->font();
    const lv_font_t* large_icon_font = theme->large_icon_font()->font();
    if (text_font == nullptr || icon_font == nullptr || large_icon_font == nullptr) {
        return;
    }
    const lv_font_t* icon_choice = (text_font->line_height >= 40) ? large_icon_font : icon_font;
    if (network_label != nullptr) {
        lv_obj_set_style_text_font(network_label, icon_choice, 0);
        lv_obj_set_style_text_color(network_label, text_color, 0);
    }
    if (battery_label != nullptr) {
        lv_obj_set_style_text_font(battery_label, icon_choice, 0);
        lv_obj_set_style_text_color(battery_label, text_color, 0);
    }
}

void LvglUiApplyMuteNetworkBatteryFonts(lv_obj_t* mute_label, lv_obj_t* network_label,
                                        lv_obj_t* battery_label, const LvglTheme* theme) {
    if (theme == nullptr) {
        return;
    }
    const lv_color_t text_color = theme->text_color();
    const lv_font_t* text_font = theme->text_font()->font();
    const lv_font_t* icon_font = theme->icon_font()->font();
    const lv_font_t* large_icon_font = theme->large_icon_font()->font();
    if (text_font == nullptr || icon_font == nullptr || large_icon_font == nullptr) {
        return;
    }
    const lv_font_t* icon_choice = (text_font->line_height >= 40) ? large_icon_font : icon_font;
    if (mute_label != nullptr) {
        lv_obj_set_style_text_font(mute_label, icon_choice, 0);
    }
    LvglUiApplyNetworkBatteryFonts(network_label, battery_label, theme, text_color);
}
