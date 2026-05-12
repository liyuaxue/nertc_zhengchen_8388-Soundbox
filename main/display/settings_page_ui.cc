#include "settings_page_ui.h"
#include "display.h"
#include "board.h"
#include "application.h"
#include "boards/common/dual_network_board.h"
#include "boards/common/wifi_board.h"
#include "display/lcd_display.h"
#include "display/clock_desktop_ui.h"
#include "display/lvgl_display/lvgl_ui_styles.h"
#include "settings.h"

#if defined(CONFIG_BOARD_TYPE_ZHENGCHEN_QUDOU)
#include "boards/zhengchen-qudou/wt2605c_bluetooth_controller.h"
#endif

#include <esp_log.h>
#include <esp_timer.h>
#include <font_awesome.h>
#include <lvgl.h>
#include <algorithm>
#include <functional>
#include <string>
#include <ctime>
#include <utility>
#include <cstring>
#include <cstdio>

#include <cJSON.h>

extern "C" {
    extern const lv_image_dsc_t qrcode;
}

#define TAG "SettingsPageUI"

namespace {

// 设置页音量/亮度 UI 为 0–10 档；持久化与硬件仍用 0–100（亮度最低 1）
constexpr int kVolBriUiMax = 10;

/// 用于判断点击是否来自某子树，避免子控件事件冒泡到全屏 container_ 时误关关于页/弹层
bool ObjIsDescendantOf(const lv_obj_t* leaf, const lv_obj_t* ancestor) {
    if (leaf == nullptr || ancestor == nullptr) {
        return false;
    }
    for (const lv_obj_t* o = leaf; o != nullptr; o = lv_obj_get_parent(o)) {
        if (o == ancestor) {
            return true;
        }
    }
    return false;
}

inline int VolumePercentFromUiStep(int step) {
    step = std::clamp(step, 0, kVolBriUiMax);
    return step * 10;
}

inline int VolumeUiStepFromPercent(int pct) {
    pct = std::clamp(pct, 0, 100);
    return (pct + 5) / 10;
}

inline int BrightnessPercentFromUiStep(int step) {
    step = std::clamp(step, 0, kVolBriUiMax);
    if (step <= 0) {
        return 1;
    }
    return std::min(100, step * 10);
}

inline int BrightnessUiStepFromPercent(int pct) {
    pct = std::clamp(pct, 1, 100);
    return (pct + 5) / 10;
}

struct AboutDeviceFillPayload {
    SettingsPageUI* self = nullptr;
    std::string json;
    std::string bluetooth_name;
};

void FillAboutDeviceList(lv_obj_t* scroll_outer, lv_obj_t* list_root, const lv_font_t* font,
                         const char* json_raw, const char* bluetooth_display_name) {
    if (scroll_outer == nullptr || list_root == nullptr || json_raw == nullptr) {
        return;
    }
    const lv_font_t* f = (font != nullptr) ? font : LV_FONT_DEFAULT;
    // 可滚动容器在布局未完成时 LV_PCT 宽度常为 0，导致标签换行高度为 0、整行不可见；改用像素宽度
    const lv_coord_t pad_h = (lv_coord_t)((int32_t)LV_HOR_RES * 5 / 100);
    const lv_coord_t row_w = (lv_coord_t)((int32_t)LV_HOR_RES - 2 * (int32_t)pad_h);
    const lv_coord_t name_w = (lv_coord_t)(((int32_t)row_w * 42) / 100);
    const lv_coord_t name_w_clamped = (name_w < 56) ? 56 : name_w;

    lv_obj_clean(list_root);
    cJSON* root = cJSON_Parse(json_raw);
    if (root == nullptr) {
        lv_obj_t* err = lv_label_create(list_root);
        lv_obj_set_style_text_font(err, f, LV_PART_MAIN);
        lv_obj_set_style_text_color(err, lv_color_hex(0xFF453A), LV_PART_MAIN);
        lv_obj_set_style_text_opa(err, LV_OPA_COVER, LV_PART_MAIN);
        lv_label_set_long_mode(err, LV_LABEL_LONG_WRAP);
        lv_label_set_text(err, "无法解析设备信息\n(JSON invalid)");
        lv_obj_set_width(err, row_w);
        lv_obj_set_layout(list_root, LV_LAYOUT_FLEX);
        lv_obj_update_layout(list_root);
        lv_obj_update_layout(scroll_outer);
        lv_obj_invalidate(scroll_outer);
        lv_obj_invalidate(list_root);
        return;
    }

    auto add_row = [&](const char* name_cn, const char* val) {
        if (val == nullptr || val[0] == '\0') {
            return;
        }
        lv_obj_t* row = lv_obj_create(list_root);
        lv_obj_set_width(row, row_w);
        lv_obj_set_height(row, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_color(row, lv_color_hex(0x2C2C2E), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(row, 12, 0);
        lv_obj_set_style_pad_all(row, 12, 0);
        lv_obj_set_style_pad_column(row, 8, 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t* ln = lv_label_create(row);
        lv_obj_set_style_text_font(ln, f, LV_PART_MAIN);
        lv_obj_set_style_text_color(ln, lv_color_hex(0xD1D1D6), LV_PART_MAIN);
        lv_obj_set_style_text_opa(ln, LV_OPA_COVER, LV_PART_MAIN);
        lv_label_set_long_mode(ln, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(ln, name_w_clamped);
        lv_label_set_text(ln, name_cn);

        lv_obj_t* lv = lv_label_create(row);
        lv_obj_set_style_text_font(lv, f, LV_PART_MAIN);
        lv_obj_set_style_text_color(lv, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
        lv_obj_set_style_text_opa(lv, LV_OPA_COVER, LV_PART_MAIN);
        lv_label_set_long_mode(lv, LV_LABEL_LONG_WRAP);
        lv_obj_set_flex_grow(lv, 1);
        lv_obj_set_style_text_align(lv, LV_TEXT_ALIGN_RIGHT, 0);
        lv_label_set_text(lv, val);
    };

    auto str_field = [root](const char* key) -> const char* {
        cJSON* it = cJSON_GetObjectItemCaseSensitive(root, key);
        return cJSON_IsString(it) && (it->valuestring != nullptr) ? it->valuestring : "";
    };

    cJSON* app = cJSON_GetObjectItemCaseSensitive(root, "application");
    if (cJSON_IsObject(app)) {
        cJSON* x = nullptr;
        x = cJSON_GetObjectItemCaseSensitive(app, "name");
        if (cJSON_IsString(x) && x->valuestring) {
            add_row("应用", x->valuestring);
        }
        x = cJSON_GetObjectItemCaseSensitive(app, "version");
        if (cJSON_IsString(x) && x->valuestring) {
            add_row("版本", x->valuestring);
        }
        x = cJSON_GetObjectItemCaseSensitive(app, "board_name");
        if (cJSON_IsString(x) && x->valuestring) {
            add_row("板卡", x->valuestring);
        }
        x = cJSON_GetObjectItemCaseSensitive(app, "elf_sha256");
        if (cJSON_IsString(x) && x->valuestring != nullptr && x->valuestring[0] != '\0') {
            char short_sha[20];
            strncpy(short_sha, x->valuestring, 12);
            short_sha[12] = '\0';
            add_row("固件 SHA", short_sha);
        }
    }

    if (bluetooth_display_name != nullptr && bluetooth_display_name[0] != '\0') {
        add_row("蓝牙名称", bluetooth_display_name);
    }

    add_row("MAC", str_field("mac_address"));
    add_row("UUID", str_field("uuid"));
    add_row("芯片型号", str_field("chip_model_name"));

    cJSON* flash = cJSON_GetObjectItemCaseSensitive(root, "flash_size");
    if (cJSON_IsNumber(flash)) {
        char buf[32];
        snprintf(buf, sizeof(buf), "%.0f", flash->valuedouble);
        add_row("Flash (KB)", buf);
    }

    cJSON* disp = cJSON_GetObjectItemCaseSensitive(root, "display");
    if (cJSON_IsObject(disp)) {
        cJSON* w = cJSON_GetObjectItemCaseSensitive(disp, "width");
        cJSON* h = cJSON_GetObjectItemCaseSensitive(disp, "height");
        if (cJSON_IsNumber(w) && cJSON_IsNumber(h)) {
            char buf[40];
            snprintf(buf, sizeof(buf), "%d × %d", (int)w->valuedouble, (int)h->valuedouble);
            add_row("屏幕分辨率", buf);
        }
    }

    cJSON* ota = cJSON_GetObjectItemCaseSensitive(root, "ota");
    if (cJSON_IsObject(ota)) {
        cJSON* lab = cJSON_GetObjectItemCaseSensitive(ota, "label");
        if (cJSON_IsString(lab) && lab->valuestring) {
            add_row("OTA 分区", lab->valuestring);
        }
    }

    cJSON* chip = cJSON_GetObjectItemCaseSensitive(root, "chip_info");
    if (cJSON_IsObject(chip)) {
        cJSON* cores = cJSON_GetObjectItemCaseSensitive(chip, "cores");
        if (cJSON_IsNumber(cores)) {
            char buf[24];
            snprintf(buf, sizeof(buf), "%d", (int)cores->valuedouble);
            add_row("CPU 核心", buf);
        }
    }

    cJSON_Delete(root);

    if (lv_obj_get_child_cnt(list_root) == 0) {
        lv_obj_t* hint = lv_label_create(list_root);
        lv_obj_set_style_text_font(hint, f, LV_PART_MAIN);
        lv_obj_set_style_text_color(hint, lv_color_hex(0xFFD60A), LV_PART_MAIN);
        lv_obj_set_style_text_opa(hint, LV_OPA_COVER, LV_PART_MAIN);
        lv_label_set_long_mode(hint, LV_LABEL_LONG_WRAP);
        lv_label_set_text(hint, "暂无可展示的设备字段");
        lv_obj_set_width(hint, row_w);
    }

    lv_obj_set_layout(list_root, LV_LAYOUT_FLEX);
    lv_obj_update_layout(list_root);
    lv_obj_update_layout(scroll_outer);
    lv_obj_scroll_to_y(scroll_outer, 0, LV_ANIM_OFF);
    lv_obj_invalidate(scroll_outer);
    lv_obj_invalidate(list_root);
}

void StyleCapsuleSlider(lv_obj_t* s) {
    if (s == nullptr) {
        return;
    }
    lvgl_ui_styles_bind_slider(s);
    lv_obj_set_height(s, 36);
    lv_obj_set_style_radius(s, 18, LV_PART_MAIN);
    lv_obj_set_style_radius(s, 18, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s, lv_color_hex(0x2C2C2E), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(s, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(s, lv_color_hex(0x48484A), LV_PART_MAIN);
    lv_obj_set_style_border_opa(s, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s, lv_color_hex(0x007AFF), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_width(s, 0, LV_PART_KNOB);
    lv_obj_set_style_height(s, 0, LV_PART_KNOB);
    lv_obj_set_style_bg_opa(s, LV_OPA_TRANSP, LV_PART_KNOB);
}

}  // namespace

LV_FONT_DECLARE(time_font);

SettingsPageUI::SettingsPageUI(LvglDisplay* display) 
    : display_(display), theme_(nullptr) {
    menu_items_.clear();
    
    esp_timer_create_args_t timer_args = {
        .callback = StatusBarUpdateTimerCallback,
        .arg = this,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "settings_status_bar_update",
        .skip_unhandled_events = true,
    };
    ESP_ERROR_CHECK(esp_timer_create(&timer_args, &status_bar_update_timer_));
}

SettingsPageUI::~SettingsPageUI() {
    Hide();
    
    if (status_bar_update_timer_ != nullptr) {
        esp_timer_stop(status_bar_update_timer_);
        esp_timer_delete(status_bar_update_timer_);
        status_bar_update_timer_ = nullptr;
    }
}

void SettingsPageUI::Show() {
    if (is_visible_) {
        return;
    }

    if (auto* lcd = dynamic_cast<LcdDisplay*>(display_)) {
        lcd->DismissLauncherOverlayPagesExcept(LauncherOverlayKind::kSettings);
    }

    {
        DisplayLockGuard lock(display_);

        if (theme_ == nullptr) {
            theme_ = static_cast<LvglTheme*>(display_->GetTheme());
        }

        InitializeMenuItems();
        selected_index_ = -1;
        last_tap_menu_index_ = -1;
        last_tap_menu_time_us_ = 0;

        if (menu_items_.empty()) {
            ESP_LOGW(TAG, "No menu items, cannot show settings page");
            return;
        }

        // 禁止在 LVGL 任务内读 NVS（flash 会 assert）；先用桌面时钟内存态，无时钟时默认 true，NVS 在 Show 后 Schedule 对齐
        display_clock_24h_ = true;
        if (auto* lcd = dynamic_cast<LcdDisplay*>(display_)) {
            if (ClockDesktopUI* cu = lcd->GetClockDesktopUI(); cu != nullptr) {
                display_clock_24h_ = cu->GetClock24HourDisplay();
            }
        }

        CreateUI();
        is_visible_ = true;

        if (theme_ != nullptr) {
            SetTheme(theme_);
        } else {
            UpdateStatusBarLocked();
        }

        if (status_bar_update_timer_ != nullptr) {
            ESP_ERROR_CHECK(esp_timer_start_periodic(status_bar_update_timer_, 1000000));
        }

        if (container_ != nullptr) {
            lv_obj_move_foreground(container_);
        }
        if (auto* lcd = dynamic_cast<LcdDisplay*>(display_)) {
            lcd->RefreshScreenAssumeLvglLocked();
        }
    }

    Application::GetInstance().Schedule([this]() {
        if (!is_visible_) {
            return;
        }
        bool nvs_24h = true;
        {
            Settings ds("display", false);
            nvs_24h = ds.GetBool("clock_24h", true);
        }
        bool final_24h = nvs_24h;
        if (auto* lcd = dynamic_cast<LcdDisplay*>(display_)) {
            if (ClockDesktopUI* cu = lcd->GetClockDesktopUI(); cu != nullptr) {
                final_24h = cu->GetClock24HourDisplay();
            }
            lcd->ApplyClock24HourDisplayPreference(final_24h);
        }
        if (final_24h == display_clock_24h_) {
            return;
        }
        display_clock_24h_ = final_24h;
        lv_async_call(
            [](void* arg) {
                auto* self = static_cast<SettingsPageUI*>(arg);
                if (!self->is_visible_ || self->time_style_popup_ == nullptr) {
                    return;
                }
                self->SyncTimeStyleToggleButtons();
                self->RefreshTimeStylePreview();
            },
            this);
    });
}

void SettingsPageUI::Hide() {
    if (!is_visible_) {
        return;
    }
    
    if (status_bar_update_timer_ != nullptr) {
        esp_timer_stop(status_bar_update_timer_);
    }
    
    DisplayLockGuard lock(display_);
    DestroyUI();
    is_visible_ = false;
}

void SettingsPageUI::SetSelectedIndex(int index) {
    if (index < 0 || index >= static_cast<int>(menu_items_.size())) {
        return;
    }
    
    selected_index_ = index;
    
    if (!is_visible_) {
        return;
    }
    
    DisplayLockGuard lock(display_);
    UpdateMenuItems();
}

void SettingsPageUI::SetTheme(LvglTheme* theme) {
    theme_ = theme;
    
    if (!is_visible_ || theme_ == nullptr) {
        return;
    }
    
    DisplayLockGuard lock(display_);

    lvgl_ui_styles_apply_theme(theme_);
    
    lv_color_t bg_color = theme_->background_color();
    lv_color_t text_color = theme_->text_color();
    
    if (container_ != nullptr) {
        if (theme_->background_image() != nullptr) {
            lv_obj_set_style_bg_image_src(container_, theme_->background_image()->image_dsc(), 0);
        } else {
            lv_obj_set_style_bg_color(container_, bg_color, 0);
        }
    }
    
    if (status_bar_ != nullptr) {
        lv_obj_set_style_bg_opa(status_bar_, LV_OPA_TRANSP, 0);
        lv_obj_set_style_text_color(status_bar_, text_color, 0);
    }
    
    if (title_label_ != nullptr) {
        lv_obj_set_style_text_color(title_label_, text_color, 0);
    }
    if (back_label_ != nullptr) {
        const lv_font_t* bf = theme_->large_icon_font() != nullptr && theme_->large_icon_font()->font() != nullptr
            ? theme_->large_icon_font()->font()
            : (theme_->icon_font() != nullptr ? theme_->icon_font()->font() : LV_FONT_DEFAULT);
        lv_obj_set_style_text_font(back_label_, bf, 0);
        lv_obj_set_style_text_color(back_label_, text_color, 0);
    }

    LvglUiApplyNetworkBatteryFonts(network_label_, battery_label_, theme_, text_color);

    const lv_color_t binding_bar_color = lv_color_white();
    if (binding_status_bar_ != nullptr) {
        lv_obj_set_style_text_color(binding_status_bar_, binding_bar_color, 0);
    }
    if (binding_title_label_ != nullptr) {
        lv_obj_set_style_text_color(binding_title_label_, binding_bar_color, 0);
    }
    if (binding_back_label_ != nullptr) {
        const lv_font_t* bf = theme_->large_icon_font() != nullptr && theme_->large_icon_font()->font() != nullptr
            ? theme_->large_icon_font()->font()
            : (theme_->icon_font() != nullptr ? theme_->icon_font()->font() : LV_FONT_DEFAULT);
        lv_obj_set_style_text_font(binding_back_label_, bf, 0);
        lv_obj_set_style_text_color(binding_back_label_, binding_bar_color, 0);
    }
    LvglUiApplyNetworkBatteryFonts(binding_network_label_, binding_battery_label_, theme_, binding_bar_color);

    if (content_area_ != nullptr) {
        lv_obj_set_style_bg_color(content_area_, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(content_area_, LV_OPA_COVER, 0);
    }

    UpdateMenuItems();
    if (IsTimeStylePopupVisible()) {
        SyncTimeStyleToggleButtons();
    }
    if (binding_caption_label_ != nullptr) {
        lv_obj_set_style_text_color(binding_caption_label_, lv_color_white(), 0);
    }

    const lv_color_t sub_bar = lv_color_white();
    const lv_font_t* sub_icon = theme_->large_icon_font() != nullptr && theme_->large_icon_font()->font() != nullptr
        ? theme_->large_icon_font()->font()
        : (theme_->icon_font() != nullptr ? theme_->icon_font()->font() : LV_FONT_DEFAULT);

    auto style_subpage_bar = [&](lv_obj_t* bar, lv_obj_t* title, lv_obj_t* back_lbl, lv_obj_t* net,
                                 lv_obj_t* bat) {
        if (bar != nullptr) {
            lv_obj_set_style_text_color(bar, sub_bar, 0);
        }
        if (title != nullptr) {
            lv_obj_set_style_text_color(title, sub_bar, 0);
        }
        if (back_lbl != nullptr) {
            lv_obj_set_style_text_font(back_lbl, sub_icon, 0);
            lv_obj_set_style_text_color(back_lbl, sub_bar, 0);
        }
        LvglUiApplyNetworkBatteryFonts(net, bat, theme_, sub_bar);
    };

    style_subpage_bar(vol_status_bar_, vol_title_label_, vol_back_label_, vol_network_label_,
                      vol_battery_label_);
    style_subpage_bar(bri_status_bar_, bri_title_label_, bri_back_label_, bri_network_label_,
                      bri_battery_label_);
    style_subpage_bar(ab_status_bar_, ab_title_label_, ab_back_label_, ab_network_label_,
                      ab_battery_label_);

    if (vol_section_label_ != nullptr) {
        lv_obj_set_style_text_font(vol_section_label_, theme_->text_font()->font(), 0);
        lv_obj_set_style_text_color(vol_section_label_, lv_color_white(), 0);
    }
    if (vol_low_icon_label_ != nullptr) {
        lv_obj_set_style_text_font(vol_low_icon_label_, sub_icon, 0);
        lv_obj_set_style_text_color(vol_low_icon_label_, lv_color_white(), 0);
    }
    if (vol_value_label_ != nullptr) {
        lv_obj_set_style_text_font(vol_value_label_, theme_->text_font()->font(), 0);
        lv_obj_set_style_text_color(vol_value_label_, lv_color_white(), 0);
    }
    if (vol_high_icon_label_ != nullptr) {
        lv_obj_set_style_text_font(vol_high_icon_label_, sub_icon, 0);
        lv_obj_set_style_text_color(vol_high_icon_label_, lv_color_white(), 0);
    }
    if (vol_hint_label_ != nullptr) {
        lv_obj_set_style_text_font(vol_hint_label_, theme_->text_font()->font(), 0);
        lv_obj_set_style_text_color(vol_hint_label_, lv_color_hex(0xAAAAAA), 0);
    }

    if (bri_section_label_ != nullptr) {
        lv_obj_set_style_text_font(bri_section_label_, theme_->text_font()->font(), 0);
        lv_obj_set_style_text_color(bri_section_label_, lv_color_white(), 0);
    }
    if (bri_low_icon_label_ != nullptr) {
        lv_obj_set_style_text_font(bri_low_icon_label_, sub_icon, 0);
        lv_obj_set_style_text_color(bri_low_icon_label_, lv_color_white(), 0);
    }
    if (bri_value_label_ != nullptr) {
        lv_obj_set_style_text_font(bri_value_label_, theme_->text_font()->font(), 0);
        lv_obj_set_style_text_color(bri_value_label_, lv_color_white(), 0);
    }
    if (bri_high_icon_label_ != nullptr) {
        lv_obj_set_style_text_font(bri_high_icon_label_, sub_icon, 0);
        lv_obj_set_style_text_color(bri_high_icon_label_, lv_color_white(), 0);
    }
    if (bri_hint_label_ != nullptr) {
        lv_obj_set_style_text_font(bri_hint_label_, theme_->text_font()->font(), 0);
        lv_obj_set_style_text_color(bri_hint_label_, lv_color_hex(0xAAAAAA), 0);
    }

    UpdateStatusBarLocked();
}

void SettingsPageUI::SetMenuItemCallback(int index, std::function<void()> callback) {
    if (index >= 0 && index < static_cast<int>(menu_items_.size())) {
        menu_items_[index].callback = callback;
    }
}

void SettingsPageUI::UpdateMenuItemText(int index, const char* text) {
    if (index < 0 || index >= static_cast<int>(menu_items_.size()) || !is_visible_) {
        return;
    }
    
    DisplayLockGuard lock(display_);
    
    if (index < static_cast<int>(menu_item_objects_.size())) {
        lv_obj_t* item = menu_item_objects_[index];
        lv_obj_t* text_label = lv_obj_get_child(item, 1);
        if (text_label != nullptr && lv_obj_check_type(text_label, &lv_label_class)) {
            lv_label_set_text(text_label, text);
        }
    }
    
    menu_items_[index].text = text;
}

void SettingsPageUI::UpdateMenuItemIcon(int index, const lv_image_dsc_t* icon_image) {
    if (index < 0 || index >= static_cast<int>(menu_items_.size()) || !is_visible_) {
        return;
    }
    
    DisplayLockGuard lock(display_);
    
    if (index < static_cast<int>(menu_item_objects_.size())) {
        lv_obj_t* item = menu_item_objects_[index];
        lv_obj_t* icon_obj = lv_obj_get_child(item, 0);
        if (icon_obj != nullptr && lv_obj_check_type(icon_obj, &lv_image_class)) {
            lv_image_set_src(icon_obj, icon_image);
            lv_obj_set_style_image_recolor(icon_obj, lv_color_white(), 0);
            lv_obj_set_style_image_recolor_opa(icon_obj, LV_OPA_COVER, 0);
        }
    }
    
    menu_items_[index].icon_image = icon_image;
}

void SettingsPageUI::ShowProcessingPopup(const char* text) {
    DisplayLockGuard lock(display_);
    if (reboot_popup_ == nullptr || reboot_label_ == nullptr) {
        return;
    }
    lv_label_set_text(reboot_label_, text);
    lv_obj_clear_flag(reboot_popup_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(reboot_popup_);
    lv_refr_now(nullptr);
}


void SettingsPageUI::AddMenuItem(const lv_image_dsc_t* icon_image, const char* icon_text,
                                 const char* text, lv_color_t icon_color, lv_color_t tile_bg_color,
                                 std::function<void()> callback) {
    MenuItem item;
    item.icon_image = icon_image;
    item.icon_text = icon_text;
    item.text = text;
    item.icon_color = icon_color;
    item.tile_bg_color = tile_bg_color;
    item.callback = callback;
    menu_items_.push_back(item);
}

void SettingsPageUI::ClearMenuItems() {
    menu_items_.clear();
}

void SettingsPageUI::InitializeMenuItems() {
    ClearMenuItems();

    AddMenuItem(nullptr, FONT_AWESOME_VOLUME_HIGH, "音量控制", lv_color_white(),
                lv_color_hex(0xFF9500), [this]() { ShowVolumePage(); });

    if (Board::GetInstance().GetBacklight() != nullptr) {
        AddMenuItem(nullptr, FONT_AWESOME_SUN, "亮度控制", lv_color_white(),
                    lv_color_hex(0xFFCC00), [this]() { ShowBrightnessPage(); });
    }

    AddMenuItem(nullptr, FONT_AWESOME_CLOCK, "时间样式", lv_color_white(),
                lv_color_hex(0x5856D6), [this]() { ShowTimeStylePopup(); });

    auto& board = Board::GetInstance();
    auto* dual_network_board = dynamic_cast<DualNetworkBoard*>(&board);
    if (dual_network_board != nullptr && dual_network_board->GetNetworkType() == NetworkType::WIFI) {
        AddMenuItem(nullptr, FONT_AWESOME_WIFI, "重新配置网络", lv_color_white(),
                    lv_color_hex(0x007AFF),
                    [this]() {
                        ShowProcessingPopup("正在为您设置");
                        Application::GetInstance().Schedule([]() {
                            auto& b = Board::GetInstance();
                            auto* dnb = dynamic_cast<DualNetworkBoard*>(&b);
                            if (dnb != nullptr) {
                                auto& current_board = dnb->GetCurrentBoard();
                                auto* wifi_board = dynamic_cast<WifiBoard*>(&current_board);
                                if (wifi_board != nullptr) {
                                    wifi_board->ResetWifiConfiguration();
                                }
                            }
                        });
                    });
    }

    AddMenuItem(nullptr, FONT_AWESOME_LINK, "设备绑定", lv_color_white(),
                lv_color_hex(0x34C759), [this]() { ShowBindingQrPopup(); });

    AddMenuItem(nullptr, FONT_AWESOME_CIRCLE_INFO, "关于设备", lv_color_white(),
                lv_color_hex(0xAF52DE), [this]() { ShowAboutDevicePage(); });
}

bool SettingsPageUI::OnVolumeUp() {
    if (!is_visible_) {
        return false;
    }
    if (IsBindingPopupVisible()) {
        return false;
    }
    if (IsVolumePageVisible() || IsBrightnessPageVisible()) {
        return true;
    }

    if (selected_index_ > 0) {
        SetSelectedIndex(selected_index_ - 1);
    } else {
        if (!menu_items_.empty()) {
            SetSelectedIndex(static_cast<int>(menu_items_.size()) - 1);
        }
    }
    return true;
}

bool SettingsPageUI::OnVolumeDown() {
    if (!is_visible_) {
        return false;
    }
    if (IsBindingPopupVisible()) {
        return false;
    }
    if (IsVolumePageVisible() || IsBrightnessPageVisible()) {
        return true;
    }

    if (selected_index_ < static_cast<int>(menu_items_.size()) - 1) {
        SetSelectedIndex(selected_index_ + 1);
    } else {
        SetSelectedIndex(0);
    }
    return true;
}

void SettingsPageUI::DismissBlockingPopups() {
    if (!is_visible_) {
        return;
    }
    DisplayLockGuard lock(display_);
    if (volume_page_ != nullptr && !lv_obj_has_flag(volume_page_, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_add_flag(volume_page_, LV_OBJ_FLAG_HIDDEN);
    }
    if (brightness_page_ != nullptr && !lv_obj_has_flag(brightness_page_, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_add_flag(brightness_page_, LV_OBJ_FLAG_HIDDEN);
    }
    if (about_page_ != nullptr && !lv_obj_has_flag(about_page_, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_add_flag(about_page_, LV_OBJ_FLAG_HIDDEN);
    }
    if (binding_page_ != nullptr && !lv_obj_has_flag(binding_page_, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_add_flag(binding_page_, LV_OBJ_FLAG_HIDDEN);
    }
    if (reboot_popup_ != nullptr && !lv_obj_has_flag(reboot_popup_, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_add_flag(reboot_popup_, LV_OBJ_FLAG_HIDDEN);
    }
    if (time_style_popup_ != nullptr && !lv_obj_has_flag(time_style_popup_, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_add_flag(time_style_popup_, LV_OBJ_FLAG_HIDDEN);
    }
}

void SettingsPageUI::RequestNavigateBack() {
    if (!is_visible_) {
        return;
    }
    OnSwipeRightNavigateBack();
}

void SettingsPageUI::OnSwipeRightNavigateBack() {
    if (!is_visible_) {
        return;
    }
    {
        DisplayLockGuard lock(display_);
        if (binding_page_ != nullptr && !lv_obj_has_flag(binding_page_, LV_OBJ_FLAG_HIDDEN)) {
            lv_obj_add_flag(binding_page_, LV_OBJ_FLAG_HIDDEN);
            return;
        }
        if (about_page_ != nullptr && !lv_obj_has_flag(about_page_, LV_OBJ_FLAG_HIDDEN)) {
            lv_obj_add_flag(about_page_, LV_OBJ_FLAG_HIDDEN);
            return;
        }
        if (volume_page_ != nullptr && !lv_obj_has_flag(volume_page_, LV_OBJ_FLAG_HIDDEN)) {
            lv_obj_add_flag(volume_page_, LV_OBJ_FLAG_HIDDEN);
            return;
        }
        if (brightness_page_ != nullptr && !lv_obj_has_flag(brightness_page_, LV_OBJ_FLAG_HIDDEN)) {
            lv_obj_add_flag(brightness_page_, LV_OBJ_FLAG_HIDDEN);
            return;
        }
        if (time_style_popup_ != nullptr && !lv_obj_has_flag(time_style_popup_, LV_OBJ_FLAG_HIDDEN)) {
            lv_obj_add_flag(time_style_popup_, LV_OBJ_FLAG_HIDDEN);
            return;
        }
    }
    DismissBlockingPopups();
    Hide();
}

void SettingsPageUI::BackButtonCallback(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    auto* ui = static_cast<SettingsPageUI*>(lv_event_get_user_data(e));
    if (ui == nullptr) {
        return;
    }
    if (ui->IsTimeStylePopupVisible()) {
        ui->HideTimeStylePopup();
        return;
    }
    if (ui->binding_page_ != nullptr && !lv_obj_has_flag(ui->binding_page_, LV_OBJ_FLAG_HIDDEN)) {
        ui->HideBindingQrPopup();
        return;
    }
    if (ui->volume_page_ != nullptr && !lv_obj_has_flag(ui->volume_page_, LV_OBJ_FLAG_HIDDEN)) {
        ui->HideVolumePage();
        return;
    }
    if (ui->brightness_page_ != nullptr && !lv_obj_has_flag(ui->brightness_page_, LV_OBJ_FLAG_HIDDEN)) {
        ui->HideBrightnessPage();
        return;
    }
    if (ui->about_page_ != nullptr && !lv_obj_has_flag(ui->about_page_, LV_OBJ_FLAG_HIDDEN)) {
        ui->HideAboutDevicePage();
        return;
    }
    ui->RequestNavigateBack();
}

void SettingsPageUI::ConfirmSelectedItem() {
    if (selected_index_ < 0 || selected_index_ >= static_cast<int>(menu_items_.size())) {
        return;
    }

    auto& item = menu_items_[selected_index_];
    if (item.callback) {
        item.callback();
    }
}

void SettingsPageUI::MenuItemClickCallback(lv_event_t* e) {
    const lv_event_code_t code = lv_event_get_code(e);
    if (code != LV_EVENT_PRESSED) {
        return;
    }
    auto* ui = static_cast<SettingsPageUI*>(lv_event_get_user_data(e));
    if (ui == nullptr) {
        return;
    }

    lv_obj_t* target = static_cast<lv_obj_t*>(lv_event_get_target(e));
    if (target == nullptr) {
        return;
    }

    const bool about_visible =
        (ui->about_page_ != nullptr) && !lv_obj_has_flag(ui->about_page_, LV_OBJ_FLAG_HIDDEN);
    const bool processing_visible =
        (ui->reboot_popup_ != nullptr) && !lv_obj_has_flag(ui->reboot_popup_, LV_OBJ_FLAG_HIDDEN);
    const bool time_style_visible =
        (ui->time_style_popup_ != nullptr) && !lv_obj_has_flag(ui->time_style_popup_, LV_OBJ_FLAG_HIDDEN);
    if (about_visible || processing_visible || time_style_visible) {
        if (about_visible) {
            ui->HideAboutDevicePage();
        }
        if (processing_visible && ui->reboot_popup_ != nullptr) {
            lv_obj_add_flag(ui->reboot_popup_, LV_OBJ_FLAG_HIDDEN);
        }
        if (time_style_visible) {
            ui->HideTimeStylePopup();
        }
        return;
    }

    // Prefer coordinate-based hit testing to tolerate touch coordinate jitter.
    // If no row matches by coordinate, fallback to target/ancestor matching.
    int hit_index = -1;
    lv_indev_t* indev = lv_indev_active();
    if (indev != nullptr && !ui->menu_item_objects_.empty()) {
        lv_point_t p;
        lv_indev_get_point(indev, &p);
        constexpr lv_coord_t kHitExpandPx = 14;
        for (int i = 0; i < static_cast<int>(ui->menu_item_objects_.size()); ++i) {
            lv_obj_t* row = ui->menu_item_objects_[i];
            if (row == nullptr || !lv_obj_is_valid(row)) {
                continue;
            }
            lv_area_t a;
            lv_obj_get_coords(row, &a);
            a.x1 -= kHitExpandPx;
            a.x2 += kHitExpandPx;
            a.y1 -= kHitExpandPx;
            a.y2 += kHitExpandPx;
            if (p.x >= a.x1 && p.x <= a.x2 && p.y >= a.y1 && p.y <= a.y2) {
                hit_index = i;
                break;
            }
        }
    }

    // Find index of clicked item
    for (int i = 0; i < static_cast<int>(ui->menu_item_objects_.size()); ++i) {
        if (hit_index >= 0 && i != hit_index) {
            continue;
        }
        // Click might land on a child (label/image). Walk ancestors to find the menu item container.
        lv_obj_t* cur = target;
        while (cur != nullptr) {
            if (cur == ui->menu_item_objects_[i]) {
                const int64_t now_us = esp_timer_get_time();
                const bool same_index = (ui->last_tap_menu_index_ == i);
                const int64_t dt_us = now_us - ui->last_tap_menu_time_us_;

                // First tap highlights, second tap confirms selected action.
                if (ui->GetSelectedIndex() != i) {
                    ui->SetSelectedIndex(i);
                    ui->last_tap_menu_index_ = i;
                    ui->last_tap_menu_time_us_ = now_us;
                } else {
                    // Debounce duplicated touch events from one physical tap.
                    // Require a short gap before treating it as the second tap.
                    constexpr int64_t kMinSecondTapGapUs = 220 * 1000;
                    if (!same_index || dt_us < kMinSecondTapGapUs) {
                        ui->last_tap_menu_index_ = i;
                        ui->last_tap_menu_time_us_ = now_us;
                        return;
                    }
                    ui->ConfirmSelectedItem();
                    ui->last_tap_menu_index_ = -1;
                    ui->last_tap_menu_time_us_ = 0;
                }
                return;
            }
            cur = lv_obj_get_parent(cur);
        }
    }

    // If target-chain matching failed but coordinate hit exists, still accept it.
    if (hit_index >= 0 && hit_index < static_cast<int>(ui->menu_item_objects_.size())) {
        const int64_t now_us = esp_timer_get_time();
        const bool same_index = (ui->last_tap_menu_index_ == hit_index);
        const int64_t dt_us = now_us - ui->last_tap_menu_time_us_;

        if (ui->GetSelectedIndex() != hit_index) {
            ui->SetSelectedIndex(hit_index);
            ui->last_tap_menu_index_ = hit_index;
            ui->last_tap_menu_time_us_ = now_us;
        } else {
            constexpr int64_t kMinSecondTapGapUs = 260 * 1000;
            if (!same_index || dt_us < kMinSecondTapGapUs) {
                ui->last_tap_menu_index_ = hit_index;
                ui->last_tap_menu_time_us_ = now_us;
                return;
            }
            ui->ConfirmSelectedItem();
            ui->last_tap_menu_index_ = -1;
            ui->last_tap_menu_time_us_ = 0;
        }
    }
}

void SettingsPageUI::CreateUI() {
    if (theme_ == nullptr) {
        theme_ = static_cast<LvglTheme*>(display_->GetTheme());
    }
    
    if (theme_ == nullptr) {
        ESP_LOGE(TAG, "Theme is null, cannot create UI");
        return;
    }
    
    auto text_font = theme_->text_font()->font();
    auto icon_font = theme_->icon_font()->font();
    auto large_icon_font = theme_->large_icon_font()->font();
    
    screen_ = lv_screen_active();
    
    container_ = lv_obj_create(screen_);
    lv_obj_set_size(container_, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_style_radius(container_, 0, 0);
    lv_obj_set_style_pad_all(container_, 0, 0);
    lv_obj_set_style_border_width(container_, 0, 0);
    lv_obj_set_style_bg_opa(container_, LV_OPA_COVER, 0);
    lv_obj_clear_flag(container_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(container_, 0, 0);
    lv_obj_move_background(container_);
    lv_obj_add_flag(container_, LV_OBJ_FLAG_CLICKABLE);

    // If any popup is visible, clicking anywhere on the container hides it,
    // so the list becomes clickable again.
    lv_obj_add_event_cb(
        container_,
        [](lv_event_t* e) {
            auto* ui = static_cast<SettingsPageUI*>(lv_event_get_user_data(e));
            if (ui == nullptr) {
                return;
            }
            lv_obj_t* target = static_cast<lv_obj_t*>(lv_event_get_target(e));

            const bool about_visible =
                (ui->about_page_ != nullptr) && !lv_obj_has_flag(ui->about_page_, LV_OBJ_FLAG_HIDDEN);
            const bool processing_visible =
                (ui->reboot_popup_ != nullptr) && !lv_obj_has_flag(ui->reboot_popup_, LV_OBJ_FLAG_HIDDEN);
            const bool time_style_visible =
                (ui->time_style_popup_ != nullptr) && !lv_obj_has_flag(ui->time_style_popup_, LV_OBJ_FLAG_HIDDEN);
            if (!(about_visible || processing_visible || time_style_visible)) {
                return;
            }
            // 事件从 about / 弹层子控件向上冒泡到 container 时不可关闭，否则会一点击列表就关掉关于页（界面全黑）
            if (about_visible && ui->about_page_ != nullptr && ObjIsDescendantOf(target, ui->about_page_)) {
                return;
            }
            if (processing_visible && ui->reboot_popup_ != nullptr &&
                ObjIsDescendantOf(target, ui->reboot_popup_)) {
                return;
            }
            if (time_style_visible && ui->time_style_popup_ != nullptr &&
                ObjIsDescendantOf(target, ui->time_style_popup_)) {
                return;
            }
            if (about_visible) {
                ui->HideAboutDevicePage();
            }
            if (processing_visible && ui->reboot_popup_ != nullptr) {
                lv_obj_add_flag(ui->reboot_popup_, LV_OBJ_FLAG_HIDDEN);
            }
            if (time_style_visible) {
                ui->HideTimeStylePopup();
            }
        },
        LV_EVENT_PRESSED,
        this);
    lv_obj_add_event_cb(
        container_,
        [](lv_event_t* e) {
            auto* ui = static_cast<SettingsPageUI*>(lv_event_get_user_data(e));
            if (ui == nullptr) {
                return;
            }
            lv_obj_t* target = static_cast<lv_obj_t*>(lv_event_get_target(e));

            const bool about_visible =
                (ui->about_page_ != nullptr) && !lv_obj_has_flag(ui->about_page_, LV_OBJ_FLAG_HIDDEN);
            const bool processing_visible =
                (ui->reboot_popup_ != nullptr) && !lv_obj_has_flag(ui->reboot_popup_, LV_OBJ_FLAG_HIDDEN);
            const bool time_style_visible =
                (ui->time_style_popup_ != nullptr) && !lv_obj_has_flag(ui->time_style_popup_, LV_OBJ_FLAG_HIDDEN);
            if (!(about_visible || processing_visible || time_style_visible)) {
                return;
            }
            if (about_visible && ui->about_page_ != nullptr && ObjIsDescendantOf(target, ui->about_page_)) {
                return;
            }
            if (processing_visible && ui->reboot_popup_ != nullptr &&
                ObjIsDescendantOf(target, ui->reboot_popup_)) {
                return;
            }
            if (time_style_visible && ui->time_style_popup_ != nullptr &&
                ObjIsDescendantOf(target, ui->time_style_popup_)) {
                return;
            }
            if (about_visible) {
                ui->HideAboutDevicePage();
            }
            if (processing_visible && ui->reboot_popup_ != nullptr) {
                lv_obj_add_flag(ui->reboot_popup_, LV_OBJ_FLAG_HIDDEN);
            }
            if (time_style_visible) {
                ui->HideTimeStylePopup();
            }
        },
        LV_EVENT_CLICKED,
        this);
    
    if (theme_->background_image() != nullptr) {
        lv_obj_set_style_bg_image_src(container_, theme_->background_image()->image_dsc(), 0);
    } else {
        lv_obj_set_style_bg_color(container_, theme_->background_color(), 0);
    }
    
    status_bar_ = lv_obj_create(container_);
    lv_obj_set_size(status_bar_, LV_HOR_RES, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(status_bar_, 0, 0);
    lv_obj_set_style_bg_opa(status_bar_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(status_bar_, 0, 0);
    lv_obj_set_style_text_color(status_bar_, theme_->text_color(), 0);
    lv_obj_set_flex_flow(status_bar_, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_all(status_bar_, 0, 0);
    lv_obj_set_style_border_width(status_bar_, 0, 0);
    lv_obj_set_style_pad_column(status_bar_, 0, 0);
    lv_obj_set_style_pad_top(status_bar_, 6, 0);
    lv_obj_set_style_pad_bottom(status_bar_, 6, 0);
    lv_obj_set_style_pad_left(status_bar_, 8, 0);
    lv_obj_set_style_pad_right(status_bar_, 8, 0);
    lv_obj_set_flex_align(status_bar_, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(status_bar_, LV_OBJ_FLAG_SCROLLABLE);

    const lv_font_t* back_icon_font =
        large_icon_font != nullptr ? large_icon_font : icon_font;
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

    title_label_ = lv_label_create(status_bar_);
    lv_obj_set_flex_grow(title_label_, 1);
    lv_obj_set_style_text_align(title_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(title_label_, theme_->text_color(), 0);
    lv_obj_set_style_text_font(title_label_, text_font, 0);
    lv_label_set_text(title_label_, "系统设置");

    network_label_ = lv_label_create(status_bar_);
    lv_label_set_text(network_label_, "");

    battery_label_ = lv_label_create(status_bar_);
    lv_label_set_text(battery_label_, "");
    lv_obj_set_style_margin_left(battery_label_, 14, 0);

    LvglUiApplyNetworkBatteryFonts(network_label_, battery_label_, theme_, theme_->text_color());

    lv_obj_update_layout(container_);
    const lv_coord_t status_bar_height = lv_obj_get_height(status_bar_);

    content_area_ = lv_obj_create(container_);
    lv_obj_set_size(content_area_, LV_HOR_RES, LV_VER_RES - status_bar_height);
    lv_obj_set_y(content_area_, status_bar_height);
    lv_obj_set_style_radius(content_area_, 0, 0);
    lv_obj_set_style_pad_all(content_area_, 0, 0);
    lv_obj_set_style_border_width(content_area_, 0, 0);
    lv_obj_set_style_bg_color(content_area_, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(content_area_, LV_OPA_COVER, 0);
    lv_obj_set_flex_flow(content_area_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(content_area_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
    lv_obj_clear_flag(content_area_, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* menu_wrap = lv_obj_create(content_area_);
    lv_obj_set_width(menu_wrap, LV_PCT(100));
    lv_obj_set_flex_grow(menu_wrap, 1);
    lv_obj_set_flex_flow(menu_wrap, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(menu_wrap, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_margin_top(menu_wrap, 0, 0);
    lv_obj_set_style_bg_opa(menu_wrap, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(menu_wrap, 0, 0);
    lv_obj_set_style_pad_all(menu_wrap, 0, 0);
    lv_obj_clear_flag(menu_wrap, LV_OBJ_FLAG_SCROLLABLE);

    menu_container_ = lv_obj_create(menu_wrap);
    lv_obj_set_flex_grow(menu_container_, 1);
    lv_obj_set_style_radius(menu_container_, 0, 0);
    lv_obj_set_style_pad_all(menu_container_, 0, 0);
    lv_obj_set_style_border_width(menu_container_, 0, 0);
    lv_obj_set_style_bg_opa(menu_container_, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(menu_container_, LV_FLEX_FLOW_ROW_WRAP);
    // ROW_WRAP：cross 用 START 避免整块菜单在 content 区内垂直居中，与状态栏间隔过大
    lv_obj_set_flex_align(menu_container_, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_column(menu_container_, 12, 0);
    lv_obj_set_style_pad_row(menu_container_, 12, 0);
    lv_obj_set_style_pad_top(menu_container_, 2, 0);
    lv_obj_set_style_pad_bottom(menu_container_, 12, 0);
    lv_obj_add_flag(menu_container_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(menu_container_, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(menu_container_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(menu_container_, LV_OBJ_FLAG_GESTURE_BUBBLE);

    // 时间样式：大屏预览使用与时钟桌面相同的 time_font（display/time_font/time_font.c）
    time_style_popup_ = lv_obj_create(container_);
    lv_obj_set_size(time_style_popup_, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_pos(time_style_popup_, 0, 0);
    lv_obj_set_style_bg_color(time_style_popup_, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(time_style_popup_, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(time_style_popup_, 0, 0);
    lv_obj_set_style_border_width(time_style_popup_, 0, 0);
    lv_obj_set_flex_flow(time_style_popup_, LV_FLEX_FLOW_COLUMN);
    lv_obj_add_flag(time_style_popup_, LV_OBJ_FLAG_HIDDEN);

    {
        lv_obj_t* ts_bar = lv_obj_create(time_style_popup_);
        lv_obj_set_width(ts_bar, LV_PCT(100));
        lv_obj_set_height(ts_bar, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(ts_bar, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(ts_bar, 0, 0);
        lv_obj_set_style_pad_left(ts_bar, 8, 0);
        lv_obj_set_style_pad_right(ts_bar, 8, 0);
        lv_obj_set_style_pad_top(ts_bar, 6, 0);
        lv_obj_set_style_pad_bottom(ts_bar, 6, 0);
        lv_obj_set_flex_flow(ts_bar, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(ts_bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

        lv_obj_t* ts_back = lv_btn_create(ts_bar);
        lv_obj_set_size(ts_back, 56, 44);
        lv_obj_set_style_bg_opa(ts_back, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(ts_back, 0, 0);
        lv_obj_add_event_cb(
            ts_back,
            [](lv_event_t* e) {
                if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
                    return;
                }
                auto* ui = static_cast<SettingsPageUI*>(lv_event_get_user_data(e));
                if (ui != nullptr) {
                    ui->HideTimeStylePopup();
                }
            },
            LV_EVENT_CLICKED,
            this);
        lv_obj_t* ts_back_lbl = lv_label_create(ts_back);
        lv_obj_set_style_text_font(ts_back_lbl,
                                   large_icon_font != nullptr ? large_icon_font : icon_font, 0);
        lv_label_set_text(ts_back_lbl, FONT_AWESOME_ANGLE_LEFT);
        lv_obj_set_style_text_color(ts_back_lbl, lv_color_white(), 0);
        lv_obj_center(ts_back_lbl);

        lv_obj_t* ts_title = lv_label_create(ts_bar);
        lv_obj_set_flex_grow(ts_title, 1);
        lv_obj_set_style_text_align(ts_title, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(ts_title, text_font, 0);
        lv_obj_set_style_text_color(ts_title, lv_color_white(), 0);
        lv_label_set_text(ts_title, "时间样式");

        lv_obj_t* ts_ph = lv_obj_create(ts_bar);
        lv_obj_set_size(ts_ph, 56, 44);
        lv_obj_set_style_bg_opa(ts_ph, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(ts_ph, 0, 0);
    }

    lv_obj_t* ts_center = lv_obj_create(time_style_popup_);
    lv_obj_set_width(ts_center, LV_PCT(100));
    lv_obj_set_flex_grow(ts_center, 1);
    lv_obj_set_flex_flow(ts_center, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(ts_center, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(ts_center, 24, 0);
    lv_obj_set_style_bg_opa(ts_center, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(ts_center, 0, 0);
    lv_obj_add_flag(ts_center, LV_OBJ_FLAG_EVENT_BUBBLE);

    time_preview_label_ = lv_label_create(ts_center);
    lv_obj_set_style_text_font(time_preview_label_, &time_font, 0);
    lv_obj_set_style_text_color(time_preview_label_, lv_color_white(), 0);
    lv_label_set_text(time_preview_label_, "--:--");

    lv_obj_t* btn_row = lv_obj_create(ts_center);
    lv_obj_set_width(btn_row, LV_PCT(88));
    lv_obj_set_height(btn_row, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(btn_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(btn_row, 12, 0);
    lv_obj_set_flex_align(btn_row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_opa(btn_row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(btn_row, 0, 0);

    time_btn_24h_ = lv_btn_create(btn_row);
    lv_obj_set_flex_grow(time_btn_24h_, 1);
    lv_obj_set_height(time_btn_24h_, 44);
    lv_obj_set_style_radius(time_btn_24h_, 22, 0);
    lv_obj_add_event_cb(time_btn_24h_, TimeStylePick24, LV_EVENT_CLICKED, this);
    lv_obj_t* l24 = lv_label_create(time_btn_24h_);
    lv_obj_set_style_text_font(l24, text_font, 0);
    lv_label_set_text(l24, "24小时制");
    lv_obj_center(l24);

    time_btn_12h_ = lv_btn_create(btn_row);
    lv_obj_set_flex_grow(time_btn_12h_, 1);
    lv_obj_set_height(time_btn_12h_, 44);
    lv_obj_set_style_radius(time_btn_12h_, 22, 0);
    lv_obj_add_event_cb(time_btn_12h_, TimeStylePick12, LV_EVENT_CLICKED, this);
    lv_obj_t* l12 = lv_label_create(time_btn_12h_);
    lv_obj_set_style_text_font(l12, text_font, 0);
    lv_label_set_text(l12, "12小时制");
    lv_obj_center(l12);

    SyncTimeStyleToggleButtons();

    reboot_popup_ = lv_obj_create(container_);
    lv_obj_set_size(reboot_popup_, LV_PCT(80), 70);
    lv_obj_align(reboot_popup_, LV_ALIGN_BOTTOM_MID, 0, -12);
    lv_obj_set_style_radius(reboot_popup_, 12, 0);
    lv_obj_set_style_bg_opa(reboot_popup_, LV_OPA_80, 0);
    lv_obj_set_style_bg_color(reboot_popup_, lv_color_black(), 0);
    lv_obj_set_style_border_width(reboot_popup_, 0, 0);
    lv_obj_set_style_pad_all(reboot_popup_, 12, 0);
    reboot_label_ = lv_label_create(reboot_popup_);
    lv_obj_set_style_text_color(reboot_label_, lv_color_white(), 0);
    lv_obj_set_style_text_font(reboot_label_, text_font, 0);
    lv_label_set_text(reboot_label_, "正在为您设置");
    lv_obj_center(reboot_label_);
    lv_obj_add_flag(reboot_popup_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(reboot_popup_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(reboot_popup_, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_flag(reboot_popup_, LV_OBJ_FLAG_GESTURE_BUBBLE);

    // 设备绑定：全屏页（顶栏 + 左二维码角标/光晕 + 右文案）
    binding_page_ = lv_obj_create(container_);
    lv_obj_set_size(binding_page_, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_pos(binding_page_, 0, 0);
    lv_obj_set_style_bg_opa(binding_page_, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(binding_page_, lv_color_black(), 0);
    lv_obj_set_style_border_width(binding_page_, 0, 0);
    lv_obj_set_style_pad_all(binding_page_, 0, 0);
    lv_obj_set_flex_flow(binding_page_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(binding_page_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_add_flag(binding_page_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(binding_page_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(binding_page_, LV_OBJ_FLAG_GESTURE_BUBBLE);

    binding_status_bar_ = lv_obj_create(binding_page_);
    lv_obj_set_width(binding_status_bar_, LV_HOR_RES);
    lv_obj_set_height(binding_status_bar_, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(binding_status_bar_, 0, 0);
    lv_obj_set_style_bg_opa(binding_status_bar_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(binding_status_bar_, 0, 0);
    lv_obj_set_style_text_color(binding_status_bar_, lv_color_white(), 0);
    lv_obj_set_flex_flow(binding_status_bar_, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_top(binding_status_bar_, 6, 0);
    lv_obj_set_style_pad_bottom(binding_status_bar_, 6, 0);
    lv_obj_set_style_pad_left(binding_status_bar_, 8, 0);
    lv_obj_set_style_pad_right(binding_status_bar_, 8, 0);
    lv_obj_set_flex_align(binding_status_bar_, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(binding_status_bar_, LV_OBJ_FLAG_SCROLLABLE);

    {
        const lv_font_t* bif = large_icon_font != nullptr ? large_icon_font : icon_font;
        binding_back_btn_ = lv_btn_create(binding_status_bar_);
        lv_obj_set_size(binding_back_btn_, 64, 48);
        lv_obj_set_style_bg_opa(binding_back_btn_, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(binding_back_btn_, 0, 0);
        lv_obj_set_style_shadow_width(binding_back_btn_, 0, 0);
        lv_obj_set_style_pad_all(binding_back_btn_, 0, 0);
        lv_obj_add_event_cb(binding_back_btn_, BindingBackButtonCallback, LV_EVENT_CLICKED, this);
        binding_back_label_ = lv_label_create(binding_back_btn_);
        lv_obj_set_style_text_font(binding_back_label_, bif, 0);
        lv_label_set_text(binding_back_label_, FONT_AWESOME_ANGLE_LEFT);
        lv_obj_set_style_text_color(binding_back_label_, lv_color_white(), 0);
        lv_obj_center(binding_back_label_);
    }

    binding_title_label_ = lv_label_create(binding_status_bar_);
    lv_obj_set_flex_grow(binding_title_label_, 1);
    lv_obj_set_style_text_align(binding_title_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(binding_title_label_, lv_color_white(), 0);
    lv_obj_set_style_text_font(binding_title_label_, text_font, 0);
    lv_label_set_text(binding_title_label_, "设备绑定");

    binding_network_label_ = lv_label_create(binding_status_bar_);
    lv_label_set_text(binding_network_label_, "");

    binding_battery_label_ = lv_label_create(binding_status_bar_);
    lv_label_set_text(binding_battery_label_, "");
    lv_obj_set_style_margin_left(binding_battery_label_, 14, 0);
    LvglUiApplyNetworkBatteryFonts(binding_network_label_, binding_battery_label_, theme_, lv_color_white());

    binding_body_ = lv_obj_create(binding_page_);
    lv_obj_set_width(binding_body_, LV_HOR_RES);
    lv_obj_set_flex_grow(binding_body_, 1);
    lv_obj_set_style_bg_opa(binding_body_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(binding_body_, 0, 0);
    lv_obj_set_style_pad_all(binding_body_, 0, 0);
    lv_obj_set_style_pad_top(binding_body_, 8, 0);
    lv_obj_set_style_pad_bottom(binding_body_, 16, 0);
    lv_obj_set_style_pad_left(binding_body_, 20, 0);
    lv_obj_set_style_pad_right(binding_body_, 20, 0);
    lv_obj_set_flex_flow(binding_body_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(binding_body_, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(binding_body_, 20, 0);
    lv_obj_clear_flag(binding_body_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(binding_body_, LV_OBJ_FLAG_GESTURE_BUBBLE);

    const lv_coord_t qr_side =
        (LV_HOR_RES < LV_VER_RES) ? (lv_coord_t)(LV_HOR_RES * 38 / 100) : (lv_coord_t)(LV_VER_RES * 42 / 100);
    constexpr lv_coord_t kQrInset = 12;
    const lv_coord_t Wwrap = qr_side + 2 * kQrInset;
    const lv_color_t kScanGreen = lv_color_hex(0x32F95A);

    binding_qr_wrap_ = lv_obj_create(binding_body_);
    lv_obj_set_size(binding_qr_wrap_, Wwrap, Wwrap);
    lv_obj_set_style_bg_opa(binding_qr_wrap_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(binding_qr_wrap_, 0, 0);
    lv_obj_set_style_pad_all(binding_qr_wrap_, 0, 0);
    lv_obj_set_style_radius(binding_qr_wrap_, 4, 0);
    lv_obj_set_style_shadow_width(binding_qr_wrap_, 32, 0);
    lv_obj_set_style_shadow_color(binding_qr_wrap_, lv_color_hex(0x1ECC4A), 0);
    lv_obj_set_style_shadow_opa(binding_qr_wrap_, LV_OPA_50, 0);
    lv_obj_set_style_shadow_ofs_x(binding_qr_wrap_, 0, 0);
    lv_obj_set_style_shadow_ofs_y(binding_qr_wrap_, 0, 0);
    lv_obj_clear_flag(binding_qr_wrap_, LV_OBJ_FLAG_SCROLLABLE);

    binding_qr_img_ = lv_image_create(binding_qr_wrap_);
    lv_image_set_src(binding_qr_img_, &qrcode);
    lv_obj_set_size(binding_qr_img_, qr_side, qr_side);
    lv_obj_align(binding_qr_img_, LV_ALIGN_CENTER, 0, 0);

    const lv_coord_t ins = (Wwrap - qr_side) / 2;
    constexpr lv_coord_t kBracketD = 6;
    constexpr lv_coord_t kLeg = 22;
    constexpr lv_coord_t kTh = 4;
    auto add_scan_bar = [&](lv_coord_t x, lv_coord_t y, lv_coord_t w, lv_coord_t h) {
        lv_obj_t* o = lv_obj_create(binding_qr_wrap_);
        lv_obj_set_size(o, w, h);
        lv_obj_set_pos(o, x, y);
        lv_obj_set_style_bg_color(o, kScanGreen, 0);
        lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(o, 0, 0);
        lv_obj_set_style_pad_all(o, 0, 0);
        lv_obj_set_style_radius(o, 0, 0);
        lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    };
    add_scan_bar(ins - kBracketD, ins - kBracketD, kLeg, kTh);
    add_scan_bar(ins - kBracketD, ins - kBracketD, kTh, kLeg);
    add_scan_bar(ins + qr_side + kBracketD - kLeg, ins - kBracketD, kLeg, kTh);
    add_scan_bar(ins + qr_side + kBracketD - kTh, ins - kBracketD, kTh, kLeg);
    add_scan_bar(ins + qr_side + kBracketD - kLeg, ins + qr_side + kBracketD - kTh, kLeg, kTh);
    add_scan_bar(ins + qr_side + kBracketD - kTh, ins + qr_side + kBracketD - kLeg, kTh, kLeg);
    add_scan_bar(ins - kBracketD, ins + qr_side + kBracketD - kTh, kLeg, kTh);
    add_scan_bar(ins - kBracketD, ins + qr_side + kBracketD - kLeg, kTh, kLeg);

    binding_caption_label_ = lv_label_create(binding_body_);
    lv_obj_set_style_text_color(binding_caption_label_, lv_color_white(), 0);
    lv_obj_set_style_text_font(binding_caption_label_, text_font, 0);
    lv_obj_set_style_text_align(binding_caption_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_line_space(binding_caption_label_, 6, 0);
    lv_label_set_long_mode(binding_caption_label_, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(binding_caption_label_, LV_PCT(86));
    lv_label_set_text(binding_caption_label_, "");

    const lv_font_t* subpage_icon_font = (large_icon_font != nullptr) ? large_icon_font : icon_font;

    // 系统音量（全屏）
    volume_page_ = lv_obj_create(container_);
    lv_obj_set_size(volume_page_, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_pos(volume_page_, 0, 0);
    lv_obj_set_style_bg_opa(volume_page_, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(volume_page_, lv_color_black(), 0);
    lv_obj_set_style_border_width(volume_page_, 0, 0);
    lv_obj_set_style_pad_all(volume_page_, 0, 0);
    lv_obj_set_flex_flow(volume_page_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(volume_page_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(volume_page_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(volume_page_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(volume_page_, LV_OBJ_FLAG_GESTURE_BUBBLE);

    vol_status_bar_ = lv_obj_create(volume_page_);
    lv_obj_set_width(vol_status_bar_, LV_HOR_RES);
    lv_obj_set_height(vol_status_bar_, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(vol_status_bar_, 0, 0);
    lv_obj_set_style_bg_opa(vol_status_bar_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(vol_status_bar_, 0, 0);
    lv_obj_set_style_text_color(vol_status_bar_, lv_color_white(), 0);
    lv_obj_set_flex_flow(vol_status_bar_, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_top(vol_status_bar_, 6, 0);
    lv_obj_set_style_pad_bottom(vol_status_bar_, 6, 0);
    lv_obj_set_style_pad_left(vol_status_bar_, 8, 0);
    lv_obj_set_style_pad_right(vol_status_bar_, 8, 0);
    lv_obj_set_flex_align(vol_status_bar_, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(vol_status_bar_, LV_OBJ_FLAG_SCROLLABLE);

    {
        const lv_font_t* bif = subpage_icon_font;
        vol_back_btn_ = lv_btn_create(vol_status_bar_);
        lv_obj_set_size(vol_back_btn_, 64, 48);
        lv_obj_set_style_bg_opa(vol_back_btn_, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(vol_back_btn_, 0, 0);
        lv_obj_set_style_shadow_width(vol_back_btn_, 0, 0);
        lv_obj_set_style_pad_all(vol_back_btn_, 0, 0);
        lv_obj_add_event_cb(vol_back_btn_, VolumeBackButtonCallback, LV_EVENT_CLICKED, this);
        vol_back_label_ = lv_label_create(vol_back_btn_);
        lv_obj_set_style_text_font(vol_back_label_, bif, 0);
        lv_label_set_text(vol_back_label_, FONT_AWESOME_ANGLE_LEFT);
        lv_obj_set_style_text_color(vol_back_label_, lv_color_white(), 0);
        lv_obj_center(vol_back_label_);
    }

    vol_title_label_ = lv_label_create(vol_status_bar_);
    lv_obj_set_flex_grow(vol_title_label_, 1);
    lv_obj_set_style_text_align(vol_title_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(vol_title_label_, lv_color_white(), 0);
    lv_obj_set_style_text_font(vol_title_label_, text_font, 0);
    lv_label_set_text(vol_title_label_, "系统音量");

    vol_network_label_ = lv_label_create(vol_status_bar_);
    lv_label_set_text(vol_network_label_, "");

    vol_battery_label_ = lv_label_create(vol_status_bar_);
    lv_label_set_text(vol_battery_label_, "");
    lv_obj_set_style_margin_left(vol_battery_label_, 14, 0);
    LvglUiApplyNetworkBatteryFonts(vol_network_label_, vol_battery_label_, theme_, lv_color_white());

    vol_body_ = lv_obj_create(volume_page_);
    lv_obj_set_width(vol_body_, LV_HOR_RES);
    lv_obj_set_flex_grow(vol_body_, 1);
    lv_obj_set_style_bg_opa(vol_body_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(vol_body_, 0, 0);
    lv_obj_set_style_pad_top(vol_body_, 4, 0);
    lv_obj_set_style_pad_bottom(vol_body_, 24, 0);
    lv_obj_set_flex_flow(vol_body_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(vol_body_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(vol_body_, 16, 0);
    lv_obj_clear_flag(vol_body_, LV_OBJ_FLAG_SCROLLABLE);

    vol_section_label_ = lv_label_create(vol_body_);
    lv_obj_set_style_text_font(vol_section_label_, text_font, 0);
    lv_obj_set_style_text_color(vol_section_label_, lv_color_white(), 0);
    lv_obj_set_style_text_align(vol_section_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(vol_section_label_, "系统音量");
    lv_obj_set_width(vol_section_label_, LV_PCT(88));

    {
        lv_obj_t* row = lv_obj_create(vol_body_);
        lv_obj_set_width(row, LV_PCT(88));
        lv_obj_set_height(row, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_pad_all(row, 0, 0);
        lv_obj_set_style_pad_column(row, 8, 0);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);

        vol_low_icon_label_ = lv_label_create(row);
        lv_obj_set_style_text_font(vol_low_icon_label_, subpage_icon_font, 0);
        lv_obj_set_style_text_color(vol_low_icon_label_, lv_color_white(), 0);
        lv_label_set_text(vol_low_icon_label_, FONT_AWESOME_VOLUME_LOW);
        lv_obj_add_flag(vol_low_icon_label_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(vol_low_icon_label_, LV_OBJ_FLAG_PRESS_LOCK);
        lv_obj_add_event_cb(vol_low_icon_label_, VolumeIconDecClick, LV_EVENT_CLICKED, this);

        vol_value_label_ = lv_label_create(row);
        lv_obj_set_style_text_font(vol_value_label_, text_font, 0);
        lv_obj_set_style_text_color(vol_value_label_, lv_color_white(), 0);
        lv_label_set_text(vol_value_label_, "0");

        vol_slider_ = lv_slider_create(row);
        lv_obj_set_flex_grow(vol_slider_, 1);
        lv_slider_set_mode(vol_slider_, LV_SLIDER_MODE_NORMAL);
        lv_slider_set_range(vol_slider_, 0, kVolBriUiMax);
        StyleCapsuleSlider(vol_slider_);
        lv_obj_add_event_cb(vol_slider_, VolumePageSliderCb, LV_EVENT_VALUE_CHANGED, this);
        lv_obj_add_event_cb(vol_slider_, VolumePageSliderCb, LV_EVENT_RELEASED, this);

        vol_high_icon_label_ = lv_label_create(row);
        lv_obj_set_style_text_font(vol_high_icon_label_, subpage_icon_font, 0);
        lv_obj_set_style_text_color(vol_high_icon_label_, lv_color_white(), 0);
        lv_label_set_text(vol_high_icon_label_, FONT_AWESOME_VOLUME_HIGH);
        lv_obj_add_flag(vol_high_icon_label_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(vol_high_icon_label_, LV_OBJ_FLAG_PRESS_LOCK);
        lv_obj_add_event_cb(vol_high_icon_label_, VolumeIconIncClick, LV_EVENT_CLICKED, this);
    }

    vol_hint_label_ = lv_label_create(vol_body_);
    lv_obj_set_style_text_font(vol_hint_label_, text_font, 0);
    lv_obj_set_style_text_color(vol_hint_label_, lv_color_hex(0xAAAAAA), 0);
    lv_obj_set_style_text_align(vol_hint_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(vol_hint_label_, "点击两侧图标或拖动滑块调节");
    lv_obj_set_width(vol_hint_label_, LV_PCT(100));

    // 屏幕亮度（全屏）
    brightness_page_ = lv_obj_create(container_);
    lv_obj_set_size(brightness_page_, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_pos(brightness_page_, 0, 0);
    lv_obj_set_style_bg_opa(brightness_page_, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(brightness_page_, lv_color_black(), 0);
    lv_obj_set_style_border_width(brightness_page_, 0, 0);
    lv_obj_set_style_pad_all(brightness_page_, 0, 0);
    lv_obj_set_flex_flow(brightness_page_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(brightness_page_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(brightness_page_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(brightness_page_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(brightness_page_, LV_OBJ_FLAG_GESTURE_BUBBLE);

    bri_status_bar_ = lv_obj_create(brightness_page_);
    lv_obj_set_width(bri_status_bar_, LV_HOR_RES);
    lv_obj_set_height(bri_status_bar_, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(bri_status_bar_, 0, 0);
    lv_obj_set_style_bg_opa(bri_status_bar_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(bri_status_bar_, 0, 0);
    lv_obj_set_style_text_color(bri_status_bar_, lv_color_white(), 0);
    lv_obj_set_flex_flow(bri_status_bar_, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_top(bri_status_bar_, 6, 0);
    lv_obj_set_style_pad_bottom(bri_status_bar_, 6, 0);
    lv_obj_set_style_pad_left(bri_status_bar_, 8, 0);
    lv_obj_set_style_pad_right(bri_status_bar_, 8, 0);
    lv_obj_set_flex_align(bri_status_bar_, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(bri_status_bar_, LV_OBJ_FLAG_SCROLLABLE);

    {
        const lv_font_t* bif = subpage_icon_font;
        bri_back_btn_ = lv_btn_create(bri_status_bar_);
        lv_obj_set_size(bri_back_btn_, 64, 48);
        lv_obj_set_style_bg_opa(bri_back_btn_, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(bri_back_btn_, 0, 0);
        lv_obj_set_style_shadow_width(bri_back_btn_, 0, 0);
        lv_obj_set_style_pad_all(bri_back_btn_, 0, 0);
        lv_obj_add_event_cb(bri_back_btn_, BrightnessBackButtonCallback, LV_EVENT_CLICKED, this);
        bri_back_label_ = lv_label_create(bri_back_btn_);
        lv_obj_set_style_text_font(bri_back_label_, bif, 0);
        lv_label_set_text(bri_back_label_, FONT_AWESOME_ANGLE_LEFT);
        lv_obj_set_style_text_color(bri_back_label_, lv_color_white(), 0);
        lv_obj_center(bri_back_label_);
    }

    bri_title_label_ = lv_label_create(bri_status_bar_);
    lv_obj_set_flex_grow(bri_title_label_, 1);
    lv_obj_set_style_text_align(bri_title_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(bri_title_label_, lv_color_white(), 0);
    lv_obj_set_style_text_font(bri_title_label_, text_font, 0);
    lv_label_set_text(bri_title_label_, "屏幕亮度");

    bri_network_label_ = lv_label_create(bri_status_bar_);
    lv_label_set_text(bri_network_label_, "");

    bri_battery_label_ = lv_label_create(bri_status_bar_);
    lv_label_set_text(bri_battery_label_, "");
    lv_obj_set_style_margin_left(bri_battery_label_, 14, 0);
    LvglUiApplyNetworkBatteryFonts(bri_network_label_, bri_battery_label_, theme_, lv_color_white());

    bri_body_ = lv_obj_create(brightness_page_);
    lv_obj_set_width(bri_body_, LV_HOR_RES);
    lv_obj_set_flex_grow(bri_body_, 1);
    lv_obj_set_style_bg_opa(bri_body_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(bri_body_, 0, 0);
    lv_obj_set_style_pad_top(bri_body_, 4, 0);
    lv_obj_set_style_pad_bottom(bri_body_, 24, 0);
    lv_obj_set_flex_flow(bri_body_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(bri_body_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(bri_body_, 16, 0);
    lv_obj_clear_flag(bri_body_, LV_OBJ_FLAG_SCROLLABLE);

    bri_section_label_ = lv_label_create(bri_body_);
    lv_obj_set_style_text_font(bri_section_label_, text_font, 0);
    lv_obj_set_style_text_color(bri_section_label_, lv_color_white(), 0);
    lv_obj_set_style_text_align(bri_section_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(bri_section_label_, "屏幕亮度");
    lv_obj_set_width(bri_section_label_, LV_PCT(88));

    {
        lv_obj_t* row = lv_obj_create(bri_body_);
        lv_obj_set_width(row, LV_PCT(88));
        lv_obj_set_height(row, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_pad_all(row, 0, 0);
        lv_obj_set_style_pad_column(row, 8, 0);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);

        bri_low_icon_label_ = lv_label_create(row);
        lv_obj_set_style_text_font(bri_low_icon_label_, subpage_icon_font, 0);
        lv_obj_set_style_text_color(bri_low_icon_label_, lv_color_white(), 0);
        lv_label_set_text(bri_low_icon_label_, FONT_AWESOME_SUN);
        lv_obj_add_flag(bri_low_icon_label_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(bri_low_icon_label_, LV_OBJ_FLAG_PRESS_LOCK);
        lv_obj_add_event_cb(bri_low_icon_label_, BrightnessIconDecClick, LV_EVENT_CLICKED, this);

        bri_value_label_ = lv_label_create(row);
        lv_obj_set_style_text_font(bri_value_label_, text_font, 0);
        lv_obj_set_style_text_color(bri_value_label_, lv_color_white(), 0);
        lv_label_set_text(bri_value_label_, "0");

        bri_slider_ = lv_slider_create(row);
        lv_obj_set_flex_grow(bri_slider_, 1);
        lv_slider_set_mode(bri_slider_, LV_SLIDER_MODE_NORMAL);
        lv_slider_set_range(bri_slider_, 0, kVolBriUiMax);
        StyleCapsuleSlider(bri_slider_);
        lv_obj_add_event_cb(bri_slider_, BrightnessPageSliderCb, LV_EVENT_VALUE_CHANGED, this);
        lv_obj_add_event_cb(bri_slider_, BrightnessPageSliderCb, LV_EVENT_RELEASED, this);

        bri_high_icon_label_ = lv_label_create(row);
        lv_obj_set_style_text_font(bri_high_icon_label_, subpage_icon_font, 0);
        lv_obj_set_style_text_color(bri_high_icon_label_, lv_color_white(), 0);
        lv_label_set_text(bri_high_icon_label_, FONT_AWESOME_SUN);
        lv_obj_add_flag(bri_high_icon_label_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(bri_high_icon_label_, LV_OBJ_FLAG_PRESS_LOCK);
        lv_obj_add_event_cb(bri_high_icon_label_, BrightnessIconIncClick, LV_EVENT_CLICKED, this);
    }

    bri_hint_label_ = lv_label_create(bri_body_);
    lv_obj_set_style_text_font(bri_hint_label_, text_font, 0);
    lv_obj_set_style_text_color(bri_hint_label_, lv_color_hex(0xAAAAAA), 0);
    lv_obj_set_style_text_align(bri_hint_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(bri_hint_label_, "点击两侧图标或拖动滑块调节");
    lv_obj_set_width(bri_hint_label_, LV_PCT(100));

    // 关于设备（全屏列表）
    about_page_ = lv_obj_create(container_);
    lv_obj_set_size(about_page_, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_pos(about_page_, 0, 0);
    lv_obj_set_style_bg_opa(about_page_, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(about_page_, lv_color_black(), 0);
    lv_obj_set_style_border_width(about_page_, 0, 0);
    lv_obj_set_style_pad_all(about_page_, 0, 0);
    lv_obj_set_flex_flow(about_page_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(about_page_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_layout(about_page_, LV_LAYOUT_FLEX);
    lv_obj_add_flag(about_page_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(about_page_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(about_page_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(about_page_, LV_OBJ_FLAG_GESTURE_BUBBLE);

    ab_status_bar_ = lv_obj_create(about_page_);
    lv_obj_set_width(ab_status_bar_, LV_HOR_RES);
    lv_obj_set_height(ab_status_bar_, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(ab_status_bar_, 0, 0);
    lv_obj_set_style_bg_opa(ab_status_bar_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(ab_status_bar_, 0, 0);
    lv_obj_set_style_text_color(ab_status_bar_, lv_color_white(), 0);
    lv_obj_set_flex_flow(ab_status_bar_, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_top(ab_status_bar_, 6, 0);
    lv_obj_set_style_pad_bottom(ab_status_bar_, 6, 0);
    lv_obj_set_style_pad_left(ab_status_bar_, 8, 0);
    lv_obj_set_style_pad_right(ab_status_bar_, 8, 0);
    lv_obj_set_flex_align(ab_status_bar_, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(ab_status_bar_, LV_OBJ_FLAG_SCROLLABLE);

    {
        const lv_font_t* bif = subpage_icon_font;
        ab_back_btn_ = lv_btn_create(ab_status_bar_);
        lv_obj_set_size(ab_back_btn_, 64, 48);
        lv_obj_set_style_bg_opa(ab_back_btn_, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(ab_back_btn_, 0, 0);
        lv_obj_set_style_shadow_width(ab_back_btn_, 0, 0);
        lv_obj_set_style_pad_all(ab_back_btn_, 0, 0);
        lv_obj_add_event_cb(ab_back_btn_, AboutBackButtonCallback, LV_EVENT_CLICKED, this);
        ab_back_label_ = lv_label_create(ab_back_btn_);
        lv_obj_set_style_text_font(ab_back_label_, bif, 0);
        lv_label_set_text(ab_back_label_, FONT_AWESOME_ANGLE_LEFT);
        lv_obj_set_style_text_color(ab_back_label_, lv_color_white(), 0);
        lv_obj_center(ab_back_label_);
    }

    ab_title_label_ = lv_label_create(ab_status_bar_);
    lv_obj_set_flex_grow(ab_title_label_, 1);
    lv_obj_set_style_text_align(ab_title_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(ab_title_label_, lv_color_white(), 0);
    lv_obj_set_style_text_font(ab_title_label_, text_font, 0);
    lv_label_set_text(ab_title_label_, "关于设备");

    ab_network_label_ = lv_label_create(ab_status_bar_);
    lv_label_set_text(ab_network_label_, "");

    ab_battery_label_ = lv_label_create(ab_status_bar_);
    lv_label_set_text(ab_battery_label_, "");
    lv_obj_set_style_margin_left(ab_battery_label_, 14, 0);
    LvglUiApplyNetworkBatteryFonts(ab_network_label_, ab_battery_label_, theme_, lv_color_white());

    // 与音量子页一致：flex_grow 放在非滚动容器上，其内再挂 SCROLLABLE，避免 LVGL9 下「可滚动 + 顶栏
    // flex」组合导致内容区高度/裁剪异常（界面只剩黑底）。
    lv_obj_t* ab_body = lv_obj_create(about_page_);
    lv_obj_set_width(ab_body, LV_HOR_RES);
    lv_obj_set_flex_grow(ab_body, 1);
    lv_obj_set_style_bg_opa(ab_body, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(ab_body, 0, 0);
    lv_obj_set_style_pad_all(ab_body, 0, 0);
    lv_obj_set_flex_flow(ab_body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(ab_body, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_layout(ab_body, LV_LAYOUT_FLEX);
    lv_obj_clear_flag(ab_body, LV_OBJ_FLAG_SCROLLABLE);

    ab_scroll_ = lv_obj_create(ab_body);
    lv_obj_set_width(ab_scroll_, LV_PCT(100));
    lv_obj_set_flex_grow(ab_scroll_, 1);
    // 不透明背景：避免透明 scroll 不接收命中或绘制异常；与关于页黑底一致
    lv_obj_set_style_bg_color(ab_scroll_, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(ab_scroll_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(ab_scroll_, 0, 0);
    const lv_coord_t ab_pad_h = (lv_coord_t)((int32_t)LV_HOR_RES * 5 / 100);
    lv_obj_set_style_pad_left(ab_scroll_, ab_pad_h, 0);
    lv_obj_set_style_pad_right(ab_scroll_, ab_pad_h, 0);
    lv_obj_set_style_pad_top(ab_scroll_, 8, 0);
    lv_obj_set_style_pad_bottom(ab_scroll_, 16, 0);
    // 外层仅滚动：与 LV_LAYOUT_FLEX 放在同一对象上时，部分 LVGL 版本可滚动内容高度为 0，列表只见黑底
    lv_obj_add_flag(ab_scroll_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(ab_scroll_, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(ab_scroll_, LV_SCROLLBAR_MODE_AUTO);

    ab_scroll_inner_ = lv_obj_create(ab_scroll_);
    // 与 FillAboutDeviceList 中 row_w 一致：避免 LV_PCT(100) 在 scroll 内未布局完成时为 0
    lv_obj_set_width(ab_scroll_inner_, (lv_coord_t)((int32_t)LV_HOR_RES - 2 * (int32_t)ab_pad_h));
    lv_obj_set_height(ab_scroll_inner_, LV_SIZE_CONTENT);
    lv_obj_clear_flag(ab_scroll_inner_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(ab_scroll_inner_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(ab_scroll_inner_, 0, 0);
    lv_obj_set_style_pad_all(ab_scroll_inner_, 0, 0);
    lv_obj_set_flex_flow(ab_scroll_inner_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(ab_scroll_inner_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
    lv_obj_set_layout(ab_scroll_inner_, LV_LAYOUT_FLEX);
    lv_obj_set_style_pad_row(ab_scroll_inner_, 8, 0);
    lv_obj_set_style_text_color(ab_scroll_inner_, lv_color_hex(0xF2F2F7), 0);
    lv_obj_set_style_text_opa(ab_scroll_inner_, LV_OPA_COVER, 0);
    if (text_font != nullptr) {
        lv_obj_set_style_text_font(ab_scroll_inner_, text_font, 0);
    }

    
    constexpr lv_coord_t kGridGap = 12;
    const lv_coord_t grid_inner_w = (lv_coord_t)(LV_HOR_RES * 90 / 100);
    const lv_coord_t cell_w =
        (grid_inner_w > kGridGap) ? (lv_coord_t)((grid_inner_w - kGridGap) / 2) : grid_inner_w;
    const lv_coord_t grid_total_w = (lv_coord_t)(cell_w * 2 + kGridGap);
    lv_obj_set_width(menu_container_, grid_total_w);
    constexpr lv_coord_t kRowH = 54;
    constexpr lv_coord_t kRowRadius = 14;

    menu_item_objects_.clear();
    const size_t n = menu_items_.size();

    for (size_t i = 0; i < n; i++) {
        lv_obj_t* item = lv_obj_create(menu_container_);
        lv_obj_set_width(item, cell_w);
        lv_obj_set_height(item, kRowH);
        lv_obj_set_flex_flow(item, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(item, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(item, 8, 0);
        lv_obj_set_style_pad_left(item, 10, 0);
        lv_obj_set_style_pad_right(item, 10, 0);
        lv_obj_set_style_radius(item, kRowRadius, 0);
        lv_obj_set_style_border_width(item, 0, 0);
        lv_obj_set_style_bg_color(item, menu_items_[i].tile_bg_color, 0);
        lv_obj_set_style_bg_opa(item, LV_OPA_COVER, 0);
        lv_obj_clear_flag(item, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(item, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(item, LV_OBJ_FLAG_PRESS_LOCK);
        lv_obj_add_event_cb(item, MenuItemClickCallback, LV_EVENT_PRESSED, this);

        lv_obj_t* icon_obj = nullptr;
        if (menu_items_[i].icon_image != nullptr) {
            icon_obj = lv_image_create(item);
            lv_image_set_src(icon_obj, menu_items_[i].icon_image);
            lv_coord_t icon_px = (kRowH * 55) / 100;
            if (icon_px < 24) {
                icon_px = 24;
            }
            lv_obj_set_size(icon_obj, icon_px, icon_px);
            lv_obj_set_style_image_recolor(icon_obj, lv_color_white(), 0);
            lv_obj_set_style_image_recolor_opa(icon_obj, LV_OPA_COVER, 0);
            lv_obj_add_flag(icon_obj, LV_OBJ_FLAG_EVENT_BUBBLE);
        } else if (menu_items_[i].icon_text != nullptr) {
            icon_obj = lv_label_create(item);
            const lv_font_t* row_icon_font =
                (large_icon_font != nullptr) ? large_icon_font : icon_font;
            lv_obj_set_style_text_font(icon_obj, row_icon_font, 0);
            lv_obj_set_style_text_color(icon_obj, lv_color_white(), 0);
            lv_label_set_text(icon_obj, menu_items_[i].icon_text);
            lv_obj_add_flag(icon_obj, LV_OBJ_FLAG_EVENT_BUBBLE);
        }

        lv_obj_t* text_label = lv_label_create(item);
        lv_obj_set_style_text_font(text_label, text_font, 0);
        lv_obj_set_style_text_color(text_label, lv_color_white(), 0);
        lv_obj_set_style_text_align(text_label, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_text(text_label, menu_items_[i].text);
        lv_obj_set_flex_grow(text_label, 1);
        lv_obj_add_flag(text_label, LV_OBJ_FLAG_EVENT_BUBBLE);

        menu_item_objects_.push_back(item);
    }
    
    UpdateMenuItems();
}

void SettingsPageUI::BindingBackButtonCallback(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    auto* ui = static_cast<SettingsPageUI*>(lv_event_get_user_data(e));
    if (ui == nullptr) {
        return;
    }
    ui->HideBindingQrPopup();
}

void SettingsPageUI::VolumeBackButtonCallback(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    auto* ui = static_cast<SettingsPageUI*>(lv_event_get_user_data(e));
    if (ui != nullptr) {
        ui->HideVolumePage();
    }
}

void SettingsPageUI::BrightnessBackButtonCallback(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    auto* ui = static_cast<SettingsPageUI*>(lv_event_get_user_data(e));
    if (ui != nullptr) {
        ui->HideBrightnessPage();
    }
}

void SettingsPageUI::AboutBackButtonCallback(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    auto* ui = static_cast<SettingsPageUI*>(lv_event_get_user_data(e));
    if (ui != nullptr) {
        ui->HideAboutDevicePage();
    }
}

void SettingsPageUI::VolumeIconDecClick(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    auto* ui = static_cast<SettingsPageUI*>(lv_event_get_user_data(e));
    if (ui == nullptr || !ui->is_visible_ || ui->vol_slider_ == nullptr) {
        return;
    }
    int s = lv_slider_get_value(ui->vol_slider_);
    if (s > 0) {
        --s;
        lv_slider_set_value(ui->vol_slider_, s, LV_ANIM_OFF);
        ui->UpdateVolumePageValueLabel(s);
        ui->ApplyVolumeFromSlider(s);
    }
}

void SettingsPageUI::VolumeIconIncClick(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    auto* ui = static_cast<SettingsPageUI*>(lv_event_get_user_data(e));
    if (ui == nullptr || !ui->is_visible_ || ui->vol_slider_ == nullptr) {
        return;
    }
    int s = lv_slider_get_value(ui->vol_slider_);
    if (s < kVolBriUiMax) {
        ++s;
        lv_slider_set_value(ui->vol_slider_, s, LV_ANIM_OFF);
        ui->UpdateVolumePageValueLabel(s);
        ui->ApplyVolumeFromSlider(s);
    }
}

void SettingsPageUI::BrightnessIconDecClick(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    auto* ui = static_cast<SettingsPageUI*>(lv_event_get_user_data(e));
    if (ui == nullptr || !ui->is_visible_ || ui->bri_slider_ == nullptr) {
        return;
    }
    int s = lv_slider_get_value(ui->bri_slider_);
    if (s > 0) {
        --s;
        lv_slider_set_value(ui->bri_slider_, s, LV_ANIM_OFF);
        ui->UpdateBrightnessPageValueLabel(s);
        ui->ApplyBrightnessFromSlider(s);
    }
}

void SettingsPageUI::BrightnessIconIncClick(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    auto* ui = static_cast<SettingsPageUI*>(lv_event_get_user_data(e));
    if (ui == nullptr || !ui->is_visible_ || ui->bri_slider_ == nullptr) {
        return;
    }
    int s = lv_slider_get_value(ui->bri_slider_);
    if (s < kVolBriUiMax) {
        ++s;
        lv_slider_set_value(ui->bri_slider_, s, LV_ANIM_OFF);
        ui->UpdateBrightnessPageValueLabel(s);
        ui->ApplyBrightnessFromSlider(s);
    }
}

void SettingsPageUI::VolumePageSliderCb(lv_event_t* e) {
    const lv_event_code_t c = lv_event_get_code(e);
    if (c != LV_EVENT_VALUE_CHANGED && c != LV_EVENT_RELEASED) {
        return;
    }
    auto* ui = static_cast<SettingsPageUI*>(lv_event_get_user_data(e));
    if (ui == nullptr || ui->vol_slider_ == nullptr) {
        return;
    }
    const int v = lv_slider_get_value(ui->vol_slider_);
    ui->UpdateVolumePageValueLabel(v);
    ui->ApplyVolumeFromSlider(v);
}

void SettingsPageUI::BrightnessPageSliderCb(lv_event_t* e) {
    const lv_event_code_t c = lv_event_get_code(e);
    if (c != LV_EVENT_VALUE_CHANGED && c != LV_EVENT_RELEASED) {
        return;
    }
    auto* ui = static_cast<SettingsPageUI*>(lv_event_get_user_data(e));
    if (ui == nullptr || ui->bri_slider_ == nullptr) {
        return;
    }
    const int b = lv_slider_get_value(ui->bri_slider_);
    ui->UpdateBrightnessPageValueLabel(b);
    ui->ApplyBrightnessFromSlider(b);
}

void SettingsPageUI::UpdateVolumePageValueLabel(int v) {
    if (vol_value_label_ == nullptr) {
        return;
    }
    char buf[16];
    snprintf(buf, sizeof(buf), "%d", v);
    lv_label_set_text(vol_value_label_, buf);
}

void SettingsPageUI::UpdateBrightnessPageValueLabel(int b) {
    if (bri_value_label_ == nullptr) {
        return;
    }
    char buf[16];
    snprintf(buf, sizeof(buf), "%d", b);
    lv_label_set_text(bri_value_label_, buf);
}

void SettingsPageUI::ShowVolumePage() {
    if (!is_visible_ || volume_page_ == nullptr || vol_slider_ == nullptr) {
        return;
    }
    Application::GetInstance().Schedule([this]() {
        if (!is_visible_) {
            return;
        }
        int vol = 70;
        if (auto* codec = Board::GetInstance().GetAudioCodec()) {
            vol = codec->output_volume();
        }
        Settings audio_settings("audio", false);
        vol = static_cast<int>(audio_settings.GetInt("output_volume", vol));
        vol = std::clamp(vol, 0, 100);
        const int ui_step = VolumeUiStepFromPercent(vol);
        auto* payload = new std::pair<SettingsPageUI*, int>(this, ui_step);
        lv_async_call(
            [](void* arg) {
                auto* p = static_cast<std::pair<SettingsPageUI*, int>*>(arg);
                SettingsPageUI* self = p->first;
                const int step = p->second;
                delete p;
                if (!self->is_visible_ || self->volume_page_ == nullptr || self->vol_slider_ == nullptr) {
                    return;
                }
                lv_slider_set_range(self->vol_slider_, 0, kVolBriUiMax);
                lv_slider_set_value(self->vol_slider_, step, LV_ANIM_OFF);
                self->UpdateVolumePageValueLabel(step);
                lv_obj_remove_flag(self->volume_page_, LV_OBJ_FLAG_HIDDEN);
                lv_obj_move_foreground(self->volume_page_);
                self->UpdateStatusBarLocked();
            },
            payload);
    });
}

void SettingsPageUI::HideVolumePage() {
    if (!is_visible_ || volume_page_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(display_);
    lv_obj_add_flag(volume_page_, LV_OBJ_FLAG_HIDDEN);
    UpdateStatusBarLocked();
}

bool SettingsPageUI::IsVolumePageVisible() const {
    if (!is_visible_ || volume_page_ == nullptr) {
        return false;
    }
    return !lv_obj_has_flag(volume_page_, LV_OBJ_FLAG_HIDDEN);
}

void SettingsPageUI::ShowBrightnessPage() {
    if (!is_visible_ || brightness_page_ == nullptr || bri_slider_ == nullptr) {
        return;
    }
    if (Board::GetInstance().GetBacklight() == nullptr) {
        return;
    }
    Application::GetInstance().Schedule([this]() {
        if (!is_visible_) {
            return;
        }
        int bri = 75;
        Settings display_settings("display", false);
        bri = static_cast<int>(display_settings.GetInt("brightness", bri));
        if (auto* bl = Board::GetInstance().GetBacklight()) {
            bri = bl->brightness();
        }
        bri = std::clamp(bri, 1, 100);
        const int ui_step = BrightnessUiStepFromPercent(bri);
        auto* payload = new std::pair<SettingsPageUI*, int>(this, ui_step);
        lv_async_call(
            [](void* arg) {
                auto* p = static_cast<std::pair<SettingsPageUI*, int>*>(arg);
                SettingsPageUI* self = p->first;
                const int step = p->second;
                delete p;
                if (!self->is_visible_ || self->brightness_page_ == nullptr || self->bri_slider_ == nullptr) {
                    return;
                }
                lv_slider_set_range(self->bri_slider_, 0, kVolBriUiMax);
                lv_slider_set_value(self->bri_slider_, step, LV_ANIM_OFF);
                self->UpdateBrightnessPageValueLabel(step);
                lv_obj_remove_flag(self->brightness_page_, LV_OBJ_FLAG_HIDDEN);
                lv_obj_move_foreground(self->brightness_page_);
                self->UpdateStatusBarLocked();
            },
            payload);
    });
}

void SettingsPageUI::HideBrightnessPage() {
    if (!is_visible_ || brightness_page_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(display_);
    lv_obj_add_flag(brightness_page_, LV_OBJ_FLAG_HIDDEN);
    UpdateStatusBarLocked();
}

bool SettingsPageUI::IsBrightnessPageVisible() const {
    if (!is_visible_ || brightness_page_ == nullptr) {
        return false;
    }
    return !lv_obj_has_flag(brightness_page_, LV_OBJ_FLAG_HIDDEN);
}

void SettingsPageUI::ShowAboutDevicePage() {
    if (!is_visible_ || about_page_ == nullptr || ab_scroll_ == nullptr || ab_scroll_inner_ == nullptr ||
        theme_ == nullptr) {
        return;
    }
    Application::GetInstance().Schedule([this]() {
        if (!is_visible_) {
            return;
        }
        std::string json = Board::GetInstance().GetSystemInfoJson();
        std::string bt_name;
#if defined(CONFIG_BOARD_TYPE_ZHENGCHEN_QUDOU)
        if (Wt2605cBluetoothController::Instance() != nullptr) {
            bt_name = Wt2605cBluetoothController::Instance()->GetCachedBluetoothName();
        }
#endif
        auto* payload = new AboutDeviceFillPayload{this, std::move(json), std::move(bt_name)};
        lv_async_call(
            [](void* arg) {
                auto* p = static_cast<AboutDeviceFillPayload*>(arg);
                if (p == nullptr) {
                    ESP_LOGE(TAG, "AboutPage: lv_async payload null");
                    return;
                }
                SettingsPageUI* self = p->self;
                std::string json = std::move(p->json);
                std::string bluetooth_name = std::move(p->bluetooth_name);
                delete p;
                const char* bt_cstr = bluetooth_name.empty() ? nullptr : bluetooth_name.c_str();
                if (self == nullptr) {
                    ESP_LOGE(TAG, "AboutPage: lv_async self null");
                    return;
                }
                if (!self->is_visible_ || self->about_page_ == nullptr || self->ab_scroll_ == nullptr ||
                    self->ab_scroll_inner_ == nullptr || self->theme_ == nullptr) {
                    return;
                }
                const lv_font_t* tf =
                    self->theme_->text_font() != nullptr && self->theme_->text_font()->font() != nullptr
                        ? self->theme_->text_font()->font()
                        : LV_FONT_DEFAULT;
                // 先取消隐藏再填列表，避免 parent_hidden 导致布局/刷新异常；冒泡误关已在 container 回调中修复
                lv_obj_remove_flag(self->about_page_, LV_OBJ_FLAG_HIDDEN);
                lv_obj_move_foreground(self->about_page_);
                FillAboutDeviceList(self->ab_scroll_, self->ab_scroll_inner_, tf, json.c_str(), bt_cstr);
                lv_obj_update_layout(self->about_page_);
                lv_obj_invalidate(self->about_page_);
                lv_refr_now(nullptr);
                self->UpdateStatusBarLocked();
            },
            payload);
    });
}

void SettingsPageUI::HideAboutDevicePage() {
    if (!is_visible_ || about_page_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(display_);
    lv_obj_add_flag(about_page_, LV_OBJ_FLAG_HIDDEN);
    UpdateStatusBarLocked();
}

bool SettingsPageUI::IsAboutPageVisible() const {
    if (!is_visible_ || about_page_ == nullptr) {
        return false;
    }
    return !lv_obj_has_flag(about_page_, LV_OBJ_FLAG_HIDDEN);
}

bool SettingsPageUI::IsBindingPopupVisible() const {
    if (!is_visible_ || binding_page_ == nullptr) {
        return false;
    }
    return !lv_obj_has_flag(binding_page_, LV_OBJ_FLAG_HIDDEN);
}

void SettingsPageUI::HideBindingQrPopup() {
    if (!is_visible_ || binding_page_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(display_);
    lv_obj_add_flag(binding_page_, LV_OBJ_FLAG_HIDDEN);
}

void SettingsPageUI::ShowBindingQrPopup() {
    if (!is_visible_ || binding_page_ == nullptr || binding_caption_label_ == nullptr) {
        return;
    }
    {
        DisplayLockGuard lock(display_);
        const std::string& cap = Application::GetInstance().GetActivationDisplayMessage();
        lv_label_set_text(binding_caption_label_,
                          cap.empty() ? "请使用微信\n扫码绑定设备" : cap.c_str());
        lv_obj_clear_flag(binding_page_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(binding_page_);
        lv_refr_now(nullptr);
    }
    UpdateStatusBar();
}

void SettingsPageUI::UpdateStatusBar() {
    if (!is_visible_ || status_bar_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(display_);
    UpdateStatusBarLocked();
}

void SettingsPageUI::UpdateStatusBarLocked() {
    if (!is_visible_ || status_bar_ == nullptr) {
        return;
    }

    auto& board = Board::GetInstance();
    
    const char* network_icon = board.GetNetworkStateIcon();
    if (network_label_ != nullptr && network_icon != nullptr) {
        lv_label_set_text(network_label_, network_icon);
    }

    const bool binding_bar_visible =
        binding_page_ != nullptr && !lv_obj_has_flag(binding_page_, LV_OBJ_FLAG_HIDDEN);
    if (binding_bar_visible && binding_network_label_ != nullptr && network_icon != nullptr) {
        lv_label_set_text(binding_network_label_, network_icon);
    }

    const bool vol_bar_visible =
        volume_page_ != nullptr && !lv_obj_has_flag(volume_page_, LV_OBJ_FLAG_HIDDEN);
    if (vol_bar_visible && vol_network_label_ != nullptr && network_icon != nullptr) {
        lv_label_set_text(vol_network_label_, network_icon);
    }

    const bool bri_bar_visible =
        brightness_page_ != nullptr && !lv_obj_has_flag(brightness_page_, LV_OBJ_FLAG_HIDDEN);
    if (bri_bar_visible && bri_network_label_ != nullptr && network_icon != nullptr) {
        lv_label_set_text(bri_network_label_, network_icon);
    }

    const bool ab_bar_visible =
        about_page_ != nullptr && !lv_obj_has_flag(about_page_, LV_OBJ_FLAG_HIDDEN);
    if (ab_bar_visible && ab_network_label_ != nullptr && network_icon != nullptr) {
        lv_label_set_text(ab_network_label_, network_icon);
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
        if (binding_bar_visible && binding_battery_label_ != nullptr && battery_icon != nullptr) {
            lv_label_set_text(binding_battery_label_, battery_icon);
        }
        if (vol_bar_visible && vol_battery_label_ != nullptr && battery_icon != nullptr) {
            lv_label_set_text(vol_battery_label_, battery_icon);
        }
        if (bri_bar_visible && bri_battery_label_ != nullptr && battery_icon != nullptr) {
            lv_label_set_text(bri_battery_label_, battery_icon);
        }
        if (ab_bar_visible && ab_battery_label_ != nullptr && battery_icon != nullptr) {
            lv_label_set_text(ab_battery_label_, battery_icon);
        }
    }
}

void SettingsPageUI::StatusBarUpdateTimerCallback(void* arg) {
    SettingsPageUI* ui = static_cast<SettingsPageUI*>(arg);
    if (ui != nullptr) {
        lv_async_call([](void* data) {
            auto* ui = static_cast<SettingsPageUI*>(data);
            if (ui) {
                ui->UpdateStatusBarLocked();
            }
        }, ui);
    }
}

void SettingsPageUI::ApplyVolumeFromSlider(int ui_step) {
    ui_step = std::clamp(ui_step, 0, kVolBriUiMax);
    const int v = VolumePercentFromUiStep(ui_step);
    if (auto* codec = Board::GetInstance().GetAudioCodec()) {
        codec->SetOutputVolume(v);
    }
    if (display_ != nullptr) {
        display_->SyncVolumeBarValue(v);
    }
    const int vol_copy = v;
    Application::GetInstance().Schedule([vol_copy]() {
        Settings audio_settings("audio", true);
        audio_settings.SetInt("output_volume", vol_copy);
    });
}

void SettingsPageUI::ApplyBrightnessFromSlider(int ui_step) {
    ui_step = std::clamp(ui_step, 0, kVolBriUiMax);
    const int b = BrightnessPercentFromUiStep(ui_step);
    if (auto* bl = Board::GetInstance().GetBacklight()) {
        bl->SetBrightness(static_cast<uint8_t>(b), false);
    }
    const int bri_copy = b;
    Application::GetInstance().Schedule([bri_copy]() {
        Settings display_settings("display", true);
        display_settings.SetInt("brightness", bri_copy);
    });
}

void SettingsPageUI::DestroyUI() {
    if (content_area_ != nullptr) {
        lv_obj_del(content_area_);
        content_area_ = nullptr;
        menu_container_ = nullptr;
    }
    
    if (status_bar_ != nullptr) {
        lv_obj_del(status_bar_);
        status_bar_ = nullptr;
    }
    back_btn_ = nullptr;
    back_label_ = nullptr;

    if (reboot_popup_ != nullptr) {
        lv_obj_del(reboot_popup_);
        reboot_popup_ = nullptr;
        reboot_label_ = nullptr;
    }

    network_label_ = nullptr;
    title_label_ = nullptr;
    battery_label_ = nullptr;
    
    if (container_ != nullptr) {
        lv_obj_del(container_);
        container_ = nullptr;
    }

    volume_page_ = nullptr;
    vol_status_bar_ = nullptr;
    vol_back_btn_ = nullptr;
    vol_back_label_ = nullptr;
    vol_title_label_ = nullptr;
    vol_network_label_ = nullptr;
    vol_battery_label_ = nullptr;
    vol_body_ = nullptr;
    vol_section_label_ = nullptr;
    vol_low_icon_label_ = nullptr;
    vol_value_label_ = nullptr;
    vol_slider_ = nullptr;
    vol_high_icon_label_ = nullptr;
    vol_hint_label_ = nullptr;

    brightness_page_ = nullptr;
    bri_status_bar_ = nullptr;
    bri_back_btn_ = nullptr;
    bri_back_label_ = nullptr;
    bri_title_label_ = nullptr;
    bri_network_label_ = nullptr;
    bri_battery_label_ = nullptr;
    bri_body_ = nullptr;
    bri_section_label_ = nullptr;
    bri_low_icon_label_ = nullptr;
    bri_value_label_ = nullptr;
    bri_slider_ = nullptr;
    bri_high_icon_label_ = nullptr;
    bri_hint_label_ = nullptr;

    about_page_ = nullptr;
    ab_status_bar_ = nullptr;
    ab_back_btn_ = nullptr;
    ab_back_label_ = nullptr;
    ab_title_label_ = nullptr;
    ab_network_label_ = nullptr;
    ab_battery_label_ = nullptr;
    ab_scroll_ = nullptr;
    ab_scroll_inner_ = nullptr;

    binding_page_ = nullptr;
    binding_status_bar_ = nullptr;
    binding_back_btn_ = nullptr;
    binding_back_label_ = nullptr;
    binding_title_label_ = nullptr;
    binding_network_label_ = nullptr;
    binding_battery_label_ = nullptr;
    binding_body_ = nullptr;
    binding_qr_wrap_ = nullptr;
    binding_qr_img_ = nullptr;
    binding_caption_label_ = nullptr;
    time_style_popup_ = nullptr;
    time_preview_label_ = nullptr;
    time_btn_24h_ = nullptr;
    time_btn_12h_ = nullptr;

    menu_item_objects_.clear();
    screen_ = nullptr;
}

bool SettingsPageUI::IsTimeStylePopupVisible() const {
    if (!is_visible_ || time_style_popup_ == nullptr) {
        return false;
    }
    return !lv_obj_has_flag(time_style_popup_, LV_OBJ_FLAG_HIDDEN);
}

void SettingsPageUI::RefreshTimeStylePreview() {
    if (time_preview_label_ == nullptr || !is_visible_) {
        return;
    }

    time_t now = time(nullptr);
    struct tm tm_buf;
    localtime_r(&now, &tm_buf);
    if (tm_buf.tm_year < 2025 - 1900) {
        lv_label_set_text(time_preview_label_, "--:--");
        return;
    }

    const bool use_24h = display_clock_24h_;
    int h = tm_buf.tm_hour;
    const int m = tm_buf.tm_min;
    if (!use_24h) {
        h = h % 12;
        if (h == 0) {
            h = 12;
        }
    }
    char buf[8];
    snprintf(buf, sizeof(buf), "%02d:%02d", h, m);
    lv_label_set_text(time_preview_label_, buf);
}

void SettingsPageUI::SyncTimeStyleToggleButtons() {
    if (time_btn_24h_ == nullptr || time_btn_12h_ == nullptr) {
        return;
    }
    const bool use_24h = display_clock_24h_;

    lv_obj_t* lbl24 = lv_obj_get_child(time_btn_24h_, 0);
    lv_obj_t* lbl12 = lv_obj_get_child(time_btn_12h_, 0);

    if (use_24h) {
        lv_obj_set_style_bg_color(time_btn_24h_, lv_color_hex(0x007AFF), 0);
        lv_obj_set_style_bg_opa(time_btn_24h_, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(time_btn_24h_, 0, 0);
        if (lbl24 != nullptr) {
            lv_obj_set_style_text_color(lbl24, lv_color_white(), 0);
        }

        lv_obj_set_style_bg_color(time_btn_12h_, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(time_btn_12h_, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(time_btn_12h_, 2, 0);
        lv_obj_set_style_border_color(time_btn_12h_, lv_color_hex(0x666666), 0);
        lv_obj_set_style_border_opa(time_btn_12h_, LV_OPA_COVER, 0);
        if (lbl12 != nullptr) {
            lv_obj_set_style_text_color(lbl12, lv_color_hex(0x888888), 0);
        }
    } else {
        lv_obj_set_style_bg_color(time_btn_12h_, lv_color_hex(0x007AFF), 0);
        lv_obj_set_style_bg_opa(time_btn_12h_, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(time_btn_12h_, 0, 0);
        if (lbl12 != nullptr) {
            lv_obj_set_style_text_color(lbl12, lv_color_white(), 0);
        }

        lv_obj_set_style_bg_color(time_btn_24h_, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(time_btn_24h_, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(time_btn_24h_, 2, 0);
        lv_obj_set_style_border_color(time_btn_24h_, lv_color_hex(0x666666), 0);
        lv_obj_set_style_border_opa(time_btn_24h_, LV_OPA_COVER, 0);
        if (lbl24 != nullptr) {
            lv_obj_set_style_text_color(lbl24, lv_color_hex(0x888888), 0);
        }
    }
}

void SettingsPageUI::ShowTimeStylePopup() {
    if (!is_visible_ || time_style_popup_ == nullptr) {
        return;
    }
    Application::GetInstance().Schedule([this]() {
        if (!is_visible_) {
            return;
        }
        Settings ds("display", false);
        display_clock_24h_ = ds.GetBool("clock_24h", true);
        if (auto* lcd = dynamic_cast<LcdDisplay*>(display_)) {
            if (ClockDesktopUI* cu = lcd->GetClockDesktopUI(); cu != nullptr) {
                display_clock_24h_ = cu->GetClock24HourDisplay();
            }
            lcd->ApplyClock24HourDisplayPreference(display_clock_24h_);
        }
        lv_async_call(
            [](void* arg) {
                auto* self = static_cast<SettingsPageUI*>(arg);
                if (!self->is_visible_ || self->time_style_popup_ == nullptr) {
                    return;
                }
                self->SyncTimeStyleToggleButtons();
                lv_obj_remove_flag(self->time_style_popup_, LV_OBJ_FLAG_HIDDEN);
                self->RefreshTimeStylePreview();
                lv_obj_move_foreground(self->time_style_popup_);
                lv_refr_now(nullptr);
            },
            this);
    });
}

void SettingsPageUI::HideTimeStylePopup() {
    if (!is_visible_ || time_style_popup_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(display_);
    lv_obj_add_flag(time_style_popup_, LV_OBJ_FLAG_HIDDEN);
}

void SettingsPageUI::TimeStylePick24(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    auto* ui = static_cast<SettingsPageUI*>(lv_event_get_user_data(e));
    if (ui == nullptr) {
        return;
    }
    Application::GetInstance().Schedule([ui]() {
        Settings ds("display", true);
        ds.SetBool("clock_24h", true);
        if (ui == nullptr) {
            return;
        }
        ui->display_clock_24h_ = true;
        if (auto* lcd = dynamic_cast<LcdDisplay*>(Board::GetInstance().GetDisplay())) {
            lcd->ApplyClock24HourDisplayPreference(true);
            if (auto* cu = lcd->GetClockDesktopUI(); cu != nullptr && cu->IsVisible()) {
                cu->Update();
            }
        }
        if (!ui->is_visible_) {
            return;
        }
        lv_async_call(
            [](void* arg) {
                auto* self = static_cast<SettingsPageUI*>(arg);
                if (!self->is_visible_) {
                    return;
                }
                self->SyncTimeStyleToggleButtons();
                self->RefreshTimeStylePreview();
            },
            ui);
    });
}

void SettingsPageUI::TimeStylePick12(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    auto* ui = static_cast<SettingsPageUI*>(lv_event_get_user_data(e));
    if (ui == nullptr) {
        return;
    }
    Application::GetInstance().Schedule([ui]() {
        Settings ds("display", true);
        ds.SetBool("clock_24h", false);
        if (ui == nullptr) {
            return;
        }
        ui->display_clock_24h_ = false;
        if (auto* lcd = dynamic_cast<LcdDisplay*>(Board::GetInstance().GetDisplay())) {
            lcd->ApplyClock24HourDisplayPreference(false);
            if (auto* cu = lcd->GetClockDesktopUI(); cu != nullptr && cu->IsVisible()) {
                cu->Update();
            }
        }
        if (!ui->is_visible_) {
            return;
        }
        lv_async_call(
            [](void* arg) {
                auto* self = static_cast<SettingsPageUI*>(arg);
                if (!self->is_visible_) {
                    return;
                }
                self->SyncTimeStyleToggleButtons();
                self->RefreshTimeStylePreview();
            },
            ui);
    });
}

void SettingsPageUI::UpdateMenuItems() {
    if (menu_item_objects_.empty() || theme_ == nullptr) {
        return;
    }

    for (size_t i = 0; i < menu_item_objects_.size() && i < menu_items_.size(); i++) {
        lv_obj_t* item = menu_item_objects_[i];

        lv_obj_set_style_bg_color(item, menu_items_[i].tile_bg_color, 0);
        lv_obj_set_style_bg_opa(item, LV_OPA_COVER, 0);

        if (static_cast<int>(i) == selected_index_) {
            lv_obj_set_style_border_width(item, 3, 0);
            lv_obj_set_style_border_color(item, lv_color_hex(0xE8E8ED), 0);
            lv_obj_set_style_border_opa(item, LV_OPA_COVER, 0);
        } else {
            lv_obj_set_style_border_width(item, 0, 0);
        }

        lv_obj_t* icon_obj = lv_obj_get_child(item, 0);
        if (icon_obj != nullptr && lv_obj_check_type(icon_obj, &lv_label_class)) {
            lv_obj_set_style_text_color(icon_obj, lv_color_white(), 0);
        }
        if (icon_obj != nullptr && lv_obj_check_type(icon_obj, &lv_image_class)) {
            lv_obj_set_style_image_recolor(icon_obj, lv_color_white(), 0);
            lv_obj_set_style_image_recolor_opa(icon_obj, LV_OPA_COVER, 0);
        }

        lv_obj_t* text_label = lv_obj_get_child(item, 1);
        if (text_label != nullptr && lv_obj_check_type(text_label, &lv_label_class)) {
            lv_obj_set_style_text_color(text_label, lv_color_white(), 0);
        }
    }
}
