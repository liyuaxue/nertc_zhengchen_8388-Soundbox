#ifndef WT2605C_BLUETOOTH_CONTROLLER_H
#define WT2605C_BLUETOOTH_CONTROLLER_H

#include <string>
#include <vector>
#include <mutex>
#include <functional>
#include <atomic>
#include <deque>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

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
    static void ShutdownForMusicPlayback();
    static void PauseForAiWakeup();
    static bool IsBluetoothSessionActive();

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
    std::string GetCachedBluetoothName() const { return cached_bluetooth_name_; }
    bool StartBluetoothInteractiveMode();
    void StopBluetoothInteractiveMode();

private:
    static Wt2605cBluetoothController* instance_;
    static constexpr int kUartPort = 1;
    bool initialized_ = false;
    std::mutex mutex_;
    std::mutex at_send_mutex_;
    std::string rx_buffer_;
    std::string last_music_name_;
    std::string last_lrc_line_;
    std::string cached_bluetooth_name_;
    int last_edr_connsta_ = -1;
    int last_cur_time_sec_ = -1;
    int last_total_time_sec_ = -1;
    std::function<void(const Wt2605cPlaybackInfo& info)> on_playback_update_;
    std::atomic<bool> command_in_progress_{false};
    std::deque<std::string> pending_response_lines_;
    std::atomic<bool> interactive_mode_running_{false};
    TaskHandle_t interactive_mode_task_handle_ = nullptr;

    bool InitUart();
    void StartReceiverTask();
    void StartBootstrapTask();
    void BootstrapLoop();
    static void InteractiveModeTaskEntry(void* arg);
    void InteractiveModeLoop();
    void ReceiverLoop();
    void HandleParsedLine(const std::string& line);
    void EnsureStandbyMode();
    bool FetchMusicSta(int* music_sta);
    bool ProbeCurTime(int* cur_sec, int* total_sec);
    bool ExecuteControlAt(const std::string& cmd, int timeout_ms = 900);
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
