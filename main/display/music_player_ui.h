#ifndef MUSIC_PLAYER_UI_H
#define MUSIC_PLAYER_UI_H

#include "lvgl_display.h"
#include "lvgl_theme.h"
#include "gif/lvgl_gif.h"

#include <lvgl.h>
#include <memory>
#include <string>

class MusicPlayerUI {
public:
    explicit MusicPlayerUI(LvglDisplay* display);
    ~MusicPlayerUI();

    // 显示 / 隐藏音乐播放 UI
    void Show();
    void Hide();

    // 是否可见
    bool IsVisible() const { return is_visible_; }

    // 更新主题（跟随整体主题变化）
    void SetTheme(LvglTheme* theme);

    // 设置歌曲信息：标题 + 歌手
    void SetSongInfo(const std::string& title, const std::string& artist);

    // 设置进度（0.0f ~ 1.0f）
    void SetProgress(float progress);

    // 设置当前时间与总时长（格式如 "01:23"）
    void SetTimes(const std::string& current_time, const std::string& total_time);

    // 设置总时长（秒），仅更新右侧总时间显示和内部 total_sec_
    void SetTotalDurationSeconds(int total_sec);
    void SetStatusText(const std::string& text);
    bool IsHintPopupVisible() const;
    void HideHintPopup();
    void ShowHintPopup(const char* text, int duration_ms = 2000);
    void UpdateBluetoothPlaybackState(const std::string& music_name,
                                      const std::string& lyric,
                                      int cur_time_sec,
                                      int total_time_sec,
                                      const std::string* bt_status_raw = nullptr);

    /// 与右滑返回手势相同，供触摸驱动等外部调用
    void RequestNavigateBack();

    static void RequestSyncPlayPauseIcon();

    /** 蓝牙/网易来源切换后立即刷新占位文案与进度（内部会加显示锁）。 */
    void ApplyModeSwitchPlaceholderUi(bool to_bluetooth);

private:
    /** 调用方已持有 display_ 的 DisplayLockGuard 时使用（避免从 LVGL 事件内二次加锁死锁）。 */
    void ApplyModeSwitchPlaceholderUiLocked(bool to_bluetooth);
    void ShowHintPopupLocked(const char* text, int duration_ms);
    void HideHintPopupLocked();
    void CreateUI();
    void DestroyUI();
    void UpdateLayout();
    void MaybeShowMusicSourcePickerModal();
    void OnSwipeRightNavigateBack();
    static void OnPrevTrackClicked(lv_event_t* e);
    static void OnNextTrackClicked(lv_event_t* e);
    static void OnPlayPauseClicked(lv_event_t* e);
    static void OnSourcePickBluetoothClicked(lv_event_t* e);
    static void OnSourcePickNeteaseClicked(lv_event_t* e);
    static void OnModeSwitchClusterClicked(lv_event_t* e);
    void SyncPlayPauseIconFromMusicPlayerState();
    void SyncPlayPauseIconFromMusicPlayerStateNoLock();
    void OnProgressTimerTick();

    LvglDisplay* display_;
    LvglTheme* theme_ = nullptr;

    // 根容器（无顶栏，内容区占满屏高）
    lv_obj_t* screen_ = nullptr;
    lv_obj_t* container_ = nullptr;
    lv_obj_t* top_back_btn_ = nullptr;
    lv_obj_t* top_back_label_ = nullptr;

    // 中部内容
    lv_obj_t* song_panel_ = nullptr;          // 歌名/歌手外包一层圆角底，增强层次
    lv_obj_t* title_label_ = nullptr;         // 歌曲名称
    lv_obj_t* artist_label_ = nullptr;        // 歌手
    lv_obj_t* progress_track_shell_ = nullptr; // 进度条外圈容器（圆角描边）
    lv_obj_t* progress_bar_ = nullptr;        // 播放进度条
    lv_obj_t* time_container_ = nullptr;      // 当前时间 / 总时间 容器
    lv_obj_t* current_time_label_ = nullptr;  // 当前进度时间
    lv_obj_t* total_time_label_ = nullptr;    // 总时长
    lv_obj_t* controls_row_ = nullptr;        // 上一首 / 播放·暂停 / 下一首
    lv_obj_t* prev_btn_ = nullptr;
    lv_obj_t* next_btn_ = nullptr;
    lv_obj_t* play_pause_btn_ = nullptr;
    lv_obj_t* prev_icon_label_ = nullptr;
    lv_obj_t* next_icon_label_ = nullptr;
    lv_obj_t* play_pause_icon_label_ = nullptr;
    std::unique_ptr<LvglGif> mode_mascot_gif_;
    lv_obj_t* mode_switch_cluster_ = nullptr;
    lv_obj_t* mode_hint_bubble_ = nullptr;
    lv_obj_t* mode_hint_label_ = nullptr;
    lv_obj_t* mode_mascot_img_ = nullptr;
    lv_obj_t* hint_popup_ = nullptr;
    lv_obj_t* hint_label_ = nullptr;
    lv_obj_t* source_pick_overlay_ = nullptr;
    lv_obj_t* source_pick_panel_ = nullptr;
#if defined(CONFIG_BOARD_TYPE_ZHENGCHEN_QUDOU)
    lv_obj_t* source_pick_bt_btn_ = nullptr;
#endif
    lv_obj_t* source_pick_netease_btn_ = nullptr;
    bool music_source_modal_used_this_show_ = false;

    // 进度与时间
    std::string song_title_;
    std::string song_artist_;
    std::string status_text_ = "网易AI音乐";
    std::string current_time_text_;
    std::string total_time_text_;
    float progress_ = 0.0f;
    int elapsed_sec_ = 0;
    int total_sec_ = 0;          // 目前未知，总时间为 0 时仅显示 "--:--"
    bool auto_progress_enabled_ = false;
    lv_timer_t* progress_timer_ = nullptr;
    lv_timer_t* hint_popup_timer_ = nullptr;
    std::string bt_last_title_;
    std::string bt_last_lyric_;
    int bt_last_cur_sec_ = -9999;
    int bt_last_total_sec_ = -9999;
    bool bt_music_rgb_active_ = false;

    bool is_visible_ = false;
};

#endif // MUSIC_PLAYER_UI_H

