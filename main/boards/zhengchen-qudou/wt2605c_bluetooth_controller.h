#ifndef WT2605C_BLUETOOTH_CONTROLLER_H
#define WT2605C_BLUETOOTH_CONTROLLER_H

#include <string>
#include <vector>
#include <mutex>
#include <functional>
#include <atomic>
#include <deque>
#include <queue>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>

enum class AtSendMode {
    FireAndForget,
    WaitCompletion,
};

struct Wt2605cPlaybackInfo {
    std::string music_name;
    std::string latest_lrc_line;
    int cur_time_sec = -1;
    int total_time_sec = -1;
    std::string status_raw;
};

class Wt2605cBluetoothController {
public:
    Wt2605cBluetoothController();
    ~Wt2605cBluetoothController();
    static void PauseForAiWakeup();
    static bool IsBluetoothSessionActive();
    static Wt2605cBluetoothController* Instance() { return instance_; }
    /// Turn off BT music session + AT+EDROFF. No-op if interactive BT mode was never started (avoids StopAi when playing NetEase).
    static void ShutdownForMusicPlayback();
    /// 与 MCP enter_player_mode 一致：供音乐 UI 弹窗「蓝牙音乐」入口调用
    bool EnterBluetoothMusicModeFromUi();
    /// 根据 +GETSTA 第二字段（==6 为正在播放）切换暂停/继续
    bool ToggleBluetoothPauseResumeForUi();
    /// 蓝牙音乐明确暂停 / 继续（供 MCP / 外部控制）
    bool BluetoothPausePlaybackForUi();
    bool BluetoothResumePlaybackForUi();

    bool IsInitialized() const { return initialized_; }
    bool SetBluetoothName(const std::string& name);
    bool GetBluetoothName(std::string& name);
    bool SetConnectableMode(int mode);
    bool PlayPause();
    bool NextTrack();
    bool PrevTrack();
    bool SetVolume(int volume);
    bool EnableLyricsPush(bool enable);
    bool GetNowPlaying(Wt2605cPlaybackInfo& info);
    bool ExecuteRawAt(const std::string& cmd, std::vector<std::string>& lines, int timeout_ms = 800);
    void SetPlaybackUpdateCallback(std::function<void(const Wt2605cPlaybackInfo& info)> callback);
    bool IsBluetoothConnected();
    std::string GetCachedBluetoothName() const;
    bool StartBluetoothInteractiveMode();
    void StopBluetoothInteractiveMode();
    /** 每次结束蓝牙交互会话时递增；主线程 Schedule 携带本值，执行时若与当前不一致则丢弃（防网易云↔蓝牙排队竞态）。 */
    uint32_t PlaybackUiEpoch() const { return playback_ui_epoch_.load(std::memory_order_acquire); }
    bool PlaybackUiEpochMatches(uint32_t epoch) const {
        return playback_ui_epoch_.load(std::memory_order_acquire) == epoch;
    }
    /** 最近一次 UART 缓存的 BLE 连接态（>0 视为已连接）。 */
    bool IsBluetoothLinkUpCached() const;
    /** Close AI channel + SetAISleep (StopAi). For MCP / entering BT mode; music UI keys use PrevTrack/NextTrack only. */
    void EnsureStandbyMode();

private:
    static Wt2605cBluetoothController* instance_;
    static constexpr int kUartPort = 1;
    bool initialized_ = false;
    mutable std::mutex mutex_;
    std::mutex at_send_mutex_;
    std::string rx_buffer_;
    std::string last_music_name_;
    std::string last_lrc_line_;
    std::string last_getsta_line_;
    std::string cached_bluetooth_name_;
    int last_edr_connsta_ = -1;
    int last_cur_time_sec_ = -1;
    int last_total_time_sec_ = -1;
    std::function<void(const Wt2605cPlaybackInfo& info)> on_playback_update_;
    std::atomic<bool> command_in_progress_{false};
    std::deque<std::string> pending_response_lines_;
    std::atomic<bool> interactive_mode_running_{false};
    std::atomic<uint32_t> playback_ui_epoch_{0};
    std::atomic<bool> bt_connect_success_announced_{false};
    std::atomic<bool> interactive_reenter_uart_pending_{false};
    TaskHandle_t interactive_mode_task_handle_ = nullptr;

    struct AtTxItem {
        std::string cmd;
        AtSendMode mode = AtSendMode::WaitCompletion;
        int timeout_ms = 900;
        std::vector<std::string> success_prefixes;
        SemaphoreHandle_t client_done = nullptr;
        bool* client_ok = nullptr;
        std::vector<std::string>* client_lines = nullptr;
    };

    std::mutex tx_mutex_;
    std::queue<AtTxItem> tx_queue_;
    TaskHandle_t uart_worker_task_handle_ = nullptr;
    std::atomic<bool> uart_worker_running_{false};

    bool InitUart();
    void StartUartWorkerTask();
    static void UartWorkerTaskEntry(void* arg);
    void UartWorkerLoop();
    void EnqueueTxItem(AtTxItem item);
    void PostAtFireAndForget(const std::string& cmd);
    /** Blocking wait on caller task until worker finishes (do not call from uart_worker). */
    bool EnqueueBlockingWait(const std::string& cmd,
                           std::vector<std::string>& lines,
                           int timeout_ms,
                           const std::vector<std::string>& success_prefixes);
    bool ExecuteWaitTransaction(const std::string& cmd,
                               std::vector<std::string>& lines,
                               int timeout_ms,
                               const std::vector<std::string>& success_prefixes);
    void FireForgetWrite(const std::string& cmd);
    void ProcessTxItem(AtTxItem& item);
    /** 在 wt2605c_interactive 内同步 AT 链（约每秒由 InteractiveModeLoop 调用）；勿在主线程调用。 */
    bool RefreshPlaybackTelemetryBlocking();

    void StartReceiverTask();
    void StartBootstrapTask();
    void BootstrapLoop();
    static void InteractiveModeTaskEntry(void* arg);
    void InteractiveModeLoop();
    void ReceiverLoop();
    void HandleParsedLine(const std::string& line);
    void IngestPlaybackTelemetryResponseLines(const std::vector<std::string>& lines);
    /** UART +EDRCONNSTA or poll detects link up; deduped so sound/toast runs once per link session. */
    void ScheduleBluetoothConnectedFeedbackIfNeeded();
    /** pause=true -> AT+PP=1, pause=false -> AT+PP=0 (expect +OK). */
    bool SendBluetoothPp(bool pause);
    bool ExecuteControlAt(const std::string& cmd, int timeout_ms = 900);
    /** Legacy sync API: enqueues to uart_worker and blocks caller until done (not for uart_worker thread). */
    bool SendAtCommand(
        const std::string& cmd,
        std::vector<std::string>& lines,
        int timeout_ms = 800,
        const std::vector<std::string>& success_prefixes = {});
    static std::string BuildExpectedResponsePrefix(const std::string& cmd);
    static std::string Trim(const std::string& s);
    static bool StartsWith(const std::string& s, const char* prefix);
    static bool StartsWithIgnoreCase(const std::string& s, const char* prefix);
};

#endif // WT2605C_BLUETOOTH_CONTROLLER_H
