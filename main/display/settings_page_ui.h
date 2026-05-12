#ifndef SETTINGS_PAGE_UI_H
#define SETTINGS_PAGE_UI_H

#include "lvgl_display.h"
#include "lvgl_theme.h"

#include <lvgl.h>
#include <esp_timer.h>
#include <vector>
#include <functional>

/**
 * 设置页面UI类
 * 功能：
 * 1. 显示设置菜单（灵动岛）
 * 2. 包含多个设置选项
 * 3. 不影响状态栏
 */
class SettingsPageUI {
public:
    SettingsPageUI(LvglDisplay* display);
    ~SettingsPageUI();

    // 显示设置页面
    void Show();

    // 隐藏设置页面
    void Hide();

    // 设置当前选中的菜单项索引（0-based）
    void SetSelectedIndex(int index);

    // 获取当前选中的菜单项索引
    int GetSelectedIndex() const { return selected_index_; }

    // 检查是否可见
    bool IsVisible() const { return is_visible_; }

    // 设置主题
    void SetTheme(LvglTheme* theme);

    // 设置菜单项点击回调
    void SetMenuItemCallback(int index, std::function<void()> callback);

    // 更新菜单项文本
    void UpdateMenuItemText(int index, const char* text);

    // 更新菜单项图标（与 LVGL 图像描述符一致，如 emo_gif/qrcode.c）
    void UpdateMenuItemIcon(int index, const lv_image_dsc_t* icon_image);

    // 添加菜单项（tile_bg_color：圆角方块的背景色，类似控制中心大色块）
    void AddMenuItem(const lv_image_dsc_t* icon_image, const char* icon_text,
                     const char* text, lv_color_t icon_color, lv_color_t tile_bg_color,
                     std::function<void()> callback = nullptr);

    // 清空菜单项
    void ClearMenuItems();

    // 初始化菜单项（从Board获取信息）
    void InitializeMenuItems();

    bool OnVolumeUp();
    bool OnVolumeDown();
    void ConfirmSelectedItem();

    /// 自触摸驱动等外部路径触发：右滑返回时钟页（与手势回调行为一致）
    void RequestNavigateBack();

private:
    void ShowBindingQrPopup();
    void HideBindingQrPopup();
    bool IsBindingPopupVisible() const;
    void ShowAboutDevicePage();
    void HideAboutDevicePage();
    bool IsAboutPageVisible() const;
    void ShowTimeStylePopup();
    void HideTimeStylePopup();
    bool IsTimeStylePopupVisible() const;
    void RefreshTimeStylePreview();
    void SyncTimeStyleToggleButtons();

    void ShowVolumePage();
    void HideVolumePage();
    bool IsVolumePageVisible() const;
    void ShowBrightnessPage();
    void HideBrightnessPage();
    bool IsBrightnessPageVisible() const;

    void DismissBlockingPopups();
    void OnSwipeRightNavigateBack();
    static void BackButtonCallback(lv_event_t* e);
    static void VolumePageSliderCb(lv_event_t* e);
    static void BrightnessPageSliderCb(lv_event_t* e);
    static void VolumeIconDecClick(lv_event_t* e);
    static void VolumeIconIncClick(lv_event_t* e);
    static void BrightnessIconDecClick(lv_event_t* e);
    static void BrightnessIconIncClick(lv_event_t* e);
    static void BindingBackButtonCallback(lv_event_t* e);
    static void VolumeBackButtonCallback(lv_event_t* e);
    static void BrightnessBackButtonCallback(lv_event_t* e);
    static void AboutBackButtonCallback(lv_event_t* e);
    void ApplyVolumeFromSlider(int v);
    void ApplyBrightnessFromSlider(int b);
    void UpdateVolumePageValueLabel(int v);
    void UpdateBrightnessPageValueLabel(int b);

    struct MenuItem {
        const lv_image_dsc_t* icon_image;
        const char* icon_text;
        const char* text;
        lv_color_t icon_color;
        lv_color_t tile_bg_color;
        std::function<void()> callback;
    };

    void CreateUI();
    void DestroyUI();
    void UpdateMenuItems();
    void ShowProcessingPopup(const char* text);
    static void MenuItemClickCallback(lv_event_t* e);
    static void TimeStylePick24(lv_event_t* e);
    static void TimeStylePick12(lv_event_t* e);

    std::vector<MenuItem> menu_items_;

    LvglDisplay* display_;
    LvglTheme* theme_;

    lv_obj_t* screen_ = nullptr;
    lv_obj_t* container_ = nullptr;
    lv_obj_t* status_bar_ = nullptr;
    lv_obj_t* back_btn_ = nullptr;
    lv_obj_t* back_label_ = nullptr;
    lv_obj_t* network_label_ = nullptr;
    lv_obj_t* title_label_ = nullptr;
    lv_obj_t* battery_label_ = nullptr;
    lv_obj_t* content_area_ = nullptr;
    lv_obj_t* menu_container_ = nullptr;
    lv_obj_t* reboot_popup_ = nullptr;
    lv_obj_t* reboot_label_ = nullptr;
    lv_obj_t* binding_page_ = nullptr;
    lv_obj_t* binding_status_bar_ = nullptr;
    lv_obj_t* binding_back_btn_ = nullptr;
    lv_obj_t* binding_back_label_ = nullptr;
    lv_obj_t* binding_title_label_ = nullptr;
    lv_obj_t* binding_network_label_ = nullptr;
    lv_obj_t* binding_battery_label_ = nullptr;
    lv_obj_t* binding_body_ = nullptr;
    lv_obj_t* binding_qr_wrap_ = nullptr;
    lv_obj_t* binding_qr_img_ = nullptr;
    lv_obj_t* binding_caption_label_ = nullptr;
    lv_obj_t* time_style_popup_ = nullptr;
    lv_obj_t* time_preview_label_ = nullptr;
    lv_obj_t* time_btn_24h_ = nullptr;
    lv_obj_t* time_btn_12h_ = nullptr;

    lv_obj_t* volume_page_ = nullptr;
    lv_obj_t* vol_status_bar_ = nullptr;
    lv_obj_t* vol_back_btn_ = nullptr;
    lv_obj_t* vol_back_label_ = nullptr;
    lv_obj_t* vol_title_label_ = nullptr;
    lv_obj_t* vol_network_label_ = nullptr;
    lv_obj_t* vol_battery_label_ = nullptr;
    lv_obj_t* vol_body_ = nullptr;
    lv_obj_t* vol_section_label_ = nullptr;
    lv_obj_t* vol_low_icon_label_ = nullptr;
    lv_obj_t* vol_value_label_ = nullptr;
    lv_obj_t* vol_slider_ = nullptr;
    lv_obj_t* vol_high_icon_label_ = nullptr;
    lv_obj_t* vol_hint_label_ = nullptr;

    lv_obj_t* brightness_page_ = nullptr;
    lv_obj_t* bri_status_bar_ = nullptr;
    lv_obj_t* bri_back_btn_ = nullptr;
    lv_obj_t* bri_back_label_ = nullptr;
    lv_obj_t* bri_title_label_ = nullptr;
    lv_obj_t* bri_network_label_ = nullptr;
    lv_obj_t* bri_battery_label_ = nullptr;
    lv_obj_t* bri_body_ = nullptr;
    lv_obj_t* bri_section_label_ = nullptr;
    lv_obj_t* bri_low_icon_label_ = nullptr;
    lv_obj_t* bri_value_label_ = nullptr;
    lv_obj_t* bri_slider_ = nullptr;
    lv_obj_t* bri_high_icon_label_ = nullptr;
    lv_obj_t* bri_hint_label_ = nullptr;

    lv_obj_t* about_page_ = nullptr;
    lv_obj_t* ab_status_bar_ = nullptr;
    lv_obj_t* ab_back_btn_ = nullptr;
    lv_obj_t* ab_back_label_ = nullptr;
    lv_obj_t* ab_title_label_ = nullptr;
    lv_obj_t* ab_network_label_ = nullptr;
    lv_obj_t* ab_battery_label_ = nullptr;
    lv_obj_t* ab_scroll_ = nullptr;
    lv_obj_t* ab_scroll_inner_ = nullptr;

    std::vector<lv_obj_t*> menu_item_objects_;

    int selected_index_ = -1;
    bool is_visible_ = false;
    int last_tap_menu_index_ = -1;
    int64_t last_tap_menu_time_us_ = 0;

    void UpdateStatusBar();
    /// 调用方已持有 LVGL 锁（或从 lv_async_call 内调用）时使用，避免重复加锁
    void UpdateStatusBarLocked();

    esp_timer_handle_t status_bar_update_timer_ = nullptr;
    static void StatusBarUpdateTimerCallback(void* arg);

    /// clock_24h from NVS; only written on app thread (Schedule), read on LVGL for UI
    bool display_clock_24h_ = true;
};

#endif // SETTINGS_PAGE_UI_H
