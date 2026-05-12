#include "music_player_ui.h"

#include "application.h"
#include "display.h"
#include "display/lcd_display.h"
#include "display/lvgl_display/lvgl_ui_styles.h"
#include "board.h"
#include "led/rgb_lighting_led.h"
#include "music_rgb_lighting_prefs.h"
#ifdef CONFIG_USE_MUSIC_PLAYER
#include "music_player/music_player.h"
#endif
#if defined(CONFIG_BOARD_TYPE_ZHENGCHEN_QUDOU)
#include "boards/zhengchen-qudou/wt2605c_bluetooth_controller.h"
#endif

#include <esp_log.h>
#include <font_awesome.h>
#include <lvgl.h>
#include <cstdio>

extern const lv_img_dsc_t idle0;

static const char* TAG = "MusicPlayerUI";

namespace {

void OnMusicTopBackClicked(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    auto* ui = static_cast<MusicPlayerUI*>(lv_event_get_user_data(e));
    if (ui != nullptr) {
        ui->RequestNavigateBack();
    }
}

}  // namespace

/// Font Awesome 图标标签（使用主题 icon / large_icon 字体）
static void ApplyMusicFaIconFont(lv_obj_t* lbl, const LvglTheme* theme, lv_color_t icon_color) {
    if (lbl == nullptr || theme == nullptr) {
        return;
    }
    const lv_font_t* text_font = theme->text_font()->font();
    const lv_font_t* icon_font = theme->icon_font()->font();
    const lv_font_t* large_icon_font = theme->large_icon_font()->font();
    if (text_font == nullptr || icon_font == nullptr || large_icon_font == nullptr) {
        return;
    }
    const lv_font_t* icon_choice =
        (text_font->line_height >= 40) ? large_icon_font : icon_font;
    lv_obj_set_style_text_font(lbl, icon_choice, 0);
    lv_obj_set_style_text_color(lbl, icon_color, 0);
}

static bool ParseMmSs(const std::string& value, int& out_sec) {
    if (value.size() != 5 || value[2] != ':') {
        return false;
    }
    if (value[0] < '0' || value[0] > '9' ||
        value[1] < '0' || value[1] > '9' ||
        value[3] < '0' || value[3] > '9' ||
        value[4] < '0' || value[4] > '9') {
        return false;
    }
    const int mm = (value[0] - '0') * 10 + (value[1] - '0');
    const int ss = (value[3] - '0') * 10 + (value[4] - '0');
    if (ss < 0 || ss > 59) {
        return false;
    }
    out_sec = mm * 60 + ss;
    return true;
}

MusicPlayerUI::MusicPlayerUI(LvglDisplay* display)
    : display_(display) {
}

MusicPlayerUI::~MusicPlayerUI() {
#if defined(CONFIG_USE_MUSIC_PLAYER)
    MusicPlayer::SetMusicUIActive(false);
#endif
    if (display_ != nullptr) {
        DisplayLockGuard lock(display_);
        LvglUiDeleteTimerSafe(progress_timer_);
        LvglUiDeleteTimerSafe(hint_popup_timer_);
        DestroyUI();
    }
    is_visible_ = false;
}

void MusicPlayerUI::Show() {
    music_source_modal_used_this_show_ = false;

    if (is_visible_) {
        if (container_ != nullptr && lv_obj_is_valid(container_)) {
#if defined(CONFIG_USE_MUSIC_PLAYER)
            MusicPlayer::SetMusicUIActive(true);
#endif
#if defined(CONFIG_BOARD_TYPE_ZHENGCHEN_QUDOU)
            if (Wt2605cBluetoothController::Instance() != nullptr &&
                Wt2605cBluetoothController::Instance()->IsBluetoothLinkUpCached()) {
                HideHintPopup();
            }
#endif
            return;
        }
        Hide();
    }

    if (display_ == nullptr) {
        ESP_LOGE(TAG, "Display is null, cannot show music UI");
        return;
    }

    if (auto* lcd = dynamic_cast<LcdDisplay*>(display_)) {
        lcd->DismissLauncherOverlayPagesExcept(LauncherOverlayKind::kMusicPlayer);
    }

    DisplayLockGuard lock(display_);

    if (theme_ == nullptr) {
        theme_ = static_cast<LvglTheme*>(display_->GetTheme());
    }

    const bool reuse_widgets = (container_ != nullptr && lv_obj_is_valid(container_));
    if (!reuse_widgets) {
        if (container_ != nullptr) {
            DestroyUI();
        }
        CreateUI();
        // 首次创建：默认未播放态
        elapsed_sec_ = 0;
        current_time_text_.assign("--:--");
        total_time_text_.assign("--:--");
        auto_progress_enabled_ = false;
    } else {
        // 从时钟页返回：保留文案/进度状态，仅恢复可见性与动画（避免整页 Destroy/Create 卡顿）
        lv_obj_remove_flag(container_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(container_);
        if (mode_mascot_gif_ && mode_mascot_gif_->IsLoaded()) {
            mode_mascot_gif_->Start();
        }
    }

    is_visible_ = true;

    // 启动进度定时器（每秒刷新一次）
    if (progress_timer_ == nullptr) {
        progress_timer_ = lv_timer_create(
            [](lv_timer_t* timer) {
                auto* ui = static_cast<MusicPlayerUI*>(lv_timer_get_user_data(timer));
                if (ui != nullptr) {
                    ui->OnProgressTimerTick();
                }
            },
            1000,
            this);
    }

    UpdateLayout();

    // 确保底栏（含模式气泡）叠在时间行之上，避免局部重绘时顶边像被「当前时间」挡住
    if (mode_switch_cluster_ != nullptr && lv_obj_is_valid(mode_switch_cluster_)) {
        lv_obj_t* bottom_bar = lv_obj_get_parent(mode_switch_cluster_);
        if (bottom_bar != nullptr && lv_obj_is_valid(bottom_bar)) {
            lv_obj_move_foreground(bottom_bar);
        }
    }

    MaybeShowMusicSourcePickerModal();

#if defined(CONFIG_BOARD_TYPE_ZHENGCHEN_QUDOU)
    // 再次进入时模组可能尚未上报 +EDRCONNSTA，但链路已建立：清掉上次「请连接」常驻弹窗
    if (Wt2605cBluetoothController::Instance() != nullptr &&
        Wt2605cBluetoothController::Instance()->IsBluetoothLinkUpCached()) {
        HideHintPopupLocked();
    }
#endif

#if defined(CONFIG_USE_MUSIC_PLAYER)
    MusicPlayer::SetMusicUIActive(true);
    SyncPlayPauseIconFromMusicPlayerStateNoLock();
#endif

    if (top_back_btn_ != nullptr) {
        lv_obj_move_foreground(top_back_btn_);
    }

    if (auto* lcd = dynamic_cast<LcdDisplay*>(display_)) {
        lcd->RefreshScreenAssumeLvglLocked();
    }
}

void MusicPlayerUI::RequestNavigateBack() {
    if (!is_visible_) {
        return;
    }
    OnSwipeRightNavigateBack();
}

void MusicPlayerUI::OnProgressTimerTick() {
    if (!IsVisible() || display_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(display_);
    if (!IsVisible() || container_ == nullptr || !lv_obj_is_valid(container_)) {
        return;
    }
    SetTimes("", "");
}

void MusicPlayerUI::OnSwipeRightNavigateBack() {
    Hide();
}

void MusicPlayerUI::Hide() {
    if (!is_visible_) {
        return;
    }

#if defined(CONFIG_USE_MUSIC_PLAYER)
    Application::GetInstance().Schedule([]() {
        MusicPlayer::GetInstance().PauseOnlineMusicWhenLeavingUi();
    });
    MusicPlayer::SetMusicUIActive(false);
#endif

    if (display_ == nullptr) {
        is_visible_ = false;
        return;
    }

    DisplayLockGuard lock(display_);

    LvglUiDeleteTimerSafe(progress_timer_);
    LvglUiDeleteTimerSafe(hint_popup_timer_);

    if (mode_mascot_gif_) {
        mode_mascot_gif_->Stop();
    }
    if (container_ != nullptr && lv_obj_is_valid(container_)) {
        lv_obj_add_flag(container_, LV_OBJ_FLAG_HIDDEN);
    }

    is_visible_ = false;
}

void MusicPlayerUI::SetTheme(LvglTheme* theme) {
    theme_ = theme;
    if (theme_ == nullptr || container_ == nullptr || !lv_obj_is_valid(container_)) {
        return;
    }

    DisplayLockGuard lock(display_);

    lvgl_ui_styles_apply_theme(theme_);

    auto text_font = theme_->text_font()->font();
    if (text_font == nullptr) {
        return;
    }

    lv_color_t bg_color = theme_->background_color();
    lv_color_t text_color = theme_->text_color();

    // 根容器背景
    if (container_ != nullptr) {
        if (theme_->background_image() != nullptr) {
            lv_obj_set_style_bg_image_src(container_, theme_->background_image()->image_dsc(), 0);
        } else {
            lv_obj_set_style_bg_image_src(container_, nullptr, 0);
            lv_obj_set_style_bg_color(container_, bg_color, 0);
        }
    }

    if (song_panel_ != nullptr) {
        lv_obj_set_style_bg_color(song_panel_, text_color, 0);
        lv_obj_set_style_bg_opa(song_panel_, LV_OPA_10, 0);
        lv_obj_set_style_border_color(song_panel_, theme_->border_color(), 0);
    }
    if (progress_track_shell_ != nullptr) {
        lv_obj_set_style_border_color(progress_track_shell_, theme_->border_color(), 0);
        lv_obj_set_style_outline_color(progress_track_shell_,
                                       lv_color_mix(theme_->border_color(), bg_color, 160), 0);
    }

    // 歌曲标题 + 歌手
    if (title_label_ != nullptr) {
        lv_obj_set_style_text_color(title_label_, text_color, 0);
        lv_obj_set_style_text_font(title_label_, text_font, 0);
    }
    if (artist_label_ != nullptr) {
        lv_obj_set_style_text_color(artist_label_, lv_color_mix(text_color, bg_color, 192), 0);
        lv_obj_set_style_text_font(artist_label_, text_font, 0);
    }

    // 时间标签
    if (current_time_label_ != nullptr) {
        lv_obj_set_style_text_color(current_time_label_, lv_color_mix(text_color, bg_color, 210), 0);
        lv_obj_set_style_text_font(current_time_label_, text_font, 0);
    }
    if (total_time_label_ != nullptr) {
        lv_obj_set_style_text_color(total_time_label_, lv_color_mix(text_color, bg_color, 210), 0);
        lv_obj_set_style_text_font(total_time_label_, text_font, 0);
    }
    const lv_color_t nav_fill = lv_color_mix(text_color, bg_color, 236);
    if (prev_btn_ != nullptr) {
        lv_obj_set_style_bg_color(prev_btn_, nav_fill, 0);
    }
    if (next_btn_ != nullptr) {
        lv_obj_set_style_bg_color(next_btn_, nav_fill, 0);
    }
    if (play_pause_btn_ != nullptr) {
        lv_obj_set_style_bg_color(play_pause_btn_, nav_fill, 0);
        lv_obj_set_style_shadow_color(play_pause_btn_, lv_color_hex(0x00ACC1), 0);
    }

    const lv_color_t nav_icon_color = lv_color_hex(0x00ACC1);
    ApplyMusicFaIconFont(prev_icon_label_, theme_, nav_icon_color);
    ApplyMusicFaIconFont(next_icon_label_, theme_, nav_icon_color);
    ApplyMusicFaIconFont(play_pause_icon_label_, theme_, nav_icon_color);

    if (mode_hint_bubble_ != nullptr) {
        const lv_color_t assistant_bubble = theme_->assistant_bubble_color();
        const lv_color_t bubble_border = theme_->border_color();
        lv_obj_set_style_bg_color(mode_hint_bubble_, assistant_bubble, 0);
        lv_obj_set_style_border_color(mode_hint_bubble_, bubble_border, 0);
    }
    if (mode_hint_label_ != nullptr) {
        lv_obj_set_style_text_color(mode_hint_label_, text_color, 0);
        lv_obj_set_style_text_font(mode_hint_label_, text_font, 0);
    }
    if (top_back_label_ != nullptr && theme_->large_icon_font() != nullptr &&
        theme_->large_icon_font()->font() != nullptr) {
        lv_obj_set_style_text_font(top_back_label_, theme_->large_icon_font()->font(), 0);
        lv_obj_set_style_text_color(top_back_label_, text_color, 0);
    } else if (top_back_label_ != nullptr && theme_->icon_font() != nullptr &&
               theme_->icon_font()->font() != nullptr) {
        lv_obj_set_style_text_font(top_back_label_, theme_->icon_font()->font(), 0);
        lv_obj_set_style_text_color(top_back_label_, text_color, 0);
    }
}

void MusicPlayerUI::SetSongInfo(const std::string& title, const std::string& artist) {
    song_title_ = title;
    song_artist_ = artist;

    DisplayLockGuard lock(display_);
    // ESP_LOGI(TAG, "SetSongInfo title='%s' artist='%s'", song_title_.c_str(), song_artist_.c_str());

    if (title_label_ != nullptr) {
        lv_label_set_text(title_label_, song_title_.c_str());
    }

    if (artist_label_ != nullptr) {
        if (!song_artist_.empty()) {
            lv_label_set_text(artist_label_, song_artist_.c_str());
            lv_obj_clear_flag(artist_label_, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_label_set_text(artist_label_, "");
            lv_obj_add_flag(artist_label_, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

void MusicPlayerUI::SetProgress(float progress) {
    if (progress < 0.0f) progress = 0.0f;
    if (progress > 1.0f) progress = 1.0f;
    progress_ = progress;

    if (!is_visible_ || progress_bar_ == nullptr) {
        return;
    }

    DisplayLockGuard lock(display_);
    int32_t value = static_cast<int32_t>(progress_ * 100.0f + 0.5f);
    lv_slider_set_value(progress_bar_, value, LV_ANIM_OFF);
}

void MusicPlayerUI::SetTimes(const std::string& current_time, const std::string& total_time) {
   
    if (!current_time.empty()) {
        current_time_text_ = current_time;
        int parsed_sec = 0;
        if (ParseMmSs(current_time_text_, parsed_sec)) {
            elapsed_sec_ = parsed_sec;
            auto_progress_enabled_ = true;
        } else {
            auto_progress_enabled_ = false;
        }
    } else {
        if (auto_progress_enabled_) {
            elapsed_sec_++;
            int m = elapsed_sec_ / 60;
            int s = elapsed_sec_ % 60;

            char buf[9];
            snprintf(buf, sizeof(buf), "%02d:%02d", m % 100, s);
            current_time_text_.assign(buf);
        }
    }

    if (!total_time.empty()) {
        total_time_text_ = total_time;
        if (total_time_text_ == "--:--") {
            auto_progress_enabled_ = false;
        }
    } else if (total_sec_ <= 0) {
        total_time_text_ = "--:--";
    }

    if (!is_visible_) {
        return;
    }

    DisplayLockGuard lock(display_);
    if (current_time_label_ != nullptr) {
        lv_label_set_text(current_time_label_, current_time_text_.c_str());
    }
    if (total_time_label_ != nullptr) {
        lv_label_set_text(total_time_label_, total_time_text_.c_str());
    }

    // 根据当前与总时长更新进度条
    if (progress_bar_ != nullptr) {
        if (total_sec_ > 0) {
            float p = static_cast<float>(elapsed_sec_) / static_cast<float>(total_sec_);
            if (p < 0.0f) p = 0.0f;
            if (p > 1.0f) p = 1.0f;
            SetProgress(p);
        } else {
            // 未知总时长时，做一个比较缓慢的循环动画（约 200 秒一圈）
            int cycle = elapsed_sec_ % 200;
            float p = static_cast<float>(cycle) / 200.0f;
            SetProgress(p);
        }
    }

}

void MusicPlayerUI::SetTotalDurationSeconds(int total_sec) {
    if (total_sec <= 0) {
        return;
    }
    total_sec_ = total_sec;

    int m = total_sec_ / 60;
    int s = total_sec_ % 60;
    char buf[9];
    snprintf(buf, sizeof(buf), "%02d:%02d", m % 100, s);
    total_time_text_.assign(buf);

    if (!is_visible_) {
        return;
    }

    DisplayLockGuard lock(display_);
    if (total_time_label_ != nullptr) {
        lv_label_set_text(total_time_label_, total_time_text_.c_str());
    }
}

void MusicPlayerUI::SetStatusText(const std::string& text) {
    status_text_ = text.empty() ? "网易AI音乐" : text;
}

bool MusicPlayerUI::IsHintPopupVisible() const {
    if (!is_visible_ || hint_popup_ == nullptr) {
        return false;
    }
    return !lv_obj_has_flag(hint_popup_, LV_OBJ_FLAG_HIDDEN);
}

void MusicPlayerUI::HideHintPopup() {
    if (!is_visible_ || hint_popup_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(display_);
    HideHintPopupLocked();
}

void MusicPlayerUI::HideHintPopupLocked() {
    if (!is_visible_ || hint_popup_ == nullptr) {
        return;
    }
    lv_obj_add_flag(hint_popup_, LV_OBJ_FLAG_HIDDEN);
    if (hint_popup_timer_ != nullptr) {
        lv_timer_pause(hint_popup_timer_);
    }
}

void MusicPlayerUI::ShowHintPopup(const char* text, int duration_ms) {
    if (!is_visible_ || hint_popup_ == nullptr || hint_label_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(display_);
    ShowHintPopupLocked(text, duration_ms);
}

void MusicPlayerUI::ShowHintPopupLocked(const char* text, int duration_ms) {
    if (!is_visible_ || hint_popup_ == nullptr || hint_label_ == nullptr) {
        return;
    }
    lv_label_set_text(hint_label_, (text == nullptr) ? "" : text);
    lv_obj_clear_flag(hint_popup_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(hint_popup_);
    if (top_back_btn_ != nullptr) {
        lv_obj_move_foreground(top_back_btn_);
    }
    if (duration_ms <= 0) {
        if (hint_popup_timer_ != nullptr) {
            lv_timer_pause(hint_popup_timer_);
        }
        return;
    }
    if (duration_ms < 200) {
        duration_ms = 200;
    }
    if (hint_popup_timer_ == nullptr) {
        hint_popup_timer_ = lv_timer_create(
            [](lv_timer_t* timer) {
                auto* ui = static_cast<MusicPlayerUI*>(lv_timer_get_user_data(timer));
                if (ui == nullptr || ui->hint_popup_ == nullptr) {
                    return;
                }
                lv_obj_add_flag(ui->hint_popup_, LV_OBJ_FLAG_HIDDEN);
            },
            duration_ms,
            this);
        // Keep timer object alive; we manage deletion in Hide().
        lv_timer_set_auto_delete(hint_popup_timer_, false);
    } else {
        lv_timer_set_period(hint_popup_timer_, duration_ms);
        lv_timer_set_user_data(hint_popup_timer_, this);
    }
    lv_timer_set_repeat_count(hint_popup_timer_, 1);
    lv_timer_resume(hint_popup_timer_);
    lv_timer_reset(hint_popup_timer_);
}

void MusicPlayerUI::ApplyModeSwitchPlaceholderUi(bool to_bluetooth) {
    if (!is_visible_ || display_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(display_);
    ApplyModeSwitchPlaceholderUiLocked(to_bluetooth);
}

void MusicPlayerUI::ApplyModeSwitchPlaceholderUiLocked(bool to_bluetooth) {
    if (!is_visible_ || display_ == nullptr) {
        return;
    }

    bt_last_title_.clear();
    bt_last_lyric_.clear();
    bt_last_cur_sec_ = -1;
    bt_last_total_sec_ = -9999;
    if (bt_music_rgb_active_) {
        if (auto* rgb_led = dynamic_cast<RgbLightingLed*>(Board::GetInstance().GetLed())) {
            rgb_led->SetPower(false);
        }
        bt_music_rgb_active_ = false;
    }

    total_sec_ = 0;
    elapsed_sec_ = 0;
    progress_ = 0.0f;
    auto_progress_enabled_ = false;
    current_time_text_.assign("--:--");
    total_time_text_.assign("--:--");

    if (to_bluetooth) {
        status_text_ = "AI蓝牙音乐";
        song_title_ = "AI蓝牙音乐";
        song_artist_ = "等待连接中...";
    } else {
        status_text_ = "网易AI音乐";
        song_title_ = "网易云音乐";
        song_artist_ = "语音点歌或按播放键播放";
    }

    if (title_label_ != nullptr) {
        lv_label_set_text(title_label_, song_title_.c_str());
    }
    if (artist_label_ != nullptr) {
        lv_label_set_text(artist_label_, song_artist_.c_str());
        lv_obj_clear_flag(artist_label_, LV_OBJ_FLAG_HIDDEN);
    }
    if (current_time_label_ != nullptr) {
        lv_label_set_text(current_time_label_, current_time_text_.c_str());
    }
    if (total_time_label_ != nullptr) {
        lv_label_set_text(total_time_label_, total_time_text_.c_str());
    }
    if (progress_bar_ != nullptr) {
        lv_slider_set_value(progress_bar_, 0, LV_ANIM_OFF);
    }

#if defined(CONFIG_USE_MUSIC_PLAYER)
    SyncPlayPauseIconFromMusicPlayerStateNoLock();
#endif
}

void MusicPlayerUI::UpdateBluetoothPlaybackState(const std::string& music_name,
                                                 const std::string& lyric,
                                                 int cur_time_sec,
                                                 int total_time_sec,
                                                 const std::string* bt_status_raw) {
#if defined(CONFIG_BOARD_TYPE_ZHENGCHEN_QUDOU)
    if (!Wt2605cBluetoothController::IsBluetoothSessionActive()) {
        return;
    }
#endif
    const std::string display_title = music_name.empty()
        ? (bt_last_title_.empty() ? "Bluetooth Music" : bt_last_title_)
        : music_name;
    const std::string display_lyric = lyric.empty() ? bt_last_lyric_ : lyric;
    const bool has_valid_track = !music_name.empty();
    bool bt_playing_from_sta = false;
    if (bt_status_raw != nullptr && !bt_status_raw->empty()) {
        int a = 0;
        int mid = 0;
        int tail = 0;
        if (std::sscanf(bt_status_raw->c_str(), "+GETSTA:%d,%d,%d", &a, &mid, &tail) == 3) {
            bt_playing_from_sta = (mid == 6);
        }
    }
    const bool has_valid_progress =
        (cur_time_sec >= 0) &&
        (has_valid_track || total_time_sec > 0 || bt_playing_from_sta);
    const int safe_cur_sec = has_valid_progress ? cur_time_sec : 0;

    // RGB：有 +GETSTA 时仅以「正在播」(mid==6) 为准（避免暂停仍亮）；无 GETSTA 时用进度/歌名兜底。
    // 此前要求 cur_time>=0，模组未推 CURTIME 时常为 -1，导致已在播仍不关灯逻辑冲突→灯不亮。
    bool rgb_should_on = false;
    if (bt_status_raw != nullptr && !bt_status_raw->empty()) {
        rgb_should_on = bt_playing_from_sta;
    } else {
        rgb_should_on = (cur_time_sec >= 0) && (has_valid_track || total_time_sec > 0);
    }

    auto* rgb_led = dynamic_cast<RgbLightingLed*>(Board::GetInstance().GetLed());
    if (rgb_should_on) {
        if (rgb_led != nullptr && !bt_music_rgb_active_) {
            rgb_led->SetMode(MusicRgbLightingPrefs::PickMusicPlaybackMode());
            rgb_led->SetPower(true);
            bt_music_rgb_active_ = true;
        }
#if defined(CONFIG_USE_MUSIC_PLAYER) && defined(CONFIG_BOARD_TYPE_ZHENGCHEN_QUDOU)
        MusicPlayer::GetInstance().PumpBluetoothReactiveRgbLevels();
#endif
    } else {
        if (rgb_led != nullptr && bt_music_rgb_active_) {
            rgb_led->SetPower(false);
        }
        bt_music_rgb_active_ = false;
    }

    if (display_title != bt_last_title_ || display_lyric != bt_last_lyric_) {
        SetSongInfo(display_title, display_lyric);
        bt_last_title_ = display_title;
        bt_last_lyric_ = display_lyric;
    }
    if (total_time_sec > 0 && total_time_sec != bt_last_total_sec_) {
        SetTotalDurationSeconds(total_time_sec);
        bt_last_total_sec_ = total_time_sec;
    }
    auto sync_bt_play_pause_icon = [this, bt_status_raw]() {
#if defined(CONFIG_USE_MUSIC_PLAYER)
        if (bt_status_raw == nullptr || bt_status_raw->empty() || play_pause_icon_label_ == nullptr ||
            !is_visible_ || display_ == nullptr) {
            return;
        }
        int a = 0;
        int mid = 0;
        int c = 0;
        if (std::sscanf(bt_status_raw->c_str(), "+GETSTA:%d,%d,%d", &a, &mid, &c) != 3) {
            return;
        }
        DisplayLockGuard lock(display_);
        lv_label_set_text(play_pause_icon_label_, mid == 6 ? FONT_AWESOME_PAUSE : FONT_AWESOME_PLAY);
#endif
    };

    if (!has_valid_progress) {
        if (bt_last_cur_sec_ != -1) {
            SetTimes("--:--", "");
            bt_last_cur_sec_ = -1;
        }
        sync_bt_play_pause_icon();
        return;
    }
    if (safe_cur_sec != bt_last_cur_sec_) {
        char cur[8] = {0};
        snprintf(cur, sizeof(cur), "%02d:%02d", (safe_cur_sec / 60) % 100, safe_cur_sec % 60);
        SetTimes(cur, "");
        bt_last_cur_sec_ = safe_cur_sec;
    }
    sync_bt_play_pause_icon();
}

void MusicPlayerUI::CreateUI() {
    if (theme_ == nullptr) {
        theme_ = static_cast<LvglTheme*>(display_->GetTheme());
    }
    if (theme_ == nullptr) {
        ESP_LOGE(TAG, "Theme is null, cannot create music UI");
        return;
    }

    lvgl_ui_styles_apply_theme(theme_);

    auto text_font = theme_->text_font()->font();
    if (text_font == nullptr) {
        ESP_LOGE(TAG, "Text font is null, cannot create music UI");
        return;
    }

    // 如果在 UI 创建前已经通过 SetSongInfo 赋值，则优先使用真实的歌名/歌手
    std::string initial_title  = song_title_.empty()  ? "歌曲名称" : song_title_;
    std::string initial_artist = song_artist_.empty() ? "歌手"     : song_artist_;

    screen_ = lv_screen_active();

    // 根容器：全屏、禁止滚动
    container_ = lv_obj_create(screen_);
    lv_obj_set_size(container_, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_style_radius(container_, 0, 0);
    lv_obj_set_style_pad_all(container_, 0, 0);
    lv_obj_set_style_border_width(container_, 0, 0);
    lv_obj_set_style_bg_opa(container_, LV_OPA_COVER, 0);
    lv_obj_clear_flag(container_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(container_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(container_, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    if (theme_->background_image() != nullptr) {
        lv_obj_set_style_bg_image_src(container_, theme_->background_image()->image_dsc(), 0);
    } else {
        lv_obj_set_style_bg_color(container_, theme_->background_color(), 0);
    }

    // 内容区域：占满屏高（无顶栏），主轴 START 避免小屏纵向 CENTER 导致上下裁切
    lv_obj_t* content = lv_obj_create(container_);
    lv_obj_set_size(content, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_style_radius(content, 0, 0);
    lv_obj_set_style_pad_all(content, 0, 0);
    lv_obj_set_style_border_width(content, 0, 0);
    lv_obj_set_style_bg_opa(content, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(content, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(content, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(content, LV_OBJ_FLAG_SCROLLABLE);
    // 纵向子项总高偶发略大于屏高时，默认裁剪会从底部切掉 GIF；允许溢出绘制到底边（仍由全屏 container 界定）
    lv_obj_add_flag(content, LV_OBJ_FLAG_OVERFLOW_VISIBLE);

    const int content_height = LV_VER_RES;

    // 1. 歌曲名称 + 歌手：圆角轻底 + 内边距，层次更清晰
    lv_obj_t* song_container = lv_obj_create(content);
    song_panel_ = song_container;
    lv_obj_set_width(song_container, LV_PCT(92));
    lv_obj_set_height(song_container, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(song_container, theme_->text_color(), 0);
    lv_obj_set_style_bg_opa(song_container, LV_OPA_10, 0);
    lv_obj_set_style_radius(song_container, 18, 0);
    lv_obj_set_style_border_width(song_container, 1, 0);
    lv_obj_set_style_border_color(song_container, theme_->border_color(), 0);
    lv_obj_set_style_border_opa(song_container, LV_OPA_40, 0);
    lv_obj_set_style_pad_all(song_container, 12, 0);
    lv_obj_set_style_pad_row(song_container, 4, 0);
    lv_obj_set_flex_flow(song_container, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(song_container, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(song_container, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_margin_top(song_container, content_height * 2 / 100 + 6, 0);

    // 标题
    title_label_ = lv_label_create(song_container);
    lv_obj_set_width(title_label_, LV_PCT(100));
    lv_obj_set_style_text_font(title_label_, text_font, 0);
    lv_obj_set_style_text_color(title_label_, theme_->text_color(), 0);
    lv_obj_set_style_text_align(title_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(title_label_, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_label_set_text(title_label_, initial_title.c_str());

    // 歌手（略淡）
    artist_label_ = lv_label_create(song_container);
    lv_obj_set_width(artist_label_, LV_PCT(100));
    lv_obj_set_style_text_font(artist_label_, text_font, 0);
    {
        const lv_color_t tc = theme_->text_color();
        const lv_color_t bg = theme_->background_color();
        lv_obj_set_style_text_color(artist_label_, lv_color_mix(tc, bg, 192), 0);
    }
    lv_obj_set_style_text_align(artist_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(artist_label_, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_label_set_text(artist_label_, initial_artist.c_str());

    // 2. 进度条：外圈圆角描边 + 内凹轨道（导圈），条略嵌入门洞内更好看
    progress_track_shell_ = lv_obj_create(content);
    lv_obj_set_width(progress_track_shell_, LV_PCT(90));
    lv_obj_set_height(progress_track_shell_, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(progress_track_shell_, 14, 0);
    lv_obj_set_style_pad_all(progress_track_shell_, 4, 0);
    lv_obj_set_style_bg_opa(progress_track_shell_, LV_OPA_10, 0);
    lv_obj_set_style_bg_color(progress_track_shell_, theme_->text_color(), 0);
    lv_obj_set_style_border_width(progress_track_shell_, 1, 0);
    lv_obj_set_style_border_color(progress_track_shell_, theme_->border_color(), 0);
    lv_obj_set_style_border_opa(progress_track_shell_, LV_OPA_60, 0);
    lv_obj_set_style_outline_width(progress_track_shell_, 1, 0);
    lv_obj_set_style_outline_pad(progress_track_shell_, 2, 0);
    lv_obj_set_style_outline_color(progress_track_shell_,
                                   lv_color_mix(theme_->border_color(), theme_->background_color(), 160), 0);
    lv_obj_set_style_outline_opa(progress_track_shell_, LV_OPA_50, 0);
    lv_obj_clear_flag(progress_track_shell_, LV_OBJ_FLAG_SCROLLABLE);

    progress_bar_ = lv_slider_create(progress_track_shell_);
    lv_obj_set_width(progress_bar_, LV_PCT(100));
    lv_obj_set_height(progress_bar_, 14);
    lv_slider_set_range(progress_bar_, 0, 100);
    lv_slider_set_mode(progress_bar_, LV_SLIDER_MODE_NORMAL);
    lv_slider_set_value(progress_bar_, 0, LV_ANIM_OFF);
    lvgl_ui_styles_bind_music_progress_bar(progress_bar_);
    /* 仅展示进度，不允许拖拽改进度 */
    lv_obj_remove_flag(progress_bar_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_margin_top(progress_track_shell_, content_height * 2 / 100, 0);

    // 3. 时间行：左 当前，右 总时长
    time_container_ = lv_obj_create(content);
    lv_obj_set_width(time_container_, LV_PCT(90));
    lv_obj_set_height(time_container_, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(time_container_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(time_container_, 0, 0);
    lv_obj_set_style_pad_all(time_container_, 0, 0);
    lv_obj_set_flex_flow(time_container_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(time_container_, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(time_container_, LV_OBJ_FLAG_SCROLLABLE);
    // 与上方进度条间距（略紧于原先 2%H+4）
    lv_obj_set_style_margin_top(time_container_, content_height * 1 / 100 + 2, 0);
    // 与下方底栏留出空隙，避免视觉上像「当前时间」盖住左下角气泡顶边（实为负 margin 导致气泡被 bottom_bar 裁切）
    lv_obj_set_style_margin_bottom(time_container_, 6, 0);

    current_time_label_ = lv_label_create(time_container_);
    lv_obj_set_style_text_font(current_time_label_, text_font, 0);
    {
        const lv_color_t tc = theme_->text_color();
        const lv_color_t bg = theme_->background_color();
        lv_obj_set_style_text_color(current_time_label_, lv_color_mix(tc, bg, 210), 0);
    }
    lv_label_set_text(current_time_label_, current_time_text_.empty() ? "--:--" : current_time_text_.c_str());

    total_time_label_ = lv_label_create(time_container_);
    lv_obj_set_style_text_font(total_time_label_, text_font, 0);
    {
        const lv_color_t tc = theme_->text_color();
        const lv_color_t bg = theme_->background_color();
        lv_obj_set_style_text_color(total_time_label_, lv_color_mix(tc, bg, 210), 0);
    }
    lv_label_set_text(total_time_label_, total_time_text_.empty() ? "--:--" : total_time_text_.c_str());

    // 底部留白：把控制条与左下角吉祥物顶到屏幕下方
    lv_obj_t* bottom_spacer = lv_obj_create(content);
    lv_obj_set_width(bottom_spacer, LV_PCT(100));
    lv_obj_set_height(bottom_spacer, LV_SIZE_CONTENT);
    lv_obj_set_flex_grow(bottom_spacer, 1);
    lv_obj_set_style_min_height(bottom_spacer, 0, 0);
    lv_obj_set_style_bg_opa(bottom_spacer, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(bottom_spacer, 0, 0);
    lv_obj_set_style_pad_all(bottom_spacer, 0, 0);
    lv_obj_clear_flag(bottom_spacer, LV_OBJ_FLAG_SCROLLABLE);

    // 4. 底栏：左下 idle0（缩小）+ 气泡；右侧播放控制
    lv_obj_t* bottom_bar = lv_obj_create(content);
    lv_obj_set_width(bottom_bar, LV_PCT(100));
    lv_obj_set_height(bottom_bar, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(bottom_bar, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(bottom_bar, 0, 0);
    lv_obj_set_style_pad_all(bottom_bar, 0, 0);
    lv_obj_set_style_pad_left(bottom_bar, 8, 0);
    // 右侧留白略减，播控整体向左靠
    lv_obj_set_style_pad_right(bottom_bar, 10, 0);
    lv_obj_set_style_pad_top(bottom_bar, 6, 0);
    lv_obj_set_style_pad_bottom(bottom_bar, 2, 0);
    lv_obj_set_style_margin_bottom(bottom_bar, 6, 0);
    lv_obj_set_flex_flow(bottom_bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bottom_bar, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(bottom_bar, LV_OBJ_FLAG_SCROLLABLE);
    // 允许左下角气泡在必要时画出底栏内容框（勿再用负 margin 顶穿裁剪区，否则顶边框会被裁掉像被时间行挡住）
    lv_obj_add_flag(bottom_bar, LV_OBJ_FLAG_OVERFLOW_VISIBLE);

    // 纵向：提示在 GIF 头顶上方，底栏横向仍有富余空间
    mode_switch_cluster_ = lv_obj_create(bottom_bar);
    lv_obj_set_width(mode_switch_cluster_, LV_SIZE_CONTENT);
    lv_obj_set_height(mode_switch_cluster_, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(mode_switch_cluster_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(mode_switch_cluster_, 0, 0);
    lv_obj_set_style_pad_all(mode_switch_cluster_, 0, 0);
    lv_obj_set_flex_flow(mode_switch_cluster_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(mode_switch_cluster_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(mode_switch_cluster_, 4, 0);
    lv_obj_set_style_margin_top(mode_switch_cluster_, -8, 0);
    lv_obj_clear_flag(mode_switch_cluster_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(mode_switch_cluster_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(mode_switch_cluster_, OnModeSwitchClusterClicked, LV_EVENT_CLICKED, this);

    mode_hint_bubble_ = lv_obj_create(mode_switch_cluster_);
    lv_obj_set_width(mode_hint_bubble_, LV_SIZE_CONTENT);
    lv_obj_set_height(mode_hint_bubble_, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(mode_hint_bubble_, 8, 0);
    lv_obj_set_style_bg_color(mode_hint_bubble_, theme_->assistant_bubble_color(), 0);
    lv_obj_set_style_bg_opa(mode_hint_bubble_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(mode_hint_bubble_, 1, 0);
    lv_obj_set_style_border_color(mode_hint_bubble_, theme_->border_color(), 0);
    lv_obj_set_style_pad_ver(mode_hint_bubble_, 6, 0);
    lv_obj_set_style_pad_hor(mode_hint_bubble_, 8, 0);
    lv_obj_clear_flag(mode_hint_bubble_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(mode_hint_bubble_, LV_OBJ_FLAG_EVENT_BUBBLE);
    mode_hint_label_ = lv_label_create(mode_hint_bubble_);
    lv_obj_set_style_text_font(mode_hint_label_, text_font, 0);
    lv_obj_set_style_text_color(mode_hint_label_, theme_->text_color(), 0);
    lv_obj_set_style_text_align(mode_hint_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(mode_hint_label_, "点击我切换模式");
    lv_obj_add_flag(mode_hint_label_, LV_OBJ_FLAG_EVENT_BUBBLE);

    mode_mascot_img_ = lv_image_create(mode_switch_cluster_);
    lv_obj_add_flag(mode_mascot_img_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(mode_mascot_img_, LV_OBJ_FLAG_EVENT_BUBBLE);
    mode_mascot_gif_ = std::make_unique<LvglGif>(&idle0);
    if (mode_mascot_gif_->IsLoaded()) {
        mode_mascot_gif_->SetFrameCallback([this]() {
            if (mode_mascot_img_ != nullptr && mode_mascot_gif_) {
                lv_image_set_src(mode_mascot_img_, mode_mascot_gif_->image_dsc());
            }
        });
        lv_image_set_src(mode_mascot_img_, mode_mascot_gif_->image_dsc());
        lv_image_set_scale(mode_mascot_img_, 236);
        mode_mascot_gif_->Start();
    } else {
        mode_mascot_gif_.reset();
    }

    controls_row_ = lv_obj_create(bottom_bar);
    lv_obj_set_width(controls_row_, LV_SIZE_CONTENT);
    lv_obj_set_height(controls_row_, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(controls_row_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(controls_row_, 0, 0);
    lv_obj_set_style_pad_all(controls_row_, 0, 0);
    lv_obj_set_flex_flow(controls_row_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(controls_row_, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(controls_row_, 14, 0);
    lv_obj_clear_flag(controls_row_, LV_OBJ_FLAG_SCROLLABLE);

    constexpr int k_nav_btn_px = 54;
    constexpr int k_play_btn_px = 68;
    const lv_color_t nav_btn_fill = lv_color_mix(theme_->text_color(), theme_->background_color(), 236);
    const lv_color_t accent = lv_color_hex(0x00ACC1);

    auto style_round_nav_btn = [&](lv_obj_t* btn, int side_px) {
        lv_obj_set_size(btn, side_px, side_px);
        lv_obj_set_style_radius(btn, side_px / 2, 0);
        lv_obj_set_style_bg_color(btn, nav_btn_fill, 0);
        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(btn, 0, 0);
        lv_obj_set_style_shadow_width(btn, 0, 0);
        lv_obj_set_style_pad_all(btn, 0, 0);
        lvgl_ui_styles_bind_grid_button(btn);
    };

    prev_btn_ = lv_btn_create(controls_row_);
    style_round_nav_btn(prev_btn_, k_nav_btn_px);
    prev_icon_label_ = lv_label_create(prev_btn_);
    lv_label_set_text(prev_icon_label_, FONT_AWESOME_BACKWARD_STEP);
    lv_obj_center(prev_icon_label_);
    lv_obj_add_event_cb(prev_btn_, OnPrevTrackClicked, LV_EVENT_CLICKED, this);

    play_pause_btn_ = lv_btn_create(controls_row_);
    style_round_nav_btn(play_pause_btn_, k_play_btn_px);
    lv_obj_set_style_shadow_width(play_pause_btn_, 10, 0);
    lv_obj_set_style_shadow_ofs_y(play_pause_btn_, 3, 0);
    lv_obj_set_style_shadow_opa(play_pause_btn_, LV_OPA_30, 0);
    lv_obj_set_style_shadow_color(play_pause_btn_, accent, 0);
    play_pause_icon_label_ = lv_label_create(play_pause_btn_);
    lv_label_set_text(play_pause_icon_label_, FONT_AWESOME_PLAY);
    lv_obj_center(play_pause_icon_label_);
    lv_obj_add_event_cb(play_pause_btn_, OnPlayPauseClicked, LV_EVENT_CLICKED, this);

    next_btn_ = lv_btn_create(controls_row_);
    style_round_nav_btn(next_btn_, k_nav_btn_px);
    next_icon_label_ = lv_label_create(next_btn_);
    lv_label_set_text(next_icon_label_, FONT_AWESOME_FORWARD_STEP);
    lv_obj_center(next_icon_label_);
    lv_obj_add_event_cb(next_btn_, OnNextTrackClicked, LV_EVENT_CLICKED, this);

    ApplyMusicFaIconFont(prev_icon_label_, theme_, accent);
    ApplyMusicFaIconFont(play_pause_icon_label_, theme_, accent);
    ApplyMusicFaIconFont(next_icon_label_, theme_, accent);

    // 5. 中间提示弹窗（用于蓝牙连接引导）
    hint_popup_ = lv_obj_create(container_);
    lv_obj_set_width(hint_popup_, LV_PCT(84));
    lv_obj_set_height(hint_popup_, LV_SIZE_CONTENT);
    lv_obj_align(hint_popup_, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_radius(hint_popup_, 20, 0);
    lv_obj_set_style_bg_opa(hint_popup_, LV_OPA_80, 0);
    lv_obj_set_style_bg_color(hint_popup_, lv_color_hex(0x2B2B2B), 0);
    lv_obj_set_style_border_width(hint_popup_, 0, 0);
    lv_obj_set_style_pad_all(hint_popup_, 14, 0);
    lv_obj_clear_flag(hint_popup_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(hint_popup_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(hint_popup_, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    hint_label_ = lv_label_create(hint_popup_);
    lv_obj_set_width(hint_label_, LV_PCT(100));
    lv_obj_set_style_text_align(hint_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(hint_label_, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(hint_label_, text_font, 0);
    lv_label_set_long_mode(hint_label_, LV_LABEL_LONG_WRAP);
    lv_label_set_text(hint_label_, "");
    lv_obj_add_flag(hint_popup_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(hint_popup_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(hint_popup_, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_flag(hint_popup_, LV_OBJ_FLAG_GESTURE_BUBBLE);

    // 6. 进入音乐页且无播放时：选择蓝牙 / 网易（overlay 默认隐藏）
    source_pick_overlay_ = lv_obj_create(container_);
    lv_obj_set_size(source_pick_overlay_, LV_PCT(100), LV_PCT(100));
    lv_obj_align(source_pick_overlay_, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_set_style_radius(source_pick_overlay_, 0, 0);
    lv_obj_set_style_bg_color(source_pick_overlay_, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(source_pick_overlay_, LV_OPA_60, 0);
    lv_obj_set_style_border_width(source_pick_overlay_, 0, 0);
    lv_obj_set_style_pad_all(source_pick_overlay_, 0, 0);
    lv_obj_clear_flag(source_pick_overlay_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(source_pick_overlay_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_flex_flow(source_pick_overlay_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(source_pick_overlay_, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);

    source_pick_panel_ = lv_obj_create(source_pick_overlay_);
    lv_obj_set_width(source_pick_panel_, LV_PCT(86));
    lv_obj_set_height(source_pick_panel_, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(source_pick_panel_, 18, 0);
    lv_obj_set_style_bg_opa(source_pick_panel_, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(source_pick_panel_, lv_color_hex(0x2B2B2B), 0);
    lv_obj_set_style_border_width(source_pick_panel_, 0, 0);
    lv_obj_set_style_pad_all(source_pick_panel_, 18, 0);
    lv_obj_set_flex_flow(source_pick_panel_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(source_pick_panel_, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(source_pick_panel_, 12, 0);
    lv_obj_clear_flag(source_pick_panel_, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* source_title = lv_label_create(source_pick_panel_);
    lv_obj_set_width(source_title, LV_PCT(100));
    lv_obj_set_style_text_align(source_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(source_title, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(source_title, text_font, 0);
    lv_label_set_text(source_title, "选择播放模式");

#if defined(CONFIG_BOARD_TYPE_ZHENGCHEN_QUDOU)
    source_pick_bt_btn_ = lv_btn_create(source_pick_panel_);
    lv_obj_set_width(source_pick_bt_btn_, LV_PCT(100));
    lv_obj_set_height(source_pick_bt_btn_, 44);
    lv_obj_set_style_radius(source_pick_bt_btn_, 12, 0);
    lv_obj_set_style_bg_color(source_pick_bt_btn_, lv_color_hex(0x3D6AFE), 0);
    lv_obj_set_style_bg_opa(source_pick_bt_btn_, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(source_pick_bt_btn_, OnSourcePickBluetoothClicked, LV_EVENT_CLICKED, this);
    lv_obj_t* bt_lbl = lv_label_create(source_pick_bt_btn_);
    lv_label_set_text(bt_lbl, "蓝牙音乐");
    lv_obj_center(bt_lbl);
    lv_obj_set_style_text_color(bt_lbl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(bt_lbl, text_font, 0);
#endif

    source_pick_netease_btn_ = lv_btn_create(source_pick_panel_);
    lv_obj_set_width(source_pick_netease_btn_, LV_PCT(100));
    lv_obj_set_height(source_pick_netease_btn_, 44);
    lv_obj_set_style_radius(source_pick_netease_btn_, 12, 0);
#if defined(CONFIG_BOARD_TYPE_ZHENGCHEN_QUDOU)
    lv_obj_set_style_bg_color(source_pick_netease_btn_, lv_color_hex(0x444444), 0);
#else
    lv_obj_set_style_bg_color(source_pick_netease_btn_, lv_color_hex(0x3D6AFE), 0);
#endif
    lv_obj_set_style_bg_opa(source_pick_netease_btn_, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(source_pick_netease_btn_, OnSourcePickNeteaseClicked, LV_EVENT_CLICKED, this);
    lv_obj_t* ne_lbl = lv_label_create(source_pick_netease_btn_);
    lv_label_set_text(ne_lbl, "网易音乐");
    lv_obj_center(ne_lbl);
    lv_obj_set_style_text_color(ne_lbl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(ne_lbl, text_font, 0);

    lv_obj_add_flag(source_pick_overlay_, LV_OBJ_FLAG_HIDDEN);

    const lv_font_t* back_icon_font = theme_->large_icon_font() != nullptr &&
            theme_->large_icon_font()->font() != nullptr
        ? theme_->large_icon_font()->font()
        : theme_->icon_font()->font();
    top_back_btn_ = lv_btn_create(container_);
    lv_obj_set_size(top_back_btn_, 64, 48);
    lv_obj_align(top_back_btn_, LV_ALIGN_TOP_LEFT, 4, 4);
    lv_obj_set_style_bg_opa(top_back_btn_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(top_back_btn_, 0, 0);
    lv_obj_set_style_shadow_width(top_back_btn_, 0, 0);
    lv_obj_set_style_pad_all(top_back_btn_, 0, 0);
    lv_obj_add_event_cb(top_back_btn_, OnMusicTopBackClicked, LV_EVENT_CLICKED, this);
    top_back_label_ = lv_label_create(top_back_btn_);
    lv_obj_set_style_text_font(top_back_label_, back_icon_font, 0);
    lv_label_set_text(top_back_label_, FONT_AWESOME_ANGLE_LEFT);
    lv_obj_set_style_text_color(top_back_label_, theme_->text_color(), 0);
    lv_obj_center(top_back_label_);
    lv_obj_move_foreground(top_back_btn_);
}

void MusicPlayerUI::DestroyUI() {
    if (screen_ == nullptr) {
        return;
    }

    if (mode_mascot_gif_) {
        mode_mascot_gif_->Stop();
        mode_mascot_gif_.reset();
    }

    if (container_ != nullptr) {
        if (lv_obj_is_valid(container_)) {
            lv_obj_del(container_);
        }
        container_ = nullptr;
    }

    top_back_btn_ = nullptr;
    top_back_label_ = nullptr;
    song_panel_ = nullptr;
    title_label_ = nullptr;
    artist_label_ = nullptr;
    progress_track_shell_ = nullptr;
    progress_bar_ = nullptr;
    time_container_ = nullptr;
    current_time_label_ = nullptr;
    total_time_label_ = nullptr;
    controls_row_ = nullptr;
    prev_btn_ = nullptr;
    next_btn_ = nullptr;
    play_pause_btn_ = nullptr;
    prev_icon_label_ = nullptr;
    next_icon_label_ = nullptr;
    play_pause_icon_label_ = nullptr;
    mode_switch_cluster_ = nullptr;
    mode_hint_bubble_ = nullptr;
    mode_hint_label_ = nullptr;
    mode_mascot_img_ = nullptr;
    hint_popup_ = nullptr;
    hint_label_ = nullptr;
    source_pick_overlay_ = nullptr;
    source_pick_panel_ = nullptr;
#if defined(CONFIG_BOARD_TYPE_ZHENGCHEN_QUDOU)
    source_pick_bt_btn_ = nullptr;
#endif
    source_pick_netease_btn_ = nullptr;
}

void MusicPlayerUI::UpdateLayout() {
    // 当前布局主要依赖 flex + margin，创建时已设置，这里暂时不需要动态调整
}

void MusicPlayerUI::MaybeShowMusicSourcePickerModal() {
#if defined(CONFIG_USE_MUSIC_PLAYER)
    if (music_source_modal_used_this_show_ || source_pick_overlay_ == nullptr) {
        return;
    }
    if (!MusicPlayer::GetInstance().ShouldShowMusicSourcePicker()) {
        return;
    }
    music_source_modal_used_this_show_ = true;
    lv_obj_clear_flag(source_pick_overlay_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(source_pick_overlay_);
    if (top_back_btn_ != nullptr) {
        lv_obj_move_foreground(top_back_btn_);
    }
#endif
}

void MusicPlayerUI::OnPrevTrackClicked(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
#if defined(CONFIG_USE_MUSIC_PLAYER)
    Application::GetInstance().Schedule([]() { MusicPlayer::GetInstance().UiPreviousTrack(); });
#else
    (void)e;
#endif
}

void MusicPlayerUI::OnNextTrackClicked(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
#if defined(CONFIG_USE_MUSIC_PLAYER)
    Application::GetInstance().Schedule([]() { MusicPlayer::GetInstance().UiNextTrack(); });
#else
    (void)e;
#endif
}

void MusicPlayerUI::OnPlayPauseClicked(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
#if defined(CONFIG_USE_MUSIC_PLAYER)
    Application::GetInstance().Schedule([]() { MusicPlayer::GetInstance().UiTogglePlayPause(); });
#else
    (void)e;
#endif
}

void MusicPlayerUI::RequestSyncPlayPauseIcon() {
#if defined(CONFIG_USE_MUSIC_PLAYER)
    Application::GetInstance().Schedule([]() {
        auto* display = Board::GetInstance().GetDisplay();
        auto* lcd = dynamic_cast<LcdDisplay*>(display);
        if (lcd == nullptr) {
            return;
        }
        auto* ui = lcd->GetMusicPlayerUI();
        if (ui == nullptr || !ui->IsVisible()) {
            return;
        }
        ui->SyncPlayPauseIconFromMusicPlayerState();
    });
#endif
}

void MusicPlayerUI::SyncPlayPauseIconFromMusicPlayerState() {
#if defined(CONFIG_USE_MUSIC_PLAYER)
    if (play_pause_icon_label_ == nullptr || display_ == nullptr || !is_visible_) {
        return;
    }
    DisplayLockGuard lock(display_);
    SyncPlayPauseIconFromMusicPlayerStateNoLock();
#endif
}

void MusicPlayerUI::SyncPlayPauseIconFromMusicPlayerStateNoLock() {
#if defined(CONFIG_USE_MUSIC_PLAYER)
    if (play_pause_icon_label_ == nullptr) {
        return;
    }
    const bool pause = MusicPlayer::GetInstance().IsTransportShowsPauseIconForUi();
    lv_label_set_text(play_pause_icon_label_, pause ? FONT_AWESOME_PAUSE : FONT_AWESOME_PLAY);
#endif
}

void MusicPlayerUI::OnSourcePickBluetoothClicked(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    auto* ui = static_cast<MusicPlayerUI*>(lv_event_get_user_data(e));
    if (ui == nullptr || ui->display_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(ui->display_);
    if (ui->source_pick_overlay_ != nullptr) {
        lv_obj_add_flag(ui->source_pick_overlay_, LV_OBJ_FLAG_HIDDEN);
    }
#if defined(CONFIG_USE_MUSIC_PLAYER)
    // 占位文案与连接提示必须在 LVGL 事件内刷新；若放进 Schedule 会排到主循环末尾，切换模式体感迟钝。
    if (ui->IsVisible()) {
#if defined(CONFIG_BOARD_TYPE_ZHENGCHEN_QUDOU)
        auto* bt = Wt2605cBluetoothController::Instance();
        const bool link_up = bt != nullptr && bt->IsBluetoothLinkUpCached();
        const bool session = Wt2605cBluetoothController::IsBluetoothSessionActive();
        // 已在蓝牙会话且链路已连：再选「蓝牙」不打断当前曲目标题，也不弹「请连接」。
        if (!(session && link_up)) {
            ui->ApplyModeSwitchPlaceholderUiLocked(true);
        }
        if (link_up) {
            ui->HideHintPopupLocked();
        } else {
            std::string connect_hint = "请使用手机连接蓝牙\n";
            if (bt != nullptr) {
                const std::string& n = bt->GetCachedBluetoothName();
                connect_hint += n.empty() ? "Qudou" : n;
            } else {
                connect_hint += "Qudou";
            }
            // duration 0 表示永不自动关；未连上时也用有限时长，避免已连上但缓存未刷新时卡死
            ui->ShowHintPopupLocked(connect_hint.c_str(), 8000);
        }
#else
        ui->ApplyModeSwitchPlaceholderUiLocked(true);
#endif
    }
    Application::GetInstance().Schedule([]() {
        MusicPlayer::GetInstance().UiOnSourcePickerChoseBluetoothPath();
#if defined(CONFIG_BOARD_TYPE_ZHENGCHEN_QUDOU)
        if (Wt2605cBluetoothController::Instance() != nullptr) {
            (void)Wt2605cBluetoothController::Instance()->EnterBluetoothMusicModeFromUi();
        }
#endif
    });
#else
    (void)e;
#endif
}

void MusicPlayerUI::OnSourcePickNeteaseClicked(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    auto* ui = static_cast<MusicPlayerUI*>(lv_event_get_user_data(e));
    if (ui == nullptr || ui->display_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(ui->display_);
    if (ui->source_pick_overlay_ != nullptr) {
        lv_obj_add_flag(ui->source_pick_overlay_, LV_OBJ_FLAG_HIDDEN);
    }
#if defined(CONFIG_USE_MUSIC_PLAYER)
    if (ui->IsVisible()) {
        ui->HideHintPopupLocked();
        ui->ApplyModeSwitchPlaceholderUiLocked(false);
    }
    Application::GetInstance().Schedule([]() {
        MusicPlayer::GetInstance().UiOnSourcePickerChoseNeteasePath();
    });
#else
    (void)ui;
#endif
}

void MusicPlayerUI::OnModeSwitchClusterClicked(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    auto* ui = static_cast<MusicPlayerUI*>(lv_event_get_user_data(e));
    if (ui == nullptr || ui->display_ == nullptr || ui->source_pick_overlay_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(ui->display_);
    lv_obj_clear_flag(ui->source_pick_overlay_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(ui->source_pick_overlay_);
    if (ui->top_back_btn_ != nullptr) {
        lv_obj_move_foreground(ui->top_back_btn_);
    }
}


