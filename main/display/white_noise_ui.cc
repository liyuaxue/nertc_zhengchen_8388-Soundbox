#include "white_noise_ui.h"

#include "board.h"
#include "display.h"
#include "display/lcd_display.h"
#include "display/lvgl_display/lvgl_ui_styles.h"

#include <esp_log.h>
#include <font_awesome.h>
#include <lvgl.h>
#include <cstdio>
#include <cstring>
#include <ctime>

#if defined(CONFIG_USE_MUSIC_PLAYER)
#include "music_player/music_player.h"
#endif

static const char* TAG = "WhiteNoiseUI";

extern "C" {
extern const lv_image_dsc_t noise0;
extern const lv_image_dsc_t noise1;
extern const lv_image_dsc_t noise2;
extern const lv_image_dsc_t noise3;
extern const lv_image_dsc_t noise4;
extern const lv_image_dsc_t noise5;
}

namespace {

// 与宫格 index 0..5 一致：上排 rain/waves/flame，下排 stream/wind/insect；背景图为 emo_gif/noise0..noise5
static const lv_image_dsc_t* const kBuiltinNoiseCardBackgrounds[6] = {
    &noise0, &noise1, &noise2, &noise3, &noise4, &noise5,
};

// 与宫格 index 0..5 一致：上排 rain/waves/flame，下排 stream/wind/insect（仅底部标签，无图标）
static const char* kNoiseKeys[] = {"rain", "waves", "flame", "stream", "wind", "insect"};
static const char* kNoiseLabels[] = {"雨声", "海浪声", "火苗声", "溪流声", "风声", "虫鸣声"};
static const uint32_t kPlaceholderColors[] = {
    0x2A4A6A, 0x1A4A6A, 0x6A3A1A, 0x3A5A6A, 0x3A5F4A, 0x4A5A2A,
};

/** 时长芯片为 10/20/30；默认会话 10 分钟（与首枚芯片一致） */
static constexpr int kTimerPresetMins[3] = {10, 20, 30};
static constexpr const char* kTimerChipLabels[3] = {"10分钟", "20分钟", "30分钟"};
static constexpr int kSessionProgressScale = 1000;
static constexpr int kSessionProgressTrackWidthPct = 70;


static void StyleWhiteNoiseLineSlider(lv_obj_t* slider, lv_color_t unfilled, lv_color_t filled, bool session_progress) {
    if (slider == nullptr) {
        return;
    }
    const lv_coord_t track_h = session_progress ? 8 : 3;
    const lv_coord_t knob = session_progress ? 18 : 10;
    lv_obj_set_style_bg_color(slider, unfilled, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(slider, session_progress ? 4 : 2, LV_PART_MAIN);
    lv_obj_set_style_border_width(slider, session_progress ? 1 : 0, LV_PART_MAIN);
    lv_obj_set_style_border_color(slider, lv_color_hex(0x505050), LV_PART_MAIN);
    lv_obj_set_style_border_opa(slider, session_progress ? LV_OPA_40 : LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_height(slider, track_h, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(slider, session_progress ? 8 : 4, LV_PART_MAIN);

    lv_obj_set_style_bg_color(slider, filled, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(slider, session_progress ? 4 : 2, LV_PART_INDICATOR);

    lv_obj_set_style_bg_color(slider, filled, LV_PART_KNOB);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_KNOB);
    lv_obj_set_style_radius(slider, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_obj_set_style_border_width(slider, session_progress ? 2 : 0, LV_PART_KNOB);
    lv_obj_set_style_border_color(slider, lv_color_white(), LV_PART_KNOB);
    lv_obj_set_style_border_opa(slider, session_progress ? LV_OPA_70 : LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_shadow_width(slider, session_progress ? 3 : 0, LV_PART_KNOB);
    lv_obj_set_style_shadow_color(slider, lv_color_black(), LV_PART_KNOB);
    lv_obj_set_style_shadow_opa(slider, session_progress ? LV_OPA_40 : LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_width(slider, knob, LV_PART_KNOB);
    lv_obj_set_style_height(slider, knob, LV_PART_KNOB);
}

}  // namespace

WhiteNoiseUI::WhiteNoiseUI(LvglDisplay* display) : display_(display) {
    for (size_t i = 0; i < card_bg_src_.size(); ++i) {
        card_bg_src_[i] = kBuiltinNoiseCardBackgrounds[i];
    }
    noise_cards_.fill(nullptr);
    noise_card_bg_imgs_.fill(nullptr);
}

WhiteNoiseUI::~WhiteNoiseUI() {
    Hide();
    if (display_ != nullptr) {
        DisplayLockGuard lock(display_);
        LvglUiDeleteTimerSafe(clock_timer_);
        LvglUiDeleteTimerSafe(state_poll_timer_);
    }
}

void WhiteNoiseUI::SetNoiseCardBackground(int index, const lv_image_dsc_t* img) {
    if (index < 0 || index >= 6) {
        return;
    }
    card_bg_src_[static_cast<size_t>(index)] = img;
    if (!is_visible_) {
        return;
    }
    DisplayLockGuard lock(display_);
    lv_obj_t* card = noise_cards_[static_cast<size_t>(index)];
    lv_obj_t* bg_img = noise_card_bg_imgs_[static_cast<size_t>(index)];
    if (card == nullptr || !lv_obj_is_valid(card)) {
        return;
    }
    if (img != nullptr) {
        if (bg_img != nullptr && lv_obj_is_valid(bg_img)) {
            lv_image_set_src(bg_img, img);
            lv_image_set_inner_align(bg_img, LV_IMAGE_ALIGN_STRETCH);
            lv_obj_remove_flag(bg_img, LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_set_style_bg_opa(card, LV_OPA_TRANSP, 0);
    } else {
        if (bg_img != nullptr && lv_obj_is_valid(bg_img)) {
            lv_obj_add_flag(bg_img, LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_set_style_bg_color(card, lv_color_hex(kPlaceholderColors[static_cast<size_t>(index)]), 0);
        lv_obj_set_style_bg_opa(card, LV_OPA_80, 0);
    }
}

void WhiteNoiseUI::SetTheme(LvglTheme* theme) {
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
    if (back_label_ != nullptr) {
        lv_obj_set_style_text_color(back_label_, theme_->text_color(), 0);
        const lv_font_t* bf = theme_->large_icon_font() != nullptr && theme_->large_icon_font()->font() != nullptr
            ? theme_->large_icon_font()->font()
            : (theme_->icon_font() != nullptr ? theme_->icon_font()->font() : LV_FONT_DEFAULT);
        lv_obj_set_style_text_font(back_label_, bf, 0);
    }
    if (title_time_label_ != nullptr) {
        lv_obj_set_style_text_color(title_time_label_, theme_->text_color(), 0);
    }
    if (theme_->text_font() != nullptr) {
        const lv_font_t* tf = theme_->text_font()->font();
        if (vol_label_left_ != nullptr) {
            lv_label_set_long_mode(vol_label_left_, LV_LABEL_LONG_CLIP);
            lv_obj_set_style_text_font(vol_label_left_, tf, 0);
            lv_obj_set_style_text_color(vol_label_left_, theme_->text_color(), 0);
        }
        if (vol_label_right_ != nullptr) {
            lv_label_set_long_mode(vol_label_right_, LV_LABEL_LONG_CLIP);
            lv_obj_set_style_text_font(vol_label_right_, tf, 0);
            lv_obj_set_style_text_color(vol_label_right_, theme_->text_color(), 0);
        }
    }
    LvglUiApplyNetworkBatteryFonts(network_label_, battery_label_, theme_, theme_->text_color());
    ApplyTimerSelectionLocked();
    RefreshSelectionLocked();
    UpdateSessionProgressLabelsLocked();
}

void WhiteNoiseUI::ApplyExternalSession(const char* key, int minutes) {
    if (key == nullptr) {
        return;
    }
    int m = minutes;
    if (m < 1) {
        m = 1;
    }
    if (m > 120) {
        m = 120;
    }
    timer_minutes_ = m;
    timer_choice_index_ = -1;
    for (int i = 0; i < 3; ++i) {
        if (kTimerPresetMins[i] == m) {
            timer_choice_index_ = i;
            break;
        }
    }
    int sel = 0;
    for (int i = 0; i < 6; ++i) {
        if (strcmp(kNoiseKeys[static_cast<size_t>(i)], key) == 0) {
            sel = i;
            break;
        }
    }
    selected_index_ = sel;
    if (!is_visible_) {
        return;
    }
    DisplayLockGuard lock(display_);
    RefreshSelectionLocked();
    ApplyTimerSelectionLocked();
    UpdateSessionProgressLabelsLocked();
}

void WhiteNoiseUI::UpdateSessionProgressLabelsLocked() {
    const int total_sec = timer_minutes_ * 60;
    if (vol_label_left_ != nullptr && lv_obj_is_valid(vol_label_left_) && vol_label_right_ != nullptr &&
        lv_obj_is_valid(vol_label_right_)) {
        auto fmt_mmss = [](char* buf, size_t len, int sec) {
            if (sec < 0) {
                sec = 0;
            }
            const int m = sec / 60;
            const int s = sec % 60;
            snprintf(buf, len, "%d:%02d", m, s);
        };
        char rbuf[16];
        fmt_mmss(rbuf, sizeof(rbuf), total_sec);
        lv_label_set_text(vol_label_right_, rbuf);

        char lbuf[16];
#if defined(CONFIG_USE_MUSIC_PLAYER)
        if (MusicPlayer::GetInstance().IsWhiteNoiseActive() && play_session_start_ != 0) {
            const time_t now = time(nullptr);
            int elapsed = static_cast<int>(difftime(now, play_session_start_));
            if (elapsed < 0) {
                elapsed = 0;
            }
            if (elapsed > total_sec) {
                elapsed = total_sec;
            }
            fmt_mmss(lbuf, sizeof(lbuf), elapsed);
        } else {
            snprintf(lbuf, sizeof(lbuf), "00:00");
        }
#else
        snprintf(lbuf, sizeof(lbuf), "00:00");
#endif
        lv_label_set_text(vol_label_left_, lbuf);
    }
    RefreshSessionProgressSliderLocked();
}

void WhiteNoiseUI::RefreshSessionProgressSliderLocked() {
    if (session_progress_slider_ == nullptr || !lv_obj_is_valid(session_progress_slider_)) {
        return;
    }
    const lv_color_t tc = theme_ != nullptr ? theme_->text_color() : lv_color_white();
    const lv_color_t unfilled = lv_color_mix(tc, lv_color_hex(0x000000), 220);
#if defined(CONFIG_USE_MUSIC_PLAYER)
    const bool playing = MusicPlayer::GetInstance().IsWhiteNoiseActive();
#else
    const bool playing = false;
#endif
    lv_slider_set_range(session_progress_slider_, 0, kSessionProgressScale);

    int v = 0;
    if (playing) {
        const int total_sec = timer_minutes_ * 60;
        if (total_sec > 0) {
            int elapsed = 0;
#if defined(CONFIG_USE_MUSIC_PLAYER)
            if (play_session_start_ != 0) {
                const time_t now = time(nullptr);
                elapsed = static_cast<int>(difftime(now, play_session_start_));
                if (elapsed < 0) {
                    elapsed = 0;
                }
                if (elapsed > total_sec) {
                    elapsed = total_sec;
                }
            }
#endif
            if (elapsed <= 0) {
                v = 0;
            } else {
                v = (elapsed * kSessionProgressScale) / total_sec;
            }
        }
    }
    /* 未播放：仅展示 0%；白噪音页不提供音量调节 */
    StyleWhiteNoiseLineSlider(session_progress_slider_, unfilled, tc, true);
    lv_obj_remove_flag(session_progress_slider_, LV_OBJ_FLAG_CLICKABLE);

    lv_slider_set_value(session_progress_slider_, v, LV_ANIM_OFF);
    lv_obj_align(session_progress_slider_, LV_ALIGN_CENTER, 0, 0);
}

void WhiteNoiseUI::UpdateTitleTime() {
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

void WhiteNoiseUI::RefreshSelectionLocked() {
    for (int i = 0; i < 6; ++i) {
        lv_obj_t* c = noise_cards_[static_cast<size_t>(i)];
        if (c == nullptr || !lv_obj_is_valid(c)) {
            continue;
        }
        if (i == selected_index_) {
            lv_obj_set_style_border_width(c, 2, 0);
            lv_obj_set_style_border_color(c, lv_color_white(), 0);
            lv_obj_set_style_border_opa(c, LV_OPA_COVER, 0);
        } else {
            lv_obj_set_style_border_width(c, 0, 0);
            lv_obj_set_style_border_opa(c, LV_OPA_TRANSP, 0);
        }
    }
}

void WhiteNoiseUI::RefreshTransportLocked() {
#if defined(CONFIG_USE_MUSIC_PLAYER)
    const bool playing = MusicPlayer::GetInstance().IsWhiteNoiseActive();
#else
    const bool playing = false;
#endif
    if (play_pause_lbl_ == nullptr || !lv_obj_is_valid(play_pause_lbl_)) {
        return;
    }
    auto* icon_font = theme_ != nullptr ? theme_->icon_font()->font() : LV_FONT_DEFAULT;
    lv_obj_set_style_text_font(play_pause_lbl_, icon_font, 0);
    lv_label_set_text(play_pause_lbl_, playing ? FONT_AWESOME_PAUSE : FONT_AWESOME_PLAY);
}

void WhiteNoiseUI::ApplyTimerSelectionLocked() {
    const lv_color_t normal_tc = theme_ != nullptr ? theme_->text_color() : lv_color_white();
    for (int i = 0; i < 3; ++i) {
        lv_obj_t* chip = timer_chips_[static_cast<size_t>(i)];
        if (chip == nullptr || !lv_obj_is_valid(chip)) {
            continue;
        }
        const bool sel = (timer_minutes_ == kTimerPresetMins[i]);
        if (sel) {
            lv_obj_set_style_bg_color(chip, lv_color_hex(0x333333), 0);
            lv_obj_set_style_bg_opa(chip, LV_OPA_COVER, 0);
        } else {
            lv_obj_set_style_bg_opa(chip, LV_OPA_TRANSP, 0);
        }
        if (lv_obj_get_child_cnt(chip) > 0) {
            lv_obj_t* tlb = lv_obj_get_child(chip, 0);
            if (tlb != nullptr && lv_obj_check_type(tlb, &lv_label_class)) {
                lv_obj_set_style_text_color(tlb, sel ? lv_color_white() : normal_tc, 0);
            }
        }
    }
}

void WhiteNoiseUI::NoiseCardCallback(lv_event_t* e) {
    auto* ui = static_cast<WhiteNoiseUI*>(lv_event_get_user_data(e));
    lv_obj_t* card = static_cast<lv_obj_t*>(lv_event_get_target(e));
    if (ui == nullptr || card == nullptr) {
        return;
    }
    const int idx = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(card)));
    const int idx_clamped = idx < 0 ? 0 : (idx > 5 ? 5 : idx);

#if defined(CONFIG_USE_MUSIC_PLAYER)
    bool same_playing = false;
    bool do_switch = false;
    {
        DisplayLockGuard lock(ui->display_);
        ui->selected_index_ = idx_clamped;
        ui->RefreshSelectionLocked();
        if (MusicPlayer::GetInstance().IsWhiteNoiseActive()) {
            if (ui->playing_noise_index_ == idx_clamped) {
                same_playing = true;
            } else {
                do_switch = true;
            }
        }
    }
    if (same_playing) {
        return;
    }
    if (do_switch) {
        const int mins = ui->timer_minutes_;
        (void)MusicPlayer::GetInstance().PlayWhiteNoiseByKey(kNoiseKeys[static_cast<size_t>(idx_clamped)], mins);
        DisplayLockGuard lock(ui->display_);
        ui->playing_noise_index_ = idx_clamped;
        ui->play_session_start_ = time(nullptr);
        ui->RefreshTransportLocked();
        ui->UpdateSessionProgressLabelsLocked();
    }
#else
    DisplayLockGuard lock(ui->display_);
    ui->selected_index_ = idx_clamped;
    ui->RefreshSelectionLocked();
#endif
}

void WhiteNoiseUI::PlayPauseCallback(lv_event_t* e) {
    auto* ui = static_cast<WhiteNoiseUI*>(lv_event_get_user_data(e));
    if (ui == nullptr) {
        return;
    }
#if defined(CONFIG_USE_MUSIC_PLAYER)
    if (MusicPlayer::GetInstance().IsWhiteNoiseActive()) {
        MusicPlayer::GetInstance().StopWhiteNoise(false);
        ui->play_session_start_ = 0;
        ui->playing_noise_index_ = -1;
    } else {
        const int si = ui->selected_index_ < 0 ? 0 : (ui->selected_index_ > 5 ? 5 : ui->selected_index_);
        (void)MusicPlayer::GetInstance().PlayWhiteNoiseByKey(kNoiseKeys[static_cast<size_t>(si)], ui->timer_minutes_);
        ui->play_session_start_ = time(nullptr);
        ui->playing_noise_index_ = si;
    }
    {
        DisplayLockGuard lock(ui->display_);
        ui->RefreshTransportLocked();
        ui->UpdateSessionProgressLabelsLocked();
    }
#else
    (void)e;
    ESP_LOGW(TAG, "Music player not built in");
#endif
}

void WhiteNoiseUI::TimerChipCallback(lv_event_t* e) {
    auto* ui = static_cast<WhiteNoiseUI*>(lv_event_get_user_data(e));
    lv_obj_t* chip = static_cast<lv_obj_t*>(lv_event_get_target(e));
    if (ui == nullptr || chip == nullptr) {
        return;
    }
    const int idx = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(chip)));
    DisplayLockGuard lock(ui->display_);
    ui->timer_choice_index_ = idx;
    ui->timer_minutes_ = kTimerPresetMins[idx < 0 ? 0 : (idx > 2 ? 2 : idx)];
    ui->ApplyTimerSelectionLocked();
    ui->UpdateSessionProgressLabelsLocked();
}

void WhiteNoiseUI::WhiteNoisePollTimer(lv_timer_t* t) {
    auto* ui = static_cast<WhiteNoiseUI*>(lv_timer_get_user_data(t));
    if (ui == nullptr || ui->display_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(ui->display_);
    if (!ui->is_visible_) {
        return;
    }
    ui->RefreshTransportLocked();
    ui->UpdateSessionProgressLabelsLocked();
#if defined(CONFIG_USE_MUSIC_PLAYER)
    if (!MusicPlayer::GetInstance().IsWhiteNoiseActive()) {
        ui->play_session_start_ = 0;
        ui->playing_noise_index_ = -1;
    } else if (ui->play_session_start_ == 0) {
        ui->play_session_start_ = time(nullptr);
        ui->playing_noise_index_ = ui->selected_index_;
    }
#endif
}

void WhiteNoiseUI::TimeTickCallback(lv_timer_t* t) {
    auto* ui = static_cast<WhiteNoiseUI*>(lv_timer_get_user_data(t));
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
    ui->UpdateSessionProgressLabelsLocked();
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

void WhiteNoiseUI::BackButtonCallback(lv_event_t* e) {
    auto* ui = static_cast<WhiteNoiseUI*>(lv_event_get_user_data(e));
    if (ui != nullptr) {
        ui->RequestNavigateBack();
    }
}

void WhiteNoiseUI::OnSwipeRightNavigateBack() {
    Hide();
}

void WhiteNoiseUI::RequestNavigateBack() {
    if (!is_visible_) {
        return;
    }
    OnSwipeRightNavigateBack();
}

void WhiteNoiseUI::RaiseToForeground() {
    if (!is_visible_ || display_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(display_);
    if (container_ != nullptr && lv_obj_is_valid(container_)) {
        lv_obj_move_foreground(container_);
    }
    if (auto* lcd = dynamic_cast<LcdDisplay*>(display_)) {
        lcd->RefreshScreenAssumeLvglLocked();
    }
}

void WhiteNoiseUI::Show() {
    if (display_ == nullptr) {
        return;
    }
    if (auto* lcd = dynamic_cast<LcdDisplay*>(display_)) {
        lcd->DismissLauncherOverlayPagesExcept(LauncherOverlayKind::kWhiteNoise);
    }
    if (is_visible_) {
        RaiseToForeground();
        return;
    }
#if defined(CONFIG_USE_MUSIC_PLAYER)
    MusicPlayer::GetInstance().StopExclusiveSourcesForWhiteNoise();
#endif

    DisplayLockGuard lock(display_);

    if (theme_ == nullptr) {
        theme_ = static_cast<LvglTheme*>(display_->GetTheme());
    }
    if (theme_ == nullptr) {
        ESP_LOGE(TAG, "Theme is null");
        return;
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

    const lv_coord_t content_h = LV_VER_RES - sb_h;
    const int content_pad = (content_h <= 210) ? 4 : 8;
    /* 底部额外留白，避免圆角按键贴物理边框被裁切 */
    const int bottom_safe = (content_h <= 220) ? 16 : 12;
    const int pad_top = content_pad;
    const int pad_bottom = content_pad + bottom_safe;
    const int gap_blocks = (content_h <= 210) ? 6 : 10;
    /* 进度滑块圆钮需额外高度，避免父容器裁切 */
    const int vol_row_h = LV_MAX(static_cast<int>(text_font->line_height) + 12, 40);
    int play_sz = (content_h <= 210) ? 44 : 54;
    int chip_h = (content_h <= 210) ? 26 : 32;
    int est_ctrl_row = play_sz + 4;
    const int row_gap = (content_h <= 210) ? 6 : 8;
    const int gap_vol_above_ctrl = gap_blocks;
    const int gap_below_grid = gap_blocks;
    int max_grid_h = static_cast<int>(content_h) - pad_top - pad_bottom - gap_below_grid - vol_row_h -
        gap_vol_above_ctrl - est_ctrl_row - row_gap;
    int card_h = (max_grid_h - row_gap) / 2;
    while (card_h < 34 && play_sz > 38) {
        play_sz -= 4;
        chip_h = LV_MAX(24, chip_h - 2);
        est_ctrl_row = play_sz + 4;
        max_grid_h = static_cast<int>(content_h) - pad_top - pad_bottom - gap_below_grid - vol_row_h -
            gap_vol_above_ctrl - est_ctrl_row - row_gap;
        card_h = (max_grid_h - row_gap) / 2;
    }
    if (card_h < 34) {
        card_h = 34;
    }
    if (card_h > 88) {
        card_h = 88;
    }
    const int card_radius = LV_MIN(card_h / 2, 44);
    const int grid_pixel_h = 2 * card_h + row_gap;

    lv_obj_t* content = lv_obj_create(container_);
    lv_obj_set_size(content, LV_HOR_RES, content_h);
    lv_obj_set_pos(content, 0, sb_h);
    lv_obj_set_style_pad_top(content, pad_top, 0);
    lv_obj_set_style_pad_left(content, content_pad, 0);
    lv_obj_set_style_pad_right(content, content_pad, 0);
    lv_obj_set_style_pad_bottom(content, pad_bottom, 0);
    lv_obj_set_style_border_width(content, 0, 0);
    lv_obj_set_style_bg_opa(content, LV_OPA_TRANSP, 0);
    /* 自下而上排列：空间不足时优先裁顶部宫格，避免挡到底栏 */
    lv_obj_set_flex_flow(content, LV_FLEX_FLOW_COLUMN_REVERSE);
    lv_obj_set_style_pad_row(content, 0, 0);
    lv_obj_clear_flag(content, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(content, LV_OBJ_FLAG_GESTURE_BUBBLE);

    lv_obj_t* controls = lv_obj_create(content);
    lv_obj_set_width(controls, LV_PCT(100));
    lv_obj_set_height(controls, est_ctrl_row);
    lv_obj_set_style_bg_opa(controls, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(controls, 0, 0);
    lv_obj_set_flex_flow(controls, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(controls, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(controls, 10, 0);
    lv_obj_clear_flag(controls, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_grow(controls, 0);

    play_pause_btn_ = lv_btn_create(controls);
    lv_obj_set_size(play_pause_btn_, play_sz, play_sz);
    lv_obj_set_style_margin_left(play_pause_btn_, 6, 0);
    lv_obj_set_style_radius(play_pause_btn_, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(play_pause_btn_, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(play_pause_btn_, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(play_pause_btn_, PlayPauseCallback, LV_EVENT_CLICKED, this);
    play_pause_lbl_ = lv_label_create(play_pause_btn_);
    lv_obj_set_style_text_font(play_pause_lbl_, icon_font, 0);
    lv_obj_set_style_text_color(play_pause_lbl_, lv_color_black(), 0);
    lv_obj_center(play_pause_lbl_);
    lv_obj_clear_flag(play_pause_lbl_, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* mid = lv_obj_create(controls);
    lv_obj_set_flex_grow(mid, 1);
    lv_obj_set_height(mid, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(mid, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(mid, 0, 0);
    lv_obj_set_style_pad_all(mid, 0, 0);
    lv_obj_set_flex_flow(mid, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(mid, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(mid, 8, 0);
    lv_obj_clear_flag(mid, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* timer_icon = lv_label_create(mid);
    lv_label_set_text(timer_icon, FONT_AWESOME_CLOCK);
    lv_obj_set_style_text_font(timer_icon, icon_font, 0);
    lv_obj_set_style_text_color(timer_icon, theme_->text_color(), 0);

    for (int i = 0; i < 3; ++i) {
        lv_obj_t* chip = lv_btn_create(mid);
        timer_chips_[static_cast<size_t>(i)] = chip;
        lv_obj_set_height(chip, chip_h);
        lv_obj_set_style_pad_hor(chip, (content_h <= 210) ? 8 : 14, 0);
        lv_obj_set_style_radius(chip, chip_h / 2, 0);
        lv_obj_set_user_data(chip, reinterpret_cast<void*>(static_cast<intptr_t>(i)));
        lv_obj_add_event_cb(chip, TimerChipCallback, LV_EVENT_CLICKED, this);
        lv_obj_t* tlb = lv_label_create(chip);
        lv_label_set_text(tlb, kTimerChipLabels[static_cast<size_t>(i)]);
        lv_obj_set_style_text_font(tlb, text_font, 0);
        lv_obj_set_style_text_color(tlb, theme_->text_color(), 0);
        lv_obj_center(tlb);
        lv_obj_clear_flag(tlb, LV_OBJ_FLAG_CLICKABLE);
    }

    lv_obj_t* vol_row = lv_obj_create(content);
    lv_obj_set_width(vol_row, LV_PCT(100));
    lv_obj_set_height(vol_row, vol_row_h);
    lv_obj_add_flag(vol_row, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    lv_obj_set_style_margin_bottom(vol_row, gap_vol_above_ctrl, 0);
    lv_obj_set_style_bg_opa(vol_row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(vol_row, 0, 0);
    lv_obj_set_style_pad_all(vol_row, 0, 0);
    lv_obj_set_flex_flow(vol_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(vol_row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(vol_row, 6, 0);
    lv_obj_clear_flag(vol_row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_grow(vol_row, 0);

    vol_label_left_ = lv_label_create(vol_row);
    lv_label_set_text(vol_label_left_, "00:00");
    lv_label_set_long_mode(vol_label_left_, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_font(vol_label_left_, text_font, 0);
    lv_obj_set_style_text_color(vol_label_left_, theme_->text_color(), 0);
    /* 单行裁剪；略宽于「120:00」，缩短中间轨道以免挤压换行 */
    lv_obj_set_style_min_width(vol_label_left_, 56, 0);
    lv_obj_set_style_max_width(vol_label_left_, 56, 0);
    lv_obj_set_style_text_align(vol_label_left_, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_set_flex_grow(vol_label_left_, 0);

    lv_obj_t* vol_gap_left = lv_obj_create(vol_row);
    lv_obj_set_style_bg_opa(vol_gap_left, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(vol_gap_left, 0, 0);
    lv_obj_set_style_pad_all(vol_gap_left, 0, 0);
    lv_obj_clear_flag(vol_gap_left, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_grow(vol_gap_left, 1);

    lv_obj_t* slider_track = lv_obj_create(vol_row);
    lv_obj_set_height(slider_track, LV_SIZE_CONTENT);
    lv_obj_set_width(slider_track, LV_PCT(kSessionProgressTrackWidthPct));
    lv_obj_set_flex_grow(slider_track, 0);
    lv_obj_add_flag(slider_track, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    lv_obj_set_style_min_height(slider_track, 36, 0);
    lv_obj_set_style_bg_opa(slider_track, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(slider_track, 0, 0);
    lv_obj_set_style_pad_all(slider_track, 0, 0);
    lv_obj_clear_flag(slider_track, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* vol_gap_right = lv_obj_create(vol_row);
    lv_obj_set_style_bg_opa(vol_gap_right, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(vol_gap_right, 0, 0);
    lv_obj_set_style_pad_all(vol_gap_right, 0, 0);
    lv_obj_clear_flag(vol_gap_right, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_grow(vol_gap_right, 1);

    session_progress_slider_ = lv_slider_create(slider_track);
    lv_obj_set_width(session_progress_slider_, LV_PCT(100));
    lv_slider_set_range(session_progress_slider_, 0, kSessionProgressScale);
    lv_slider_set_value(session_progress_slider_, 0, LV_ANIM_OFF);
    {
        const lv_color_t tc = theme_->text_color();
        const lv_color_t unfilled = lv_color_mix(tc, lv_color_hex(0x000000), 220);
        StyleWhiteNoiseLineSlider(session_progress_slider_, unfilled, tc, true);
    }
    lv_obj_remove_flag(session_progress_slider_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(session_progress_slider_, LV_ALIGN_CENTER, 0, 0);

    vol_label_right_ = lv_label_create(vol_row);
    lv_label_set_text(vol_label_right_, "0:00");
    lv_label_set_long_mode(vol_label_right_, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_font(vol_label_right_, text_font, 0);
    lv_obj_set_style_text_color(vol_label_right_, theme_->text_color(), 0);
    lv_obj_set_style_min_width(vol_label_right_, 56, 0);
    lv_obj_set_style_max_width(vol_label_right_, 56, 0);
    lv_obj_set_style_text_align(vol_label_right_, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_flex_grow(vol_label_right_, 0);

    lv_obj_t* grid_bottom_spacer = lv_obj_create(content);
    lv_obj_set_style_min_height(grid_bottom_spacer, 0, 0);
    lv_obj_set_flex_grow(grid_bottom_spacer, 1);
    lv_obj_set_style_bg_opa(grid_bottom_spacer, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(grid_bottom_spacer, 0, 0);
    lv_obj_set_style_pad_all(grid_bottom_spacer, 0, 0);
    lv_obj_clear_flag(grid_bottom_spacer, LV_OBJ_FLAG_SCROLLABLE);

    grid_ = lv_obj_create(content);
    lv_obj_set_width(grid_, LV_PCT(100));
    lv_obj_set_height(grid_, grid_pixel_h);
    lv_obj_set_style_margin_bottom(grid_, gap_below_grid, 0);
    lv_obj_set_flex_grow(grid_, 0);
    lv_obj_set_style_bg_opa(grid_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(grid_, 0, 0);
    lv_obj_set_style_pad_all(grid_, 0, 0);
    lv_obj_set_flex_flow(grid_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(grid_, row_gap, 0);
    lv_obj_clear_flag(grid_, LV_OBJ_FLAG_SCROLLABLE);

    for (int row = 0; row < 2; ++row) {
        lv_obj_t* row_obj = lv_obj_create(grid_);
        lv_obj_set_width(row_obj, LV_PCT(100));
        lv_obj_set_height(row_obj, card_h);
        lv_obj_set_style_bg_opa(row_obj, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(row_obj, 0, 0);
        lv_obj_set_flex_flow(row_obj, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row_obj, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(row_obj, (content_h <= 210) ? 6 : 10, 0);
        lv_obj_clear_flag(row_obj, LV_OBJ_FLAG_SCROLLABLE);
        for (int col = 0; col < 3; ++col) {
            const int i = row * 3 + col;
            lv_obj_t* card = lv_obj_create(row_obj);
            noise_cards_[static_cast<size_t>(i)] = card;
            lv_obj_set_height(card, card_h);
            lv_obj_set_flex_grow(card, 1);
            lv_obj_set_style_radius(card, card_radius, 0);
            lv_obj_set_style_clip_corner(card, true, 0);
            lv_obj_set_style_pad_all(card, 0, 0);
            lv_obj_set_style_bg_opa(card, LV_OPA_TRANSP, 0);

            lv_obj_t* bg_img = lv_image_create(card);
            noise_card_bg_imgs_[static_cast<size_t>(i)] = bg_img;
            lv_obj_set_width(bg_img, LV_PCT(100));
            lv_obj_set_height(bg_img, LV_PCT(100));
            lv_obj_align(bg_img, LV_ALIGN_TOP_LEFT, 0, 0);
            lv_obj_clear_flag(bg_img, LV_OBJ_FLAG_CLICKABLE);
            if (card_bg_src_[static_cast<size_t>(i)] != nullptr) {
                lv_image_set_src(bg_img, card_bg_src_[static_cast<size_t>(i)]);
                lv_image_set_inner_align(bg_img, LV_IMAGE_ALIGN_STRETCH);
                lv_obj_remove_flag(bg_img, LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_add_flag(bg_img, LV_OBJ_FLAG_HIDDEN);
                lv_obj_set_style_bg_color(card, lv_color_hex(kPlaceholderColors[static_cast<size_t>(i)]), 0);
                lv_obj_set_style_bg_opa(card, LV_OPA_80, 0);
            }
            lv_obj_set_style_border_width(card, 0, 0);
            lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_user_data(card, reinterpret_cast<void*>(static_cast<intptr_t>(i)));
            lv_obj_add_event_cb(card, NoiseCardCallback, LV_EVENT_CLICKED, this);

            lv_obj_t* cap = lv_label_create(card);
            lv_label_set_text(cap, kNoiseLabels[static_cast<size_t>(i)]);
            lv_obj_set_style_text_font(cap, text_font, 0);
            lv_obj_set_style_text_color(cap, lv_color_white(), 0);
            lv_obj_set_style_text_align(cap, LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_center(cap);
            lv_obj_clear_flag(cap, LV_OBJ_FLAG_CLICKABLE);
        }
    }

    clock_timer_ = lv_timer_create(TimeTickCallback, 1000, this);
    state_poll_timer_ = lv_timer_create(WhiteNoisePollTimer, 500, this);
    UpdateTitleTime();
    TimeTickCallback(clock_timer_);
    ApplyTimerSelectionLocked();
    RefreshSelectionLocked();
    RefreshTransportLocked();
    UpdateSessionProgressLabelsLocked();

    is_visible_ = true;
    if (auto* lcd = dynamic_cast<LcdDisplay*>(display_)) {
        lcd->RefreshScreenAssumeLvglLocked();
    }
}

void WhiteNoiseUI::Hide() {
    if (!is_visible_) {
        return;
    }
#if defined(CONFIG_USE_MUSIC_PLAYER)
    MusicPlayer::GetInstance().StopWhiteNoise(false);
#endif
    play_session_start_ = 0;
    playing_noise_index_ = -1;
    DisplayLockGuard lock(display_);
    LvglUiDeleteTimerSafe(clock_timer_);
    LvglUiDeleteTimerSafe(state_poll_timer_);
    DestroyUI();
    is_visible_ = false;
}

void WhiteNoiseUI::DestroyUI() {
    noise_cards_.fill(nullptr);
    noise_card_bg_imgs_.fill(nullptr);
    grid_ = nullptr;
    play_pause_btn_ = nullptr;
    play_pause_lbl_ = nullptr;
    for (auto*& c : timer_chips_) {
        c = nullptr;
    }
    session_progress_slider_ = nullptr;
    vol_label_left_ = nullptr;
    vol_label_right_ = nullptr;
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
}
