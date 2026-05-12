#include "light_control_ui.h"

#include "board.h"
#include "display.h"
#include "display/lcd_display.h"
#include "display/lvgl_display/lvgl_ui_styles.h"
#include "led/rgb_lighting_led.h"
#include "music_rgb_lighting_prefs.h"

#include <sdkconfig.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <font_awesome.h>
#include <lvgl.h>
#include <cmath>
#include <cstdio>
#include <ctime>

#if defined(CONFIG_USE_MUSIC_PLAYER)
#include "music_player/music_player.h"
#endif

static const char* TAG = "LightControlUI";

namespace {

constexpr int kWheelSize = 128;
// Preset strip: keep compact so hue wheel + brightness row get vertical space on small screens.
constexpr int kPresetBtnSize = 46;
constexpr int kPresetBtnRadius = 12;
constexpr int kPresetColPadRow = 2;

struct PresetDef {
    const char* label;
    uint8_t r, g, b;
    bool gradient;
    uint32_t c1;
    uint32_t c2;
    /// Strip brightness 0..100 applied with this preset (slider + hardware stay in sync).
    uint8_t brightness_pct;
};

// 阅读 / 温馨 / 影院 / 助眠（与参考图一致）
static const PresetDef kPresets[] = {
    {"阅读", 160, 120, 75, false, 0, 0, 85},
    {"温馨", 0, 0, 0, true, 0xFFFFB88C, 0xFFFF6B8A, 70},
    {"影院", 0, 0, 0, true, 0xFF4B3F72, 0xFF16213E, 30},
    {"助眠", 28, 30, 42, false, 0, 0, 18},
};

static lv_color_t lv_color_from_u32(uint32_t argb) {
    const uint8_t r = (argb >> 16) & 0xFF;
    const uint8_t g = (argb >> 8) & 0xFF;
    const uint8_t b = argb & 0xFF;
    return lv_color_make(r, g, b);
}

static void HsvToRgb_u8(uint16_t h, uint8_t s_pct, uint8_t v_pct, uint8_t* r, uint8_t* g, uint8_t* b) {
    if (s_pct > 100) {
        s_pct = 100;
    }
    if (v_pct > 100) {
        v_pct = 100;
    }
    double hh = h % 360;
    const double s = s_pct / 100.0;
    const double v = v_pct / 100.0;
    const double c = v * s;
    const double x = c * (1.0 - std::abs(std::fmod(hh / 60.0, 2.0) - 1.0));
    const double m = v - c;
    double rp = 0, gp = 0, bp = 0;
    if (hh < 60) {
        rp = c;
        gp = x;
    } else if (hh < 120) {
        rp = x;
        gp = c;
    } else if (hh < 180) {
        gp = c;
        bp = x;
    } else if (hh < 240) {
        gp = x;
        bp = c;
    } else if (hh < 300) {
        rp = x;
        bp = c;
    } else {
        rp = c;
        bp = x;
    }
    *r = static_cast<uint8_t>(std::lround((rp + m) * 255.0));
    *g = static_cast<uint8_t>(std::lround((gp + m) * 255.0));
    *b = static_cast<uint8_t>(std::lround((bp + m) * 255.0));
}

static uint16_t HueFromRgb(uint8_t r, uint8_t g, uint8_t b) {
    const uint8_t mx = (r > g) ? ((r > b) ? r : b) : ((g > b) ? g : b);
    const uint8_t mn = (r < g) ? ((r < b) ? r : b) : ((g < b) ? g : b);
    if (mx == mn) {
        return 0;
    }
    int h = 0;
    if (mx == r) {
        h = (60 * (static_cast<int>(g) - static_cast<int>(b)) / (mx - mn) + 360) % 360;
    } else if (mx == g) {
        h = (60 * (static_cast<int>(b) - static_cast<int>(r)) / (mx - mn)) + 120;
    } else {
        h = (60 * (static_cast<int>(r) - static_cast<int>(g)) / (mx - mn)) + 240;
    }
    return static_cast<uint16_t>(h);
}

static void PaintHueRing(lv_obj_t* canvas, int w, int h) {
    const int cx = w / 2;
    const int cy = h / 2;
    const int ro = (LV_MIN(w, h) / 2) - 4;
    const int ri = (ro * 52) / 100;
    lv_canvas_fill_bg(canvas, lv_color_black(), LV_OPA_COVER);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const int dx = x - cx;
            const int dy = y - cy;
            const int d2 = dx * dx + dy * dy;
            if (d2 < ri * ri || d2 > ro * ro) {
                continue;
            }
            float ang = std::atan2(static_cast<float>(-dy), static_cast<float>(dx)) * 180.0f /
                3.14159265f;
            if (ang < 0.f) {
                ang += 360.f;
            }
            const uint16_t hue = static_cast<uint16_t>(std::fmod(ang + 90.f, 360.f));
            uint8_t rr, gg, bb;
            HsvToRgb_u8(hue, 100, 100, &rr, &gg, &bb);
            lv_canvas_set_px(canvas, x, y, lv_color_make(rr, gg, bb), LV_OPA_COVER);
        }
    }
}

static const char* MusicRgbModeShortName(rgb_lighting_mode_t m) {
    switch (m) {
        case RGB_LIGHTING_MODE_COMET_COLUMNS:
            return "彗星列";
        case RGB_LIGHTING_MODE_PUSH_STRIPES_UP:
            return "上推纹";
        case RGB_LIGHTING_MODE_RAINBOW_FLOW:
            return "彩虹";
        case RGB_LIGHTING_MODE_THEATER_CHASE:
            return "剧院";
        case RGB_LIGHTING_MODE_BREATHE:
            return "呼吸";
        case RGB_LIGHTING_MODE_SPARKLE:
            return "闪烁";
        case RGB_LIGHTING_MODE_BOUNCE:
            return "弹跳";
        case RGB_LIGHTING_MODE_COMET_RAINBOW:
            return "幻彩彗";
        case RGB_LIGHTING_MODE_FIRE:
            return "火焰";
        case RGB_LIGHTING_MODE_LARSON:
            return "扫描";
        case RGB_LIGHTING_MODE_CONFETTI:
            return "彩屑";
        case RGB_LIGHTING_MODE_BEAT_PULSE:
            return "节拍";
        case RGB_LIGHTING_MODE_COUNT:
        default:
            return "--";
    }
}

// Prior capsule used 2× base; now thickness ×0.75 (缩小 25%) and horizontal ×1.5 (加长).
constexpr float kLightCapsulePriorMul = 2.0f;
constexpr float kLightCapsuleShrinkThickness = 0.75f;
constexpr float kLightCapsuleLengthen = 1.5f;

static constexpr lv_coord_t LightCapsuleTh(float unit_1x) {
    return static_cast<lv_coord_t>(unit_1x * kLightCapsulePriorMul * kLightCapsuleShrinkThickness + 0.5f);
}
static constexpr lv_coord_t LightCapsuleLen(float unit_1x) {
    return static_cast<lv_coord_t>(unit_1x * kLightCapsulePriorMul * kLightCapsuleLengthen + 0.5f);
}

static void ApplyLightCapsuleShell(lv_obj_t* o, LvglTheme* /*theme*/, bool with_pressed_state) {
    lv_obj_set_style_min_height(o, LightCapsuleTh(32), 0);
    lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(0x2C2C2C), 0);
    if (with_pressed_state) {
        lv_obj_set_style_bg_color(o, lv_color_hex(0x3A3A3A), LV_STATE_PRESSED);
    }
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_border_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(o, lv_color_hex(0x555555), 0);
    lv_obj_set_style_shadow_width(o, 0, 0);
    lv_obj_set_style_pad_hor(o, LightCapsuleLen(8), 0);
    lv_obj_set_style_pad_ver(o, LightCapsuleTh(4), 0);
}

/// Stacked layout: title row + content 
static void ApplyLightCapsuleChromeStacked(lv_obj_t* o, LvglTheme* theme, bool with_pressed_state) {
    ApplyLightCapsuleShell(o, theme, with_pressed_state);
    lv_obj_set_flex_flow(o, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(o, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(o, LightCapsuleTh(1), 0);
    lv_obj_set_style_pad_column(o, 0, 0);
}

/// Outer pill: column + main CENTER so inner icon/滑条/百分比 row is vertically centered in the capsule.
static void ApplyBrightnessCapsuleChrome(lv_obj_t* o, LvglTheme* theme, bool with_pressed_state) {
    ApplyLightCapsuleShell(o, theme, with_pressed_state);
    lv_obj_set_style_pad_ver(o, LightCapsuleTh(5), 0);
    lv_obj_set_flex_flow(o, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(o, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(o, 0, 0);
    lv_obj_set_style_pad_column(o, 0, 0);
}

static void ApplyMusicCycleBtnStyle(lv_obj_t* btn, const lv_font_t* text_font) {
    lv_obj_set_style_radius(btn, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(0x2196F3), 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(0x1877C9), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_set_style_pad_hor(btn, LightCapsuleTh(5), 0);
    lv_obj_set_style_pad_ver(btn, LightCapsuleTh(2), 0);
    lv_obj_set_style_min_height(btn, LightCapsuleTh(14), 0);
    if (text_font != nullptr) {
        lv_obj_t* ch = lv_obj_get_child(btn, 0);
        if (ch != nullptr && lv_obj_check_type(ch, &lv_label_class)) {
            lv_obj_set_style_text_font(ch, text_font, 0);
        }
    }
}

static void RefreshLightCapsuleTheme(lv_obj_t* o, LvglTheme* /*theme*/, bool with_pressed_state) {
    if (o == nullptr || !lv_obj_is_valid(o)) {
        return;
    }
    lv_obj_set_style_border_color(o, lv_color_hex(0x555555), 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(0x2C2C2C), 0);
    if (with_pressed_state) {
        lv_obj_set_style_bg_color(o, lv_color_hex(0x3A3A3A), LV_STATE_PRESSED);
    }
}

static void SetModeValueCornerQuotes(lv_obj_t* lbl, const char* inner) {
    char buf[48];
    snprintf(buf, sizeof(buf), "\xe3\x80\x8c%s\xe3\x80\x8d", inner);
    lv_label_set_text(lbl, buf);
}

static lv_color_t LightCapsuleIconColor(LvglTheme* /*theme*/) {
    return lv_color_hex(0xC8C8C8);
}

static lv_color_t LightCapsulePrefixColor(LvglTheme* /*theme*/) {
    return lv_color_hex(0xB0B0B0);
}

static lv_color_t LightCapsuleValueColor(LvglTheme* /*theme*/) {
    return lv_color_hex(0xF2F2F2);
}

}  // namespace

LightControlUI::LightControlUI(LvglDisplay* display) : display_(display) {}

LightControlUI::~LightControlUI() {
    Hide();
    if (display_ != nullptr) {
        DisplayLockGuard lock(display_);
        LvglUiDeleteTimerSafe(clock_timer_);
    }
}

void LightControlUI::SetTheme(LvglTheme* theme) {
    theme_ = theme;
    if (!is_visible_ || theme_ == nullptr || container_ == nullptr || !lv_obj_is_valid(container_)) {
        return;
    }
    DisplayLockGuard lock(display_);
    lvgl_ui_styles_apply_theme(theme_);
    if (theme_->background_image() != nullptr) {
        lv_obj_set_style_bg_image_src(container_, theme_->background_image()->image_dsc(), 0);
    } else {
        lv_obj_set_style_bg_image_src(container_, nullptr, 0);
        lv_obj_set_style_bg_color(container_, lv_color_hex(0x000000), 0);
    }
    if (title_time_label_ != nullptr) {
        lv_obj_set_style_text_color(title_time_label_, theme_->text_color(), 0);
    }
    if (back_label_ != nullptr) {
        const lv_font_t* bf = theme_->large_icon_font() != nullptr && theme_->large_icon_font()->font() != nullptr
            ? theme_->large_icon_font()->font()
            : (theme_->icon_font() != nullptr ? theme_->icon_font()->font() : LV_FONT_DEFAULT);
        lv_obj_set_style_text_font(back_label_, bf, 0);
        lv_obj_set_style_text_color(back_label_, theme_->text_color(), 0);
    }
    LvglUiApplyNetworkBatteryFonts(network_label_, battery_label_, theme_, theme_->text_color());
    RefreshLightCapsuleTheme(music_rgb_mode_panel_, theme_, false);
    RefreshLightCapsuleTheme(brightness_capsule_, theme_, false);

    const lv_font_t* text_font = theme_->text_font() != nullptr ? theme_->text_font()->font() : LV_FONT_DEFAULT;

    if (music_rgb_mode_panel_ != nullptr && lv_obj_is_valid(music_rgb_mode_panel_)) {
        lv_obj_t* top = lv_obj_get_child(music_rgb_mode_panel_, 0);
        if (top != nullptr && lv_obj_is_valid(top)) {
            lv_obj_t* mpfx = lv_obj_get_child(top, 0);
            if (mpfx != nullptr && lv_obj_check_type(mpfx, &lv_label_class)) {
                lv_obj_set_style_text_font(mpfx, text_font, 0);
                lv_obj_set_style_text_color(mpfx, LightCapsulePrefixColor(theme_), 0);
            }
        }
    }
    if (music_rgb_cycle_btn_ != nullptr && lv_obj_is_valid(music_rgb_cycle_btn_)) {
        ApplyMusicCycleBtnStyle(music_rgb_cycle_btn_, text_font);
        lv_obj_t* cl = lv_obj_get_child(music_rgb_cycle_btn_, 0);
        if (cl != nullptr && lv_obj_check_type(cl, &lv_label_class)) {
            lv_obj_set_style_text_color(cl, lv_color_white(), 0);
        }
    }
    if (music_rgb_mode_label_ != nullptr && lv_obj_is_valid(music_rgb_mode_label_)) {
        lv_obj_set_style_text_font(music_rgb_mode_label_, text_font, 0);
        lv_obj_set_style_text_color(music_rgb_mode_label_, LightCapsuleValueColor(theme_), 0);
    }

    if (brightness_capsule_ != nullptr && lv_obj_is_valid(brightness_capsule_)) {
        lv_obj_t* brow = lv_obj_get_child(brightness_capsule_, 0);
        if (brow != nullptr && lv_obj_is_valid(brow)) {
            lv_obj_t* bsun = lv_obj_get_child(brow, 0);
            if (bsun != nullptr && lv_obj_check_type(bsun, &lv_label_class)) {
                lv_obj_set_style_text_color(bsun, LightCapsuleIconColor(theme_), 0);
            }
        }
    }
    if (brightness_pct_label_ != nullptr && lv_obj_is_valid(brightness_pct_label_)) {
        lv_obj_set_style_text_color(brightness_pct_label_, LightCapsulePrefixColor(theme_), 0);
    }
}

void LightControlUI::UpdateTitleTime() {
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

void LightControlUI::UpdateBrightnessPercentLabelLocked() {
    if (brightness_pct_label_ == nullptr || !lv_obj_is_valid(brightness_pct_label_) ||
        brightness_slider_ == nullptr || !lv_obj_is_valid(brightness_slider_)) {
        return;
    }
    char buf[16];
    snprintf(buf, sizeof(buf), "%d%%", static_cast<int>(lv_slider_get_value(brightness_slider_)));
    lv_label_set_text(brightness_pct_label_, buf);
}

void LightControlUI::SyncHueFromRgbLocked(uint8_t r, uint8_t g, uint8_t b) {
    hue_ = HueFromRgb(r, g, b);
    UpdateKnobFromHueLocked();
}

void LightControlUI::UpdateKnobFromHueLocked() {
    if (knob_ == nullptr || !lv_obj_is_valid(knob_) || wheel_wrap_ == nullptr ||
        !lv_obj_is_valid(wheel_wrap_) || color_canvas_ == nullptr || !lv_obj_is_valid(color_canvas_)) {
        return;
    }
    // Must match PaintHueRing / ColorWheelInteract: hue = fmod(atan2(-dy,dx)_deg + 90, 360).
    // So display angle (deg) = hue - 90, and atan2(-dy,dx) uses dx = r*cos(a), dy = -r*sin(a).
    const int w = kWheelSize;
    const int cx = w / 2;
    const int cy = w / 2;
    const int ro = (LV_MIN(w, w) / 2) - 4;
    const int ri = (ro * 52) / 100;
    const int rk = (ri + ro) / 2;
    double ang_deg = static_cast<double>(hue_) - 90.0;
    while (ang_deg < 0.0) {
        ang_deg += 360.0;
    }
    while (ang_deg >= 360.0) {
        ang_deg -= 360.0;
    }
    const double ang_rad = ang_deg * (3.14159265358979323846 / 180.0);
    const int ring_cx = cx + static_cast<int>(std::lround(rk * std::cos(ang_rad)));
    const int ring_cy = cy - static_cast<int>(std::lround(rk * std::sin(ang_rad)));
    const lv_coord_t knob_w = lv_obj_get_width(knob_);
    const lv_coord_t knob_h = lv_obj_get_height(knob_);
    const lv_coord_t canvas_x = lv_obj_get_x(color_canvas_);
    const lv_coord_t canvas_y = lv_obj_get_y(color_canvas_);
    lv_obj_set_pos(knob_, canvas_x + ring_cx - knob_w / 2, canvas_y + ring_cy - knob_h / 2);
}

void LightControlUI::UpdateMusicRgbModeLabelLocked() {
    if (music_rgb_mode_label_ == nullptr || !lv_obj_is_valid(music_rgb_mode_label_)) {
        return;
    }
    auto* rgb = dynamic_cast<RgbLightingLed*>(Board::GetInstance().GetLed());
    if (rgb == nullptr) {
        SetModeValueCornerQuotes(music_rgb_mode_label_, "无灯带");
        return;
    }
    if (!rgb->GetPower()) {
        SetModeValueCornerQuotes(music_rgb_mode_label_, "关灯");
        return;
    }
    if (rgb->IsManualOverride()) {
        SetModeValueCornerQuotes(music_rgb_mode_label_, "静态色");
        return;
    }
    MusicRgbLightingPrefs::EnsureLoaded();
    if (MusicRgbLightingPrefs::IsRandomPerTrackEnabled()) {
        SetModeValueCornerQuotes(music_rgb_mode_label_, "随机");
        return;
    }
    rgb_lighting_mode_t mode = rgb->GetMode();
    if (mode >= RGB_LIGHTING_MODE_COUNT) {
        SetModeValueCornerQuotes(music_rgb_mode_label_, "--");
        return;
    }
    SetModeValueCornerQuotes(music_rgb_mode_label_, MusicRgbModeShortName(mode));
}

void LightControlUI::ApplyHueToLedLocked() {
    auto* rgb = dynamic_cast<RgbLightingLed*>(Board::GetInstance().GetLed());
    if (rgb == nullptr) {
        return;
    }
    if (IsWhiteNoiseRgbRestrictionActive()) {
        ApplySleepAidSolidLocked();
        return;
    }
    uint8_t r, g, b;
    HsvToRgb_u8(hue_, 100, 100, &r, &g, &b);
    rgb->SetPower(true);
    rgb->SetSolidColor(r, g, b);
    UpdateMusicRgbModeLabelLocked();
}

namespace {

int LightRgbPhaseFromHardware(RgbLightingLed* rgb) {
    if (rgb == nullptr) {
        return 0;
    }
    if (!rgb->GetPower()) {
        return 0;
    }
    if (rgb->IsManualOverride()) {
        return 1;
    }
    MusicRgbLightingPrefs::EnsureLoaded();
    if (MusicRgbLightingPrefs::IsRandomPerTrackEnabled()) {
        return 2;
    }
    int m = static_cast<int>(rgb->GetMode());
    if (m < 0 || m >= static_cast<int>(RGB_LIGHTING_MODE_COUNT)) {
        m = 0;
    }
    return 3 + m;
}

}  // namespace

bool LightControlUI::IsWhiteNoiseRgbRestrictionActive() const {
#if defined(CONFIG_USE_MUSIC_PLAYER)
    return MusicPlayer::GetInstance().IsWhiteNoiseActive();
#else
    return false;
#endif
}

void LightControlUI::ApplySleepAidSolidLocked() {
    ApplyPresetLocked(3);
}

void LightControlUI::ApplySleepAidBreatheLocked() {
    auto* rgb = dynamic_cast<RgbLightingLed*>(Board::GetInstance().GetLed());
    if (rgb == nullptr) {
        UpdateMusicRgbModeLabelLocked();
        return;
    }
    constexpr uint8_t kR = 28;
    constexpr uint8_t kG = 30;
    constexpr uint8_t kB = 42;
    constexpr uint8_t kPct = 18;
    rgb->SetPower(true);
    rgb->SetBrightnessPercent(kPct);
    rgb->SetPrimaryColor(kR, kG, kB);
    rgb->SetMode(RGB_LIGHTING_MODE_BREATHE);
    if (brightness_slider_ != nullptr && lv_obj_is_valid(brightness_slider_)) {
        lv_slider_set_value(brightness_slider_, kPct, LV_ANIM_OFF);
        UpdateBrightnessPercentLabelLocked();
    }
    ClearPresetHighlightLocked();
    UpdateMusicRgbModeLabelLocked();
}

void LightControlUI::AdvanceRgbLightCycleLocked() {
    auto* rgb = dynamic_cast<RgbLightingLed*>(Board::GetInstance().GetLed());
    if (rgb == nullptr) {
        return;
    }
    if (IsWhiteNoiseRgbRestrictionActive()) {
        ClearPresetHighlightLocked();
        if (rgb->IsManualOverride()) {
            ApplySleepAidBreatheLocked();
        } else if (rgb->GetMode() == RGB_LIGHTING_MODE_BREATHE) {
            ApplySleepAidSolidLocked();
        } else {
            ApplySleepAidSolidLocked();
        }
        return;
    }
    const int n_anim = static_cast<int>(RGB_LIGHTING_MODE_COUNT);
    const int total = 3 + n_anim;
    const int cur = LightRgbPhaseFromHardware(rgb);
    const int next = (cur + 1) % total;

    ClearPresetHighlightLocked();
    if (next == 0) {
        rgb->SetPower(false);
        UpdateMusicRgbModeLabelLocked();
        return;
    }
    if (next == 1) {
        ApplyHueToLedLocked();
        return;
    }
    if (next == 2) {
        MusicRgbLightingPrefs::SetRandomPerTrackEnabled(true);
        rgb->SetPower(true);
        rgb->SetMode(MusicRgbLightingPrefs::PickMusicPlaybackMode());
        UpdateMusicRgbModeLabelLocked();
        return;
    }
    const auto m = static_cast<rgb_lighting_mode_t>(next - 3);
    MusicRgbLightingPrefs::SetLockedMode(m);
    rgb->SetPower(true);
    rgb->SetMode(m);
    UpdateMusicRgbModeLabelLocked();
}

void LightControlUI::ClearPresetHighlightLocked() {
    selected_preset_ = -1;
    for (int i = 0; i < 4; ++i) {
        lv_obj_t* b = preset_btns_[i];
        if (b == nullptr || !lv_obj_is_valid(b)) {
            continue;
        }
        lv_obj_set_style_border_width(b, 0, 0);
    }
}

void LightControlUI::ApplyPresetLocked(int preset_index) {
    int idx = preset_index;
#if defined(CONFIG_USE_MUSIC_PLAYER)
    if (MusicPlayer::GetInstance().IsWhiteNoiseActive()) {
        idx = 3;
    }
#endif
    if (idx < 0 || idx >= 4) {
        return;
    }
    selected_preset_ = idx;
    for (int i = 0; i < 4; ++i) {
        lv_obj_t* b = preset_btns_[i];
        if (b == nullptr || !lv_obj_is_valid(b)) {
            continue;
        }
        if (i == idx) {
            lv_obj_set_style_border_width(b, 3, 0);
            lv_obj_set_style_border_color(b, lv_color_white(), 0);
            lv_obj_set_style_border_opa(b, LV_OPA_COVER, 0);
        } else {
            lv_obj_set_style_border_width(b, 0, 0);
        }
    }
    auto* rgb = dynamic_cast<RgbLightingLed*>(Board::GetInstance().GetLed());
    if (rgb == nullptr) {
        ESP_LOGW(TAG, "RGB LED not available on this board");
        UpdateMusicRgbModeLabelLocked();
        return;
    }
    rgb->SetPower(true);
    const auto& p = kPresets[idx];
    const uint8_t bright = p.brightness_pct > 100 ? 100 : p.brightness_pct;
    rgb->SetBrightnessPercent(bright);
    if (brightness_slider_ != nullptr && lv_obj_is_valid(brightness_slider_)) {
        lv_slider_set_value(brightness_slider_, bright, LV_ANIM_OFF);
        UpdateBrightnessPercentLabelLocked();
    }
    if (!p.gradient) {
        rgb->SetSolidColor(p.r, p.g, p.b);
        SyncHueFromRgbLocked(p.r, p.g, p.b);
    } else {
        const uint32_t c1 = p.c1 & 0xFFFFFF;
        const uint8_t r1 = (c1 >> 16) & 0xFF;
        const uint8_t g1 = (c1 >> 8) & 0xFF;
        const uint8_t b1 = c1 & 0xFF;
        rgb->SetSolidColor(r1, g1, b1);
        SyncHueFromRgbLocked(r1, g1, b1);
    }
    UpdateMusicRgbModeLabelLocked();
}

void LightControlUI::PresetBtnClicked(lv_event_t* ev) {
    lv_obj_t* t = static_cast<lv_obj_t*>(lv_event_get_target(ev));
    auto* self = static_cast<LightControlUI*>(lv_event_get_user_data(ev));
    const int idx = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(t)));
    if (self != nullptr) {
        DisplayLockGuard lock(self->display_);
        self->ApplyPresetLocked(idx);
    }
}

void LightControlUI::ColorWheelInteract(lv_event_t* e) {
    auto* ui = static_cast<LightControlUI*>(lv_event_get_user_data(e));
    lv_obj_t* canvas = static_cast<lv_obj_t*>(lv_event_get_target(e));
    if (ui == nullptr || canvas == nullptr) {
        return;
    }
    const lv_event_code_t code = lv_event_get_code(e);
    if (code != LV_EVENT_PRESSED && code != LV_EVENT_PRESSING) {
        return;
    }
    lv_indev_t* indev = lv_indev_active();
    if (indev == nullptr) {
        return;
    }
    lv_point_t pt;
    lv_indev_get_point(indev, &pt);
    lv_area_t ca;
    lv_obj_get_coords(canvas, &ca);
    pt.x -= ca.x1;
    pt.y -= ca.y1;
    const int cx = kWheelSize / 2;
    const int cy = kWheelSize / 2;
    const int dx = static_cast<int>(pt.x) - cx;
    const int dy = static_cast<int>(pt.y) - cy;
    const int ro = (LV_MIN(kWheelSize, kWheelSize) / 2) - 4;
    const int ri = (ro * 52) / 100;
    const int d2 = dx * dx + dy * dy;
    if (d2 < ri * ri || d2 > ro * ro) {
        return;
    }
    float ang = std::atan2(static_cast<float>(-dy), static_cast<float>(dx)) * 180.0f / 3.14159265f;
    if (ang < 0.f) {
        ang += 360.f;
    }
    DisplayLockGuard lock(ui->display_);
    if (ui->IsWhiteNoiseRgbRestrictionActive()) {
        return;
    }
    ui->hue_ = static_cast<uint16_t>(std::fmod(ang + 90.f, 360.f));
    ui->ClearPresetHighlightLocked();
    ui->UpdateKnobFromHueLocked();
    ui->ApplyHueToLedLocked();
}

void LightControlUI::BrightnessSliderCallback(lv_event_t* e) {
    auto* ui = static_cast<LightControlUI*>(lv_event_get_user_data(e));
    lv_obj_t* s = static_cast<lv_obj_t*>(lv_event_get_target(e));
    if (ui == nullptr || s == nullptr) {
        return;
    }
    auto* rgb = dynamic_cast<RgbLightingLed*>(Board::GetInstance().GetLed());
    if (rgb == nullptr) {
        return;
    }
    const int v = lv_slider_get_value(s);
    rgb->SetBrightnessPercent(static_cast<uint8_t>(v < 0 ? 0 : (v > 100 ? 100 : v)));
    DisplayLockGuard lock(ui->display_);
    ui->UpdateBrightnessPercentLabelLocked();
}

void LightControlUI::SyncWidgetsFromHardwareLocked() {
    auto* rgb = dynamic_cast<RgbLightingLed*>(Board::GetInstance().GetLed());
    if (brightness_slider_ != nullptr && lv_obj_is_valid(brightness_slider_) && rgb != nullptr) {
        lv_slider_set_value(brightness_slider_, rgb->GetBrightnessPercent(), LV_ANIM_OFF);
        UpdateBrightnessPercentLabelLocked();
    }
    UpdateMusicRgbModeLabelLocked();
}

void LightControlUI::TimeTickCallback(lv_timer_t* t) {
    auto* ui = static_cast<LightControlUI*>(lv_timer_get_user_data(t));
    if (ui == nullptr || ui->display_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(ui->display_);
    if (!ui->is_visible_) {
        return;
    }
    if (ui->music_rgb_mode_label_ != nullptr && lv_obj_is_valid(ui->music_rgb_mode_label_)) {
        ui->UpdateMusicRgbModeLabelLocked();
    }
    if (ui->title_time_label_ == nullptr || !lv_obj_is_valid(ui->title_time_label_) ||
        ui->network_label_ == nullptr || !lv_obj_is_valid(ui->network_label_) ||
        ui->battery_label_ == nullptr || !lv_obj_is_valid(ui->battery_label_)) {
        return;
    }
    ui->UpdateTitleTime();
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

void LightControlUI::MusicRgbModeCycleCallback(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    auto* ui = static_cast<LightControlUI*>(lv_event_get_user_data(e));
    if (ui == nullptr || ui->display_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(ui->display_);
    ui->AdvanceRgbLightCycleLocked();
}

void LightControlUI::BackButtonCallback(lv_event_t* e) {
    auto* ui = static_cast<LightControlUI*>(lv_event_get_user_data(e));
    if (ui != nullptr) {
        ui->RequestNavigateBack();
    }
}

void LightControlUI::OnSwipeRightNavigateBack() {
    Hide();
}

void LightControlUI::RequestNavigateBack() {
    if (!is_visible_) {
        return;
    }
    OnSwipeRightNavigateBack();
}

void LightControlUI::Show() {
    if (is_visible_) {
        return;
    }
    if (display_ == nullptr) {
        return;
    }
    if (auto* lcd = dynamic_cast<LcdDisplay*>(display_)) {
        lcd->DismissLauncherOverlayPagesExcept(LauncherOverlayKind::kLightControl);
    }

    DisplayLockGuard lock(display_);

    if (theme_ == nullptr) {
        theme_ = static_cast<LvglTheme*>(display_->GetTheme());
    }
    if (theme_ == nullptr) {
        ESP_LOGE(TAG, "Theme is null");
        return;
    }

    const size_t wheel_px = static_cast<size_t>(kWheelSize) * static_cast<size_t>(kWheelSize);
    const size_t wheel_bytes = wheel_px * sizeof(lv_color_t);
    if (wheel_buf_ == nullptr) {
#if CONFIG_SPIRAM
        wheel_buf_ = static_cast<lv_color_t*>(
            heap_caps_malloc(wheel_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
#endif
        if (wheel_buf_ == nullptr) {
            wheel_buf_ = static_cast<lv_color_t*>(heap_caps_malloc(wheel_bytes, MALLOC_CAP_8BIT));
        }
        if (wheel_buf_ == nullptr) {
            ESP_LOGE(TAG, "Failed to allocate %u bytes for hue wheel buffer", static_cast<unsigned>(wheel_bytes));
            return;
        }
    }

    lvgl_ui_styles_apply_theme(theme_);
    auto* text_font = theme_->text_font()->font();
    auto* icon_font = theme_->icon_font()->font();
    const lv_font_t* back_icon_font = theme_->large_icon_font() != nullptr && theme_->large_icon_font()->font() != nullptr
        ? theme_->large_icon_font()->font()
        : icon_font;

    screen_ = lv_screen_active();
    container_ = lv_obj_create(screen_);
    lv_obj_set_size(container_, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_style_pad_all(container_, 0, 0);
    lv_obj_set_style_radius(container_, 0, 0);
    lv_obj_set_style_border_width(container_, 0, 0);
    lv_obj_set_style_bg_opa(container_, LV_OPA_COVER, 0);
    lv_obj_clear_flag(container_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(container_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(container_, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_set_style_bg_color(container_, lv_color_hex(0x000000), 0);
    lv_obj_move_foreground(container_);

    status_bar_ = lv_obj_create(container_);
    lv_obj_set_size(status_bar_, LV_HOR_RES, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(status_bar_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(status_bar_, 0, 0);
    lv_obj_set_flex_flow(status_bar_, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_left(status_bar_, 6, 0);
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
    lv_obj_set_style_pad_left(content, 6, 0);
    lv_obj_set_style_pad_right(content, 6, 0);
    lv_obj_set_style_pad_top(content, 2, 0);
    lv_obj_set_style_pad_bottom(content, 8, 0);
    lv_obj_set_style_border_width(content, 0, 0);
    lv_obj_set_style_bg_opa(content, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(content, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(content, 2, 0);
    lv_obj_clear_flag(content, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(content, LV_OBJ_FLAG_GESTURE_BUBBLE);

    lv_obj_t* mid_row = lv_obj_create(content);
    lv_obj_set_width(mid_row, LV_PCT(100));
    lv_obj_set_flex_grow(mid_row, 0);
    lv_obj_set_height(mid_row, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(mid_row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(mid_row, 0, 0);
    lv_obj_set_style_pad_all(mid_row, 0, 0);
    lv_obj_set_flex_flow(mid_row, LV_FLEX_FLOW_ROW);
    // CENTER main-axis: color wheel + capsule column as one block, horizontally centered on screen.
    // CENTER cross-axis: vertically align wheel with capsule column.
    lv_obj_set_flex_align(mid_row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(mid_row, 8, 0);
    lv_obj_clear_flag(mid_row, LV_OBJ_FLAG_SCROLLABLE);

    wheel_wrap_ = lv_obj_create(mid_row);
    lv_obj_set_size(wheel_wrap_, kWheelSize + 6, kWheelSize + 6);
    lv_obj_set_style_bg_opa(wheel_wrap_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(wheel_wrap_, 0, 0);
    lv_obj_set_style_pad_all(wheel_wrap_, 0, 0);
    lv_obj_clear_flag(wheel_wrap_, LV_OBJ_FLAG_SCROLLABLE);

    color_canvas_ = lv_canvas_create(wheel_wrap_);
    lv_obj_set_size(color_canvas_, kWheelSize, kWheelSize);
    lv_obj_center(color_canvas_);
    lv_canvas_set_buffer(color_canvas_, wheel_buf_, kWheelSize, kWheelSize, LV_COLOR_FORMAT_NATIVE);
    PaintHueRing(color_canvas_, kWheelSize, kWheelSize);
    lv_obj_add_flag(color_canvas_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(color_canvas_, ColorWheelInteract, LV_EVENT_PRESSED, this);
    lv_obj_add_event_cb(color_canvas_, ColorWheelInteract, LV_EVENT_PRESSING, this);

    knob_ = lv_obj_create(wheel_wrap_);
    lv_obj_set_size(knob_, 14, 14);
    lv_obj_set_style_radius(knob_, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(knob_, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(knob_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(knob_, lv_color_white(), 0);
    lv_obj_set_style_border_width(knob_, 2, 0);
    lv_obj_remove_flag(knob_, LV_OBJ_FLAG_CLICKABLE);

    const lv_coord_t wheel_col_w = static_cast<lv_coord_t>(kWheelSize + 6);
    const lv_coord_t content_h_pad = 12;  // matches pad_left+pad_right on content
    const lv_coord_t mid_gap = 10;
    lv_coord_t right_w = LV_HOR_RES - content_h_pad - wheel_col_w - mid_gap;
    const lv_coord_t right_w_max = static_cast<lv_coord_t>(172 * kLightCapsuleLengthen + 0.5f);
    const lv_coord_t right_w_min = static_cast<lv_coord_t>(76 * kLightCapsuleLengthen + 0.5f);
    if (right_w > right_w_max) {
        right_w = right_w_max;
    }
    if (right_w < right_w_min) {
        right_w = right_w_min;
    }

    lv_obj_t* right_stack = lv_obj_create(mid_row);
    lv_obj_set_width(right_stack, right_w);
    lv_obj_set_flex_grow(right_stack, 0);
    lv_obj_set_style_bg_opa(right_stack, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(right_stack, 0, 0);
    lv_obj_set_style_pad_all(right_stack, 0, 0);
    lv_obj_set_flex_flow(right_stack, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(right_stack, LightCapsuleTh(5), 0);
    lv_obj_set_flex_align(right_stack, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(right_stack, LV_OBJ_FLAG_SCROLLABLE);

    music_rgb_mode_panel_ = lv_obj_create(right_stack);
    lv_obj_set_width(music_rgb_mode_panel_, LV_PCT(100));
    lv_obj_set_height(music_rgb_mode_panel_, LV_SIZE_CONTENT);
    ApplyLightCapsuleChromeStacked(music_rgb_mode_panel_, theme_, false);
    lv_obj_clear_flag(music_rgb_mode_panel_, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* music_top = lv_obj_create(music_rgb_mode_panel_);
    lv_obj_set_width(music_top, LV_PCT(100));
    lv_obj_set_height(music_top, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(music_top, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(music_top, 0, 0);
    lv_obj_set_style_pad_all(music_top, 0, 0);
    lv_obj_set_flex_flow(music_top, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(music_top, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(music_top, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* music_prefix = lv_label_create(music_top);
    lv_label_set_text(music_prefix, "\xe9\x9f\xb3\xe4\xb9\x90\xe6\xa8\xa1\xe5\xbc\x8f");  // 音乐模式
    lv_obj_set_style_text_font(music_prefix, text_font, 0);
    lv_obj_set_style_text_color(music_prefix, LightCapsulePrefixColor(theme_), 0);
    lv_obj_set_style_text_align(music_prefix, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_set_flex_grow(music_prefix, 1);
    lv_label_set_long_mode(music_prefix, LV_LABEL_LONG_CLIP);

    music_rgb_cycle_btn_ = lv_btn_create(music_top);
    lv_obj_set_flex_grow(music_rgb_cycle_btn_, 0);
    ApplyMusicCycleBtnStyle(music_rgb_cycle_btn_, text_font);
    lv_obj_add_event_cb(music_rgb_cycle_btn_, MusicRgbModeCycleCallback, LV_EVENT_CLICKED, this);
    lv_obj_t* cycle_lbl = lv_label_create(music_rgb_cycle_btn_);
    lv_label_set_text(cycle_lbl, "\xe5\x88\x87\xe6\x8d\xa2");  // 切换
    lv_obj_set_style_text_font(cycle_lbl, text_font, 0);
    lv_obj_set_style_text_color(cycle_lbl, lv_color_white(), 0);
    lv_obj_center(cycle_lbl);

    music_rgb_mode_label_ = lv_label_create(music_rgb_mode_panel_);
    lv_obj_set_width(music_rgb_mode_label_, LV_PCT(100));
    lv_obj_set_style_text_font(music_rgb_mode_label_, text_font, 0);
    lv_obj_set_style_text_color(music_rgb_mode_label_, LightCapsuleValueColor(theme_), 0);
    lv_label_set_long_mode(music_rgb_mode_label_, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_align(music_rgb_mode_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(music_rgb_mode_label_, "\xe3\x80\x8c--\xe3\x80\x8d");

    brightness_capsule_ = lv_obj_create(right_stack);
    lv_obj_set_width(brightness_capsule_, LV_PCT(100));
    lv_obj_set_height(brightness_capsule_, LV_SIZE_CONTENT);
    ApplyBrightnessCapsuleChrome(brightness_capsule_, theme_, false);
    lv_obj_clear_flag(brightness_capsule_, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* brightness_row = lv_obj_create(brightness_capsule_);
    lv_obj_set_width(brightness_row, LV_PCT(100));
    lv_obj_set_height(brightness_row, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(brightness_row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(brightness_row, 0, 0);
    lv_obj_set_style_pad_all(brightness_row, 0, 0);
    lv_obj_set_flex_flow(brightness_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(brightness_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(brightness_row, LightCapsuleTh(4), 0);
    lv_obj_clear_flag(brightness_row, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* sun = lv_label_create(brightness_row);
    lv_label_set_text(sun, FONT_AWESOME_SUN);
    lv_obj_set_style_text_font(sun, icon_font, 0);
    lv_obj_set_style_text_color(sun, LightCapsuleIconColor(theme_), 0);
    lv_obj_set_style_text_align(sun, LV_TEXT_ALIGN_CENTER, 0);

    brightness_slider_ = lv_slider_create(brightness_row);
    lv_obj_set_flex_grow(brightness_slider_, 1);
    lv_slider_set_range(brightness_slider_, 0, 100);
    lvgl_ui_styles_bind_slider(brightness_slider_);
    lv_obj_set_style_height(brightness_slider_, LightCapsuleTh(10), LV_PART_MAIN);
    lv_obj_set_style_radius(brightness_slider_, LightCapsuleTh(8), LV_PART_MAIN);
    lv_obj_set_style_radius(brightness_slider_, LightCapsuleTh(8), LV_PART_INDICATOR);
    lv_obj_set_style_width(brightness_slider_, LightCapsuleTh(14), LV_PART_KNOB);
    lv_obj_set_style_height(brightness_slider_, LightCapsuleTh(14), LV_PART_KNOB);
    lv_obj_add_event_cb(brightness_slider_, BrightnessSliderCallback, LV_EVENT_VALUE_CHANGED, this);

    brightness_pct_label_ = lv_label_create(brightness_row);
    const lv_font_t* pct_font = text_font;
    if (text_font != nullptr &&
        lv_font_get_line_height(LV_FONT_DEFAULT) < lv_font_get_line_height(text_font)) {
        pct_font = LV_FONT_DEFAULT;
    }
    lv_obj_set_style_text_font(brightness_pct_label_, pct_font, 0);
    lv_obj_set_style_text_color(brightness_pct_label_, LightCapsulePrefixColor(theme_), 0);
    lv_obj_set_style_min_width(brightness_pct_label_, LightCapsuleTh(22), 0);
    lv_obj_set_style_text_align(brightness_pct_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(brightness_pct_label_, "70%");

    lv_obj_t* preset_title = lv_label_create(content);
    lv_obj_set_width(preset_title, LV_PCT(100));
    lv_label_set_text(preset_title, "推荐主题颜色");
    lv_label_set_long_mode(preset_title, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(preset_title, text_font, 0);
    lv_obj_set_style_text_color(preset_title, theme_->text_color(), 0);
    lv_obj_set_style_min_height(preset_title, lv_font_get_line_height(text_font), 0);
    lv_obj_set_style_pad_top(preset_title, 4, 0);
    lv_obj_set_style_pad_bottom(preset_title, 2, 0);

    preset_panel_ = lv_obj_create(content);
    lv_obj_set_width(preset_panel_, LV_PCT(100));
    lv_obj_set_height(preset_panel_, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(preset_panel_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(preset_panel_, 0, 0);
    lv_obj_set_flex_flow(preset_panel_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(preset_panel_, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(preset_panel_, 4, 0);
    lv_obj_set_style_pad_bottom(preset_panel_, 0, 0);
    lv_obj_clear_flag(preset_panel_, LV_OBJ_FLAG_SCROLLABLE);

    for (int i = 0; i < 4; ++i) {
        lv_obj_t* col = lv_obj_create(preset_panel_);
        lv_obj_set_size(col, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(col, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(col, 0, 0);
        lv_obj_set_style_pad_all(col, 0, 0);
        lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_row(col, kPresetColPadRow, 0);
        lv_obj_clear_flag(col, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t* b = lv_btn_create(col);
        preset_btns_[i] = b;
        lv_obj_set_size(b, kPresetBtnSize, kPresetBtnSize);
        lv_obj_set_style_radius(b, kPresetBtnRadius, 0);
        lv_obj_set_style_border_width(b, 0, 0);
        lv_obj_set_style_shadow_width(b, 0, 0);
        const auto& p = kPresets[i];
        if (p.gradient) {
            lv_obj_set_style_bg_grad_dir(b, LV_GRAD_DIR_HOR, 0);
            lv_obj_set_style_bg_color(b, lv_color_from_u32(p.c1), 0);
            lv_obj_set_style_bg_grad_color(b, lv_color_from_u32(p.c2), 0);
            lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        } else {
            lv_obj_set_style_bg_grad_dir(b, LV_GRAD_DIR_NONE, 0);
            lv_obj_set_style_bg_color(b, lv_color_make(p.r, p.g, p.b), 0);
            lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        }
        lv_obj_set_user_data(b, reinterpret_cast<void*>(static_cast<intptr_t>(i)));
        lv_obj_add_event_cb(b, PresetBtnClicked, LV_EVENT_CLICKED, this);

        lv_obj_t* cap = lv_label_create(col);
        lv_label_set_text(cap, p.label);
        lv_obj_set_style_text_font(cap, text_font, 0);
        lv_obj_set_style_text_color(cap, lv_color_hex(0xCCCCCC), 0);
        lv_obj_set_style_text_align(cap, LV_TEXT_ALIGN_CENTER, 0);
    }

    clock_timer_ = lv_timer_create(TimeTickCallback, 1000, this);
    UpdateTitleTime();
    TimeTickCallback(clock_timer_);

    SyncWidgetsFromHardwareLocked();
    ClearPresetHighlightLocked();
    {
        auto* rgb = dynamic_cast<RgbLightingLed*>(Board::GetInstance().GetLed());
        uint8_t r = 0, g = 0, b = 0;
        if (rgb != nullptr && rgb->TryGetManualSolidSample(&r, &g, &b)) {
            SyncHueFromRgbLocked(r, g, b);
        } else {
            UpdateKnobFromHueLocked();
        }
    }
    lv_obj_update_layout(container_);

    is_visible_ = true;
    if (auto* lcd = dynamic_cast<LcdDisplay*>(display_)) {
        lcd->RefreshScreenAssumeLvglLocked();
    }
}

void LightControlUI::Hide() {
    if (!is_visible_) {
        return;
    }
    DisplayLockGuard lock(display_);
    LvglUiDeleteTimerSafe(clock_timer_);
    DestroyUI();
    is_visible_ = false;
}

void LightControlUI::DestroyUI() {
    for (auto*& p : preset_btns_) {
        p = nullptr;
    }
    preset_panel_ = nullptr;
    brightness_pct_label_ = nullptr;
    brightness_slider_ = nullptr;
    brightness_capsule_ = nullptr;
    music_rgb_mode_panel_ = nullptr;
    music_rgb_cycle_btn_ = nullptr;
    music_rgb_mode_label_ = nullptr;
    knob_ = nullptr;
    color_canvas_ = nullptr;
    wheel_wrap_ = nullptr;
    back_btn_ = nullptr;
    back_label_ = nullptr;
    title_time_label_ = nullptr;
    network_label_ = nullptr;
    battery_label_ = nullptr;
    status_bar_ = nullptr;
    if (container_ != nullptr && lv_obj_is_valid(container_)) {
        lv_obj_del(container_);
    }
    container_ = nullptr;
    screen_ = nullptr;

    if (wheel_buf_ != nullptr) {
        heap_caps_free(wheel_buf_);
        wheel_buf_ = nullptr;
    }
}
