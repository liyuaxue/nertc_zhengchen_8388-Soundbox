#include "wt2605c_bluetooth_controller.h"

#include <driver/uart.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cctype>

#include "config.h"
#include "device_state.h"
#include "mcp_server.h"
#include "application.h"
#include "boards/common/board.h"
#include "display/lcd_display.h"
#include "display/music_player_ui.h"
#include "music_player/music_player.h"
#include "assets/lang_config.h"
#include <esp_timer.h>

namespace {

void DefaultBluetoothPlaybackUiCallback(const Wt2605cPlaybackInfo& info) {
#if defined(CONFIG_USE_MUSIC_PLAYER)
    if (!MusicPlayer::IsMusicUIActive()) {
        return;
    }
#endif
    static int64_t s_last_schedule_us;
    static std::string s_last_meta_sig;
    const int64_t now_us = esp_timer_get_time();
    constexpr int64_t kMinIntervalUs = 100 * 1000;
    const std::string meta_sig = info.music_name + std::string("\x1e") + info.latest_lrc_line;
    const bool meta_changed = (meta_sig != s_last_meta_sig);
    if (meta_changed) {
        s_last_meta_sig = meta_sig;
    } else if (now_us - s_last_schedule_us < kMinIntervalUs) {
        return;
    }
    s_last_schedule_us = now_us;

    Wt2605cBluetoothController* ctrl = Wt2605cBluetoothController::Instance();
    if (ctrl == nullptr) {
        return;
    }
    const uint32_t epoch = ctrl->PlaybackUiEpoch();
    Application::GetInstance().Schedule([info, epoch]() {
        if (Application::GetInstance().GetDeviceState() != kDeviceStateIdle) {
            return;
        }
        Wt2605cBluetoothController* bt = Wt2605cBluetoothController::Instance();
        if (bt == nullptr || !bt->PlaybackUiEpochMatches(epoch)) {
            return;
        }
        if (!Wt2605cBluetoothController::IsBluetoothSessionActive()) {
            return;
        }
#if defined(CONFIG_USE_MUSIC_PLAYER)
        if (!MusicPlayer::IsMusicUIActive()) {
            return;
        }
#endif
        auto* lcd = dynamic_cast<LcdDisplay*>(Board::GetInstance().GetDisplay());
        MusicPlayerUI* ui = (lcd != nullptr) ? lcd->GetMusicPlayerUI() : nullptr;
        if (ui == nullptr) {
            return;
        }
#if !defined(CONFIG_USE_MUSIC_PLAYER)
        if (!ui->IsVisible()) {
            return;
        }
#endif
        ui->UpdateBluetoothPlaybackState(info.music_name, info.latest_lrc_line, info.cur_time_sec,
                                         info.total_time_sec, &info.status_raw);
    });
}

}  // namespace

static const char* TAG_WT2605C = "WT2605C_BT";
Wt2605cBluetoothController* Wt2605cBluetoothController::instance_ = nullptr;

static void RunBtEdroffAsync(void* arg) {
    auto* self = static_cast<Wt2605cBluetoothController*>(arg);
    if (self == nullptr || !self->IsInitialized()) {
        vTaskDelete(nullptr);
        return;
    }
    vTaskDelay(pdMS_TO_TICKS(200));
    std::vector<std::string> lines;
    const bool ok = self->ExecuteRawAt("AT+EDROFF", lines, 1200);
    ESP_LOGI(TAG_WT2605C, "ShutdownForMusicPlayback(async): AT+EDROFF %s", ok ? "OK" : "FAIL");
    vTaskDelete(nullptr);
}

Wt2605cBluetoothController::Wt2605cBluetoothController() {
    instance_ = this;
    initialized_ = InitUart();
    if (initialized_) {
        auto& mcp = McpServer::GetInstance();
        mcp.AddTool("self.bluetooth_audio.enter_player_mode",
            "进入蓝牙音乐模式：进入待命、打开蓝牙、开启歌词推送、切换音乐UI、等待用户连接并实时更新歌词和进度。若已连接蓝牙，则直接发送 AT+PP=0 开始播放。",
            PropertyList(),
            [this](const PropertyList& properties) -> ReturnValue {
                EnsureStandbyMode();
                bool started = StartBluetoothInteractiveMode();
                if (!started) {
                    return std::string("{\"success\":false,\"error\":\"start_failed\"}");
                }
                return std::string("{\"success\":true,\"message\":\"bluetooth_music_mode_started\"}");
            });
        mcp.AddTool("self.bluetooth_audio.prev_track",
            "蓝牙音乐上一首。调用后自动进入待命状态并发送上一首指令。",
            PropertyList(),
            [this](const PropertyList& properties) -> ReturnValue {
                if (!interactive_mode_running_.load(std::memory_order_acquire)) {
                    return std::string("{\"success\":false,\"error\":\"bluetooth_mode_inactive\",\"hint\":\"call self.bluetooth_audio.enter_player_mode first\"}");
                }
                EnsureStandbyMode();
                const bool ok = ExecuteControlAt("AT+PREV");
                return ok ? std::string("{\"success\":true,\"action\":\"prev_track\"}")
                          : std::string("{\"success\":false,\"action\":\"prev_track\"}");
            });
        mcp.AddTool("self.bluetooth_audio.next_track",
            "蓝牙音乐下一首。调用后自动进入待命状态并发送下一首指令。",
            PropertyList(),
            [this](const PropertyList& properties) -> ReturnValue {
                if (!interactive_mode_running_.load(std::memory_order_acquire)) {
                    return std::string("{\"success\":false,\"error\":\"bluetooth_mode_inactive\",\"hint\":\"call self.bluetooth_audio.enter_player_mode first\"}");
                }
                EnsureStandbyMode();
                const bool ok = ExecuteControlAt("AT+NEXT");
                return ok ? std::string("{\"success\":true,\"action\":\"next_track\"}")
                          : std::string("{\"success\":false,\"action\":\"next_track\"}");
            });
        mcp.AddTool("self.bluetooth_audio.pause",
            "蓝牙音乐暂停：发送 AT+PP=1。",
            PropertyList(),
            [this](const PropertyList& properties) -> ReturnValue {
                if (!interactive_mode_running_.load(std::memory_order_acquire)) {
                    return std::string("{\"success\":false,\"error\":\"bluetooth_mode_inactive\",\"hint\":\"call self.bluetooth_audio.enter_player_mode first\"}");
                }
                const bool ok = SendBluetoothPp(true);
                return ok ? std::string("{\"success\":true,\"action\":\"paused\"}")
                          : std::string("{\"success\":false,\"action\":\"pause\"}");
            });
        mcp.AddTool("self.bluetooth_audio.resume",
            "蓝牙音乐继续播放：发送 AT+PP=0；成功后关闭 AI 会话并恢复设备待命（idle）。",
            PropertyList(),
            [this](const PropertyList& properties) -> ReturnValue {
                if (!interactive_mode_running_.load(std::memory_order_acquire)) {
                    return std::string("{\"success\":false,\"error\":\"bluetooth_mode_inactive\",\"hint\":\"call self.bluetooth_audio.enter_player_mode first\"}");
                }
                const bool ok = SendBluetoothPp(false);
                if (ok) {
                    EnsureStandbyMode();
                }
                return ok ? std::string("{\"success\":true,\"action\":\"resume\",\"standby\":true}")
                          : std::string("{\"success\":false,\"action\":\"resume\"}");
            });
        mcp.AddTool("self.bluetooth_audio.turn_off",
            "关闭蓝牙音乐模式并关闭蓝牙。",
            PropertyList(),
            [this](const PropertyList& properties) -> ReturnValue {
                StopBluetoothInteractiveMode();
                std::vector<std::string> lines;
                const bool ok = SendAtCommand("AT+EDROFF", lines, 1200);
                return ok ? std::string("{\"success\":true,\"action\":\"bluetooth_off\"}")
                          : std::string("{\"success\":false,\"action\":\"bluetooth_off\"}");
            });
        SetPlaybackUpdateCallback(DefaultBluetoothPlaybackUiCallback);
        StartUartWorkerTask();
        StartReceiverTask();
        StartBootstrapTask();
    }
}

Wt2605cBluetoothController::~Wt2605cBluetoothController() {
    if (instance_ == this) {
        instance_ = nullptr;
    }
    uart_worker_running_.store(false);
    {
        std::lock_guard<std::mutex> lk(tx_mutex_);
        while (!tx_queue_.empty()) {
            tx_queue_.pop();
        }
    }
    if (uart_worker_task_handle_ != nullptr) {
        xTaskNotifyGive(uart_worker_task_handle_);
        for (int i = 0; i < 40 && uart_worker_task_handle_ != nullptr; ++i) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
    if (initialized_) {
        uart_driver_delete((uart_port_t)kUartPort);
    }
}

void Wt2605cBluetoothController::ShutdownForMusicPlayback() {
    if (instance_ == nullptr || !instance_->initialized_) {
        return;
    }
    // Same idea as PauseForAiWakeup: avoid EnsureStandbyMode/StopAi when user never entered BT music mode.
    if (!instance_->interactive_mode_running_.load(std::memory_order_acquire)) {
        return;
    }
    instance_->EnsureStandbyMode();
    instance_->StopBluetoothInteractiveMode();
    // AT+EDROFF 阻塞可达 >1s，勿在主线程/Schedule 内调用（切网易云时否则会明显卡顿）。
    if (xTaskCreate(RunBtEdroffAsync, "bt_edroff", 3072, instance_, 3, nullptr) != pdPASS) {
        std::vector<std::string> lines;
        const bool ok = instance_->SendAtCommand("AT+EDROFF", lines, 1200);
        ESP_LOGW(TAG_WT2605C, "ShutdownForMusicPlayback: async task failed, synced AT+EDROFF %s",
                 ok ? "OK" : "FAIL");
    }
}

void Wt2605cBluetoothController::PauseForAiWakeup() {
    if (instance_ == nullptr || !instance_->initialized_) {
        return;
    }
    if (!instance_->interactive_mode_running_.load(std::memory_order_acquire)) {
        return;
    }
    instance_->PostAtFireAndForget("AT+PP=1");
    ESP_LOGD(TAG_WT2605C, "PauseForAiWakeup: queued AT+PP=1");
}

bool Wt2605cBluetoothController::IsBluetoothSessionActive() {
    return instance_ != nullptr && instance_->interactive_mode_running_.load(std::memory_order_acquire);
}

bool Wt2605cBluetoothController::IsBluetoothLinkUpCached() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_edr_connsta_ > 0;
}

std::string Wt2605cBluetoothController::GetCachedBluetoothName() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return cached_bluetooth_name_;
}

bool Wt2605cBluetoothController::InitUart() {
    uart_config_t uart_config{};
    uart_config.baud_rate = 115200;
    uart_config.data_bits = UART_DATA_8_BITS;
    uart_config.parity = UART_PARITY_DISABLE;
    uart_config.stop_bits = UART_STOP_BITS_1;
    uart_config.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    uart_config.rx_flow_ctrl_thresh = 0;
    uart_config.source_clk = UART_SCLK_DEFAULT;

    esp_err_t ret = uart_param_config((uart_port_t)kUartPort, &uart_config);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG_WT2605C, "uart_param_config failed: %s", esp_err_to_name(ret));
        return false;
    }

    ret = uart_set_pin((uart_port_t)kUartPort, WT2605_UART_TX_PIN, WT2605_UART_RX_PIN, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG_WT2605C, "uart_set_pin failed: %s", esp_err_to_name(ret));
        return false;
    }

    ret = uart_driver_install((uart_port_t)kUartPort, 2048, 0, 0, nullptr, 0);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG_WT2605C, "uart_driver_install failed: %s", esp_err_to_name(ret));
        return false;
    }
    ESP_LOGI(TAG_WT2605C, "UART ready on tx=%d rx=%d", WT2605_UART_TX_PIN, WT2605_UART_RX_PIN);
    return true;
}

void Wt2605cBluetoothController::StartUartWorkerTask() {
    uart_worker_running_.store(true);
    if (xTaskCreate(UartWorkerTaskEntry, "wt2605c_uart", 4096, this, 5, &uart_worker_task_handle_) != pdPASS) {
        ESP_LOGE(TAG_WT2605C, "Failed to create wt2605c_uart task");
        uart_worker_running_.store(false);
    }
}

void Wt2605cBluetoothController::UartWorkerTaskEntry(void* arg) {
    static_cast<Wt2605cBluetoothController*>(arg)->UartWorkerLoop();
}

void Wt2605cBluetoothController::UartWorkerLoop() {
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (!uart_worker_running_.load(std::memory_order_acquire)) {
            break;
        }
        for (;;) {
            AtTxItem item;
            bool has_item = false;
            {
                std::lock_guard<std::mutex> lk(tx_mutex_);
                if (tx_queue_.empty()) {
                    break;
                }
                item = std::move(tx_queue_.front());
                tx_queue_.pop();
                has_item = true;
            }
            if (!has_item) {
                break;
            }
            ProcessTxItem(item);
        }
    }
    uart_worker_task_handle_ = nullptr;
    vTaskDelete(nullptr);
}

void Wt2605cBluetoothController::EnqueueTxItem(AtTxItem item) {
    if (!initialized_ || !uart_worker_running_.load(std::memory_order_acquire)) {
        if (item.client_done != nullptr) {
            if (item.client_ok != nullptr) {
                *item.client_ok = false;
            }
            xSemaphoreGive(item.client_done);
        }
        return;
    }
    {
        std::lock_guard<std::mutex> lk(tx_mutex_);
        tx_queue_.push(std::move(item));
    }
    if (uart_worker_task_handle_ != nullptr) {
        xTaskNotifyGive(uart_worker_task_handle_);
    } else if (item.client_done != nullptr) {
        if (item.client_ok != nullptr) {
            *item.client_ok = false;
        }
        xSemaphoreGive(item.client_done);
    }
}

void Wt2605cBluetoothController::PostAtFireAndForget(const std::string& cmd) {
    if (!initialized_) {
        return;
    }
    AtTxItem item;
    item.cmd = cmd;
    item.mode = AtSendMode::FireAndForget;
    EnqueueTxItem(std::move(item));
}

bool Wt2605cBluetoothController::EnqueueBlockingWait(const std::string& cmd,
                                                   std::vector<std::string>& lines,
                                                   int timeout_ms,
                                                   const std::vector<std::string>& success_prefixes) {
    if (!initialized_) {
        lines = {"ERR:UART_NOT_INITIALIZED"};
        return false;
    }
    if (uart_worker_task_handle_ != nullptr &&
        xTaskGetCurrentTaskHandle() == uart_worker_task_handle_) {
        ESP_LOGE(TAG_WT2605C, "EnqueueBlockingWait called from uart_worker (deadlock)");
        return false;
    }

    SemaphoreHandle_t sem = xSemaphoreCreateBinary();
    if (sem == nullptr) {
        lines = {"ERR:SEMAPHORE_CREATE_FAILED"};
        return false;
    }

    bool ok = false;
    AtTxItem item;
    item.cmd = cmd;
    item.mode = AtSendMode::WaitCompletion;
    item.timeout_ms = timeout_ms;
    item.success_prefixes = success_prefixes;
    item.client_done = sem;
    item.client_ok = &ok;
    item.client_lines = &lines;

    EnqueueTxItem(std::move(item));
    xSemaphoreTake(sem, portMAX_DELAY);
    vSemaphoreDelete(sem);
    return ok;
}

void Wt2605cBluetoothController::FireForgetWrite(const std::string& cmd) {
    std::string payload = cmd + "\r\n";
    (void)uart_write_bytes((uart_port_t)kUartPort, payload.c_str(), payload.size());
}

bool Wt2605cBluetoothController::ExecuteWaitTransaction(const std::string& cmd,
                                                       std::vector<std::string>& lines,
                                                       int timeout_ms,
                                                       const std::vector<std::string>& success_prefixes) {
    lines.clear();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        pending_response_lines_.clear();
    }
    command_in_progress_.store(true, std::memory_order_release);
    std::string payload = cmd + "\r\n";
    int written = uart_write_bytes((uart_port_t)kUartPort, payload.c_str(), payload.size());
    if (written <= 0) {
        lines = {"ERR:UART_WRITE_FAILED"};
        command_in_progress_.store(false, std::memory_order_release);
        return false;
    }

    const TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms);
    while (xTaskGetTickCount() < deadline) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            while (!pending_response_lines_.empty()) {
                lines.push_back(pending_response_lines_.front());
                pending_response_lines_.pop_front();
            }
        }
        for (const auto& line : lines) {
            if (line == "OK" || line == "+OK" || StartsWith(line, "ERR")) {
                command_in_progress_.store(false, std::memory_order_release);
                goto RESPONSE_DONE;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
RESPONSE_DONE:
    command_in_progress_.store(false, std::memory_order_release);

    if (std::find(lines.begin(), lines.end(), "OK") != lines.end() ||
        std::find(lines.begin(), lines.end(), "+OK") != lines.end()) {
        return true;
    }

    std::vector<std::string> accepted_prefixes = success_prefixes;
    if (accepted_prefixes.empty()) {
        std::string auto_prefix = BuildExpectedResponsePrefix(cmd);
        if (!auto_prefix.empty()) {
            accepted_prefixes.push_back(auto_prefix);
        }
    }
    for (const auto& line : lines) {
        for (const auto& prefix : accepted_prefixes) {
            if (!prefix.empty() && line.rfind(prefix, 0) == 0) {
                return true;
            }
        }
    }
    return false;
}

void Wt2605cBluetoothController::ProcessTxItem(AtTxItem& item) {
    // Serial TX only here; FireAndForget uses short spacing so the module can parse bursts.
    std::lock_guard<std::mutex> at_lock(at_send_mutex_);
    if (item.mode == AtSendMode::FireAndForget) {
        FireForgetWrite(item.cmd);
        vTaskDelay(pdMS_TO_TICKS(2));
        if (item.client_done != nullptr) {
            if (item.client_ok != nullptr) {
                *item.client_ok = true;
            }
            xSemaphoreGive(item.client_done);
        }
        return;
    }

    std::vector<std::string> local_lines;
    std::vector<std::string>& lines =
        item.client_lines != nullptr ? *item.client_lines : local_lines;
    const bool ok =
        ExecuteWaitTransaction(item.cmd, lines, item.timeout_ms, item.success_prefixes);
    if (item.client_ok != nullptr) {
        *item.client_ok = ok;
    }
    if (item.client_done != nullptr) {
        xSemaphoreGive(item.client_done);
    }
}

void Wt2605cBluetoothController::IngestPlaybackTelemetryResponseLines(const std::vector<std::string>& lines) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& line : lines) {
        if (StartsWithIgnoreCase(line, "+MUSICNAME:")) {
            last_music_name_ = Trim(line.substr(strlen("+MUSICNAME:")));
        } else if (StartsWithIgnoreCase(line, "+CURTIME:")) {
            int cur = -1, total = -1;
            size_t p = line.find(':');
            if (p != std::string::npos && sscanf(line.c_str() + p + 1, "%d,%d", &cur, &total) >= 1) {
                last_cur_time_sec_ = cur;
                if (total >= 0) {
                    last_total_time_sec_ = total;
                }
            }
        } else if (StartsWithIgnoreCase(line, "+TOTALTIME:")) {
            int total = -1;
            size_t p = line.find(':');
            if (p != std::string::npos && sscanf(line.c_str() + p + 1, "%d", &total) == 1) {
                last_total_time_sec_ = total;
            }
        } else if (StartsWithIgnoreCase(line, "+BTMUSICTIME:")) {
            int total_sec = -1;
            int cur_sec = -1;
            size_t p = line.find(':');
            if (p != std::string::npos && sscanf(line.c_str() + p + 1, "%d,%d", &total_sec, &cur_sec) == 2) {
                if (total_sec >= 0) {
                    last_total_time_sec_ = total_sec;
                }
                if (cur_sec >= 0) {
                    last_cur_time_sec_ = cur_sec;
                }
            }
        } else if (StartsWithIgnoreCase(line, "+LRC:")) {
            last_lrc_line_ = Trim(line.substr(strlen("+LRC:")));
        }
    }
}

bool Wt2605cBluetoothController::RefreshPlaybackTelemetryBlocking() {
    if (!initialized_) {
        return false;
    }
    // 对齐 nertc_zhengchen_8388-Soundbox-test：同步链保证 CURTIME/TOTALTIME 在应答窗口内写入 last_*（仅 fire-and-forget 时易丢序/不触发 CURTIME?）。
    std::vector<std::string> music_lines;
    std::vector<std::string> cur_lines;
    std::vector<std::string> total_lines;
    std::vector<std::string> sta_lines;

    (void)SendAtCommand("AT+MUSICNAME?", music_lines, 900);
    IngestPlaybackTelemetryResponseLines(music_lines);
    const bool ok = SendAtCommand("AT+GETSTA?", sta_lines, 900);
    if (!ok) {
        return false;
    }

    // +GETSTA: 三段含义与 -test / music_player 一致：字段2==6 表示蓝牙在播；字段3==1 时旧固件才走 CURTIME 分支。
    int play_sta = -1;
    int mid_sta = -1;
    std::string status_raw;
    for (const auto& line : sta_lines) {
        if (StartsWithIgnoreCase(line, "+GETSTA:")) {
            int dev = 0;
            int edr = 0;
            int music = 0;
            if (sscanf(line.c_str(), "+GETSTA:%d,%d,%d", &dev, &edr, &music) == 3) {
                mid_sta = edr;
                play_sta = music;
            }
            status_raw = line;
            break;
        }
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        last_getsta_line_ = status_raw;
    }

    (void)SendAtCommand("AT+TOTALTIME?", total_lines, 900);
    IngestPlaybackTelemetryResponseLines(total_lines);

    const bool want_curtime = (play_sta == 1 || mid_sta == 6);
    if (want_curtime) {
        (void)SendAtCommand("AT+CURTIME?", cur_lines, 900);
        IngestPlaybackTelemetryResponseLines(cur_lines);
    } else if (play_sta == 0 || play_sta == 2) {
        if (play_sta == 0) {
            std::lock_guard<std::mutex> lock(mutex_);
            last_cur_time_sec_ = -1;
        }
    }

    std::function<void(const Wt2605cPlaybackInfo&)> cb;
    Wt2605cPlaybackInfo info;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        info.music_name = last_music_name_;
        info.latest_lrc_line = last_lrc_line_;
        info.cur_time_sec = last_cur_time_sec_;
        info.total_time_sec = last_total_time_sec_;
        info.status_raw = last_getsta_line_;
        cb = on_playback_update_;
    }
    if (cb && interactive_mode_running_.load(std::memory_order_acquire)) {
        cb(info);
    }
    return true;
}

bool Wt2605cBluetoothController::SendAtCommand(
    const std::string& cmd,
    std::vector<std::string>& lines,
    int timeout_ms,
    const std::vector<std::string>& success_prefixes) {
    return EnqueueBlockingWait(cmd, lines, timeout_ms, success_prefixes);
}

std::string Wt2605cBluetoothController::BuildExpectedResponsePrefix(const std::string& cmd) {
    // Example:
    //  AT+EDRNAME?      -> +EDRNAME:
    //  AT+GETSTA?       -> +GETSTA:
    //  AT+COMPLETE=3    -> +COMPLETE: (if module reports command-specific payload)
    if (cmd.rfind("AT+", 0) != 0) {
        return "";
    }
    size_t token_begin = 3;
    size_t token_end = cmd.find_first_of("=? \r\n", token_begin);
    std::string token = (token_end == std::string::npos)
                            ? cmd.substr(token_begin)
                            : cmd.substr(token_begin, token_end - token_begin);
    if (token.empty()) {
        return "";
    }
    return "+" + token + ":";
}

std::string Wt2605cBluetoothController::Trim(const std::string& s) {
    size_t b = 0;
    while (b < s.size() && (s[b] == '\r' || s[b] == '\n' || s[b] == ' ' || s[b] == '\t')) {
        ++b;
    }
    size_t e = s.size();
    while (e > b && (s[e - 1] == '\r' || s[e - 1] == '\n' || s[e - 1] == ' ' || s[e - 1] == '\t')) {
        --e;
    }
    return s.substr(b, e - b);
}

bool Wt2605cBluetoothController::StartsWith(const std::string& s, const char* prefix) {
    return s.rfind(prefix, 0) == 0;
}

bool Wt2605cBluetoothController::StartsWithIgnoreCase(const std::string& s, const char* prefix) {
    if (prefix == nullptr) {
        return false;
    }
    for (size_t i = 0; prefix[i] != '\0'; ++i) {
        if (i >= s.size()) {
            return false;
        }
        if (std::tolower(static_cast<unsigned char>(s[i])) !=
            std::tolower(static_cast<unsigned char>(prefix[i]))) {
            return false;
        }
    }
    return true;
}

bool Wt2605cBluetoothController::SetBluetoothName(const std::string& name) {
    std::vector<std::string> lines;
    return SendAtCommand("AT+EDRNAME=" + name, lines, 1200);
}

bool Wt2605cBluetoothController::GetBluetoothName(std::string& name) {
    std::vector<std::string> lines;
    if (!SendAtCommand("AT+EDRNAME?", lines, 1200)) {
        return false;
    }
    for (const auto& line : lines) {
        if (StartsWith(line, "+EDRNAME:")) {
            name = Trim(line.substr(strlen("+EDRNAME:")));
            return true;
        }
    }
    return false;
}

bool Wt2605cBluetoothController::SetConnectableMode(int mode) {
    if (mode < 0 || mode > 3) {
        return false;
    }
    std::vector<std::string> lines;
    return SendAtCommand("AT+COMPLETE=" + std::to_string(mode), lines, 1000);
}

bool Wt2605cBluetoothController::SendBluetoothPp(bool pause) {
    const std::string cmd = pause ? "AT+PP=1" : "AT+PP=0";
    PostAtFireAndForget(cmd);
    return true;
}

bool Wt2605cBluetoothController::PlayPause() {
    return SendBluetoothPp(false);
}

bool Wt2605cBluetoothController::NextTrack() {
    PostAtFireAndForget("AT+NEXT");
    return true;
}

bool Wt2605cBluetoothController::PrevTrack() {
    PostAtFireAndForget("AT+PREV");
    return true;
}

bool Wt2605cBluetoothController::SetVolume(int volume) {
    if (volume < 0 || volume > 31) {
        return false;
    }
    PostAtFireAndForget("AT+VOL=" + std::to_string(volume));
    return true;
}

bool Wt2605cBluetoothController::EnableLyricsPush(bool enable) {
    PostAtFireAndForget(std::string("AT+LRC=") + (enable ? "1" : "0"));
    return true;
}

bool Wt2605cBluetoothController::IsBluetoothConnected() {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_edr_connsta_ > 0;
}

bool Wt2605cBluetoothController::GetNowPlaying(Wt2605cPlaybackInfo& info) {
    std::lock_guard<std::mutex> lock(mutex_);
    info.music_name = last_music_name_;
    info.latest_lrc_line = last_lrc_line_;
    info.cur_time_sec = last_cur_time_sec_;
    info.total_time_sec = last_total_time_sec_;
    info.status_raw = last_getsta_line_;
    return true;
}

bool Wt2605cBluetoothController::ExecuteRawAt(const std::string& cmd, std::vector<std::string>& lines, int timeout_ms) {
    return SendAtCommand(cmd, lines, timeout_ms);
}

void Wt2605cBluetoothController::EnsureStandbyMode() {
    auto& app = Application::GetInstance();
    app.Close();
    app.Schedule([&app]() {
        app.SetAISleep();
        app.SetDeviceState(kDeviceStateIdle);
    });
}

bool Wt2605cBluetoothController::ExecuteControlAt(const std::string& cmd, int timeout_ms) {
    (void)timeout_ms;
    PostAtFireAndForget(cmd);
    return true;
}

void Wt2605cBluetoothController::SetPlaybackUpdateCallback(std::function<void(const Wt2605cPlaybackInfo& info)> callback) {
    std::lock_guard<std::mutex> lock(mutex_);
    on_playback_update_ = std::move(callback);
}

void Wt2605cBluetoothController::StartReceiverTask() {
    xTaskCreate(
        [](void* arg) {
            static_cast<Wt2605cBluetoothController*>(arg)->ReceiverLoop();
        },
        "wt2605c_rx",
        4096,
        this,
        4,
        nullptr);
}

void Wt2605cBluetoothController::StartBootstrapTask() {
    xTaskCreate(
        [](void* arg) {
            static_cast<Wt2605cBluetoothController*>(arg)->BootstrapLoop();
            vTaskDelete(nullptr);
        },
        "wt2605c_boot",
        3072,
        this,
        3,
        nullptr);
}

void Wt2605cBluetoothController::InteractiveModeTaskEntry(void* arg) {
    auto* self = static_cast<Wt2605cBluetoothController*>(arg);
    self->InteractiveModeLoop();
    self->interactive_mode_running_.store(false, std::memory_order_release);
    self->interactive_mode_task_handle_ = nullptr;
    vTaskDelete(nullptr);
}

bool Wt2605cBluetoothController::StartBluetoothInteractiveMode() {
    if (!initialized_) {
        return false;
    }
    bool expected = false;
    if (!interactive_mode_running_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        interactive_reenter_uart_pending_.store(true, std::memory_order_release);
        return true;
    }
    // Exclusive with NetEase/local playback: stop streams before opening BT.
    MusicPlayer::GetInstance().StopPlaybackForBluetoothExclusiveMode();
    xTaskCreate(
        InteractiveModeTaskEntry,
        "wt2605c_interactive",
        4096,
        this,
        4,
        &interactive_mode_task_handle_);
    return true;
}

void Wt2605cBluetoothController::StopBluetoothInteractiveMode() {
    interactive_mode_running_.store(false, std::memory_order_release);
    interactive_reenter_uart_pending_.store(false, std::memory_order_release);
    // 使已在 Application 队列中的播放 UI 任务全部作废（避免切网易云后又进蓝牙时套用旧快照）
    playback_ui_epoch_.fetch_add(1, std::memory_order_acq_rel);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        last_edr_connsta_ = -1;
        last_getsta_line_.clear();
        last_music_name_.clear();
        last_lrc_line_.clear();
        last_cur_time_sec_ = -1;
        last_total_time_sec_ = -1;
    }
    MusicPlayer::SetMusicUIActive(false);
}

void Wt2605cBluetoothController::ScheduleBluetoothConnectedFeedbackIfNeeded() {
    if (!interactive_mode_running_.load(std::memory_order_acquire)) {
        return;
    }
    bool expected = false;
    if (!bt_connect_success_announced_.compare_exchange_strong(
            expected, true, std::memory_order_acq_rel)) {
        return;
    }
    Application::GetInstance().Schedule([]() {
        Application::GetInstance().PlaySound(Lang::Sounds::OGG_SUCCESS);
        auto* lcd = dynamic_cast<LcdDisplay*>(Board::GetInstance().GetDisplay());
        if (lcd == nullptr) {
            return;
        }
        auto* ui = lcd->GetMusicPlayerUI();
        if (ui != nullptr && ui->IsVisible()) {
            ui->HideHintPopup();
            ui->ShowHintPopup("连接蓝牙成功", 1500);
        }
    });
}

void Wt2605cBluetoothController::InteractiveModeLoop() {
    auto& app = Application::GetInstance();
    auto& board = Board::GetInstance();
    auto* display = board.GetDisplay();
    const std::string cached_name = GetCachedBluetoothName();
    const std::string bt_name = cached_name.empty() ? "Qudou" : cached_name;
    const std::string connect_hint = std::string("请使用手机连接蓝牙\n") + bt_name;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        last_music_name_.clear();
        last_lrc_line_.clear();
        last_getsta_line_.clear();
        last_cur_time_sec_ = 0;
        last_total_time_sec_ = -1;
    }
    PostAtFireAndForget("AT+EDRON");
    PostAtFireAndForget("AT+LRC=1");

    bt_connect_success_announced_.store(false);

    bool need_pp_if_linked = true;
    bool connected_prev = false;
    bool ui_in_music_mode_prev = false;
    int reminder_ticks = 0;
    int edr_poll_phase = 0;
    while (interactive_mode_running_.load(std::memory_order_acquire)) {
        edr_poll_phase++;
        if ((edr_poll_phase % 2) == 0) {
            PostAtFireAndForget("AT+EDRCONNSTA?");
        }

        if (interactive_reenter_uart_pending_.exchange(false, std::memory_order_acq_rel)) {
            PostAtFireAndForget("AT+PP=0");
        }

        const DeviceState state = app.GetDeviceState();
        const bool standby = (state == kDeviceStateIdle);

        // Only switch UI when state changes to avoid flicker.
        if (standby != ui_in_music_mode_prev) {
            MusicPlayer::SetMusicUIActive(standby);
            app.Schedule([&board]() {
                auto* lcd = dynamic_cast<LcdDisplay*>(board.GetDisplay());
                if (lcd && lcd->GetMusicPlayerUI()) {
                    auto* ui = lcd->GetMusicPlayerUI();
                    if (MusicPlayer::IsMusicUIActive() && !ui->IsVisible()) {
                        ui->Show();
                    } else if (!MusicPlayer::IsMusicUIActive() && ui->IsVisible()) {
                        ui->Hide();
                    }
                }
            });
            ui_in_music_mode_prev = standby;
        }

        const bool connected = IsBluetoothLinkUpCached();
        if (need_pp_if_linked && connected) {
            PostAtFireAndForget("AT+PP=0");
            need_pp_if_linked = false;
        }

        if (!connected) {
            bt_connect_success_announced_.store(false);
            reminder_ticks++;
            if (display && (reminder_ticks % 15 == 0)) {
                app.Schedule([&board, connect_hint]() {
                    auto* lcd = dynamic_cast<LcdDisplay*>(board.GetDisplay());
                    if (lcd && lcd->GetMusicPlayerUI() && lcd->GetMusicPlayerUI()->IsVisible()) {
                        lcd->GetMusicPlayerUI()->ShowHintPopup(connect_hint.c_str(), 8000);
                    }
                });
            }
        } else {
            if (!connected_prev && display) {
                ScheduleBluetoothConnectedFeedbackIfNeeded();
            }
             (void)RefreshPlaybackTelemetryBlocking();
            if (!connected_prev) {
                vTaskDelay(pdMS_TO_TICKS(220));
                (void)RefreshPlaybackTelemetryBlocking();
                vTaskDelay(pdMS_TO_TICKS(450));
                (void)RefreshPlaybackTelemetryBlocking();
            }
        }
        connected_prev = connected;
        // Poll faster while waiting for phone (was 1s-only → toast felt ~1s late after link up).
        vTaskDelay(pdMS_TO_TICKS(connected ? 1000 : 250));
    }
}

void Wt2605cBluetoothController::BootstrapLoop() {
    vTaskDelay(pdMS_TO_TICKS(120));

    std::vector<std::string> lines;
    (void)SendAtCommand("AT+EDROFF", lines, 1200);

    lines.clear();
    bool got_name = false;
    const bool name_ok = SendAtCommand("AT+EDRNAME?", lines, 1500, {"+EDRNAME:"});
    if (name_ok) {
        for (const auto& line : lines) {
            if (StartsWithIgnoreCase(line, "+EDRNAME:")) {
                std::lock_guard<std::mutex> lock(mutex_);
                cached_bluetooth_name_ = Trim(line.substr(strlen("+EDRNAME:")));
                got_name = !cached_bluetooth_name_.empty();
                break;
            }
        }
    }
    if (!name_ok || !got_name) {
        ESP_LOGW(TAG_WT2605C, "Boot: AT+EDRNAME? failed or empty (bt stays off via EDROFF)");
    }
}

void Wt2605cBluetoothController::ReceiverLoop() {
    while (initialized_) {
        uint8_t buf[64];
        int len = uart_read_bytes((uart_port_t)kUartPort, buf, sizeof(buf), pdMS_TO_TICKS(50));
        if (len <= 0) {
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }

        std::vector<std::string> parsed_lines;
        {
            // Single consumer model: only receiver task reads UART.
            std::lock_guard<std::mutex> lock(mutex_);
            rx_buffer_.append(reinterpret_cast<char*>(buf), len);
            size_t pos = 0;
            while ((pos = rx_buffer_.find_first_of("\r\n")) != std::string::npos) {
                std::string line = Trim(rx_buffer_.substr(0, pos));
                size_t erase_len = pos + 1;
                while (erase_len < rx_buffer_.size() && (rx_buffer_[erase_len] == '\r' || rx_buffer_[erase_len] == '\n')) {
                    ++erase_len;
                }
                rx_buffer_.erase(0, erase_len);
                if (line.empty()) {
                    continue;
                }
                parsed_lines.push_back(line);
                if (command_in_progress_.load(std::memory_order_acquire)) {
                    pending_response_lines_.push_back(line);
                }
            }
        }

        for (const auto& line : parsed_lines) {
            // ESP_LOGW(TAG_WT2605C, "RX: %s", line.c_str());
            HandleParsedLine(line);
        }
    }
}

void Wt2605cBluetoothController::HandleParsedLine(const std::string& line) {
    bool changed = false;
    bool schedule_connect_feedback = false;
    std::function<void(const Wt2605cPlaybackInfo&)> cb;
    Wt2605cPlaybackInfo info;
    bool should_invoke = false;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (StartsWithIgnoreCase(line, "+MUSICNAME:")) {
            last_music_name_ = Trim(line.substr(strlen("+MUSICNAME:")));
            changed = true;
        } else if (StartsWithIgnoreCase(line, "+EDRNAME:")) {
            cached_bluetooth_name_ = Trim(line.substr(strlen("+EDRNAME:")));
        } else if (StartsWithIgnoreCase(line, "+CURTIME:")) {
            int cur = -1, total = -1;
            size_t p = line.find(':');
            if (p != std::string::npos && sscanf(line.c_str() + p + 1, "%d,%d", &cur, &total) >= 1) {
                last_cur_time_sec_ = cur;
                if (total >= 0) {
                    last_total_time_sec_ = total;
                }
                changed = true;
            }
        } else if (StartsWithIgnoreCase(line, "+TOTALTIME:")) {
            int total = -1;
            size_t p = line.find(':');
            if (p != std::string::npos && sscanf(line.c_str() + p + 1, "%d", &total) == 1) {
                if (last_total_time_sec_ != total) {
                    last_total_time_sec_ = total;
                    changed = true;
                }
            }
        } else if (StartsWithIgnoreCase(line, "+BTMUSICTIME:")) {
            // 模组推送：+BTMUSICTIME:总时长(秒),当前进度(秒)
            int total_sec = -1;
            int cur_sec = -1;
            size_t p = line.find(':');
            if (p != std::string::npos && sscanf(line.c_str() + p + 1, "%d,%d", &total_sec, &cur_sec) == 2) {
                if (total_sec >= 0) {
                    last_total_time_sec_ = total_sec;
                }
                if (cur_sec >= 0) {
                    last_cur_time_sec_ = cur_sec;
                }
                changed = true;
            }
        } else if (StartsWithIgnoreCase(line, "+LRC:")) {
            last_lrc_line_ = Trim(line.substr(strlen("+LRC:")));
            changed = true;
        } else if (StartsWithIgnoreCase(line, "+GETSTA:")) {
            last_getsta_line_ = line;
            changed = true;
        } else if (StartsWithIgnoreCase(line, "+EDRCONNSTA:")) {
            int sta = 0;
            size_t p = line.find(':');
            if (p != std::string::npos && sscanf(line.c_str() + p + 1, "%d", &sta) == 1) {
                const int prev_sta = last_edr_connsta_;
                last_edr_connsta_ = sta;
                if (interactive_mode_running_.load(std::memory_order_acquire)) {
                    if (sta > 0 && prev_sta <= 0) {
                        schedule_connect_feedback = true;
                    } else if (sta <= 0 && prev_sta > 0) {
                        bt_connect_success_announced_.store(false);
                    }
                }
            }
        }

        // 仅蓝牙交互模式内才把歌词/进度推给音乐页；切网易云后 interactive 已停，勿再回调（会盖住占位文案）
        if (changed && on_playback_update_ &&
            interactive_mode_running_.load(std::memory_order_acquire)) {
            info.music_name = last_music_name_;
            info.latest_lrc_line = last_lrc_line_;
            info.cur_time_sec = last_cur_time_sec_;
            info.total_time_sec = last_total_time_sec_;
            info.status_raw = last_getsta_line_;
            cb = on_playback_update_;
            should_invoke = true;
        }
    }

    if (schedule_connect_feedback) {
        ScheduleBluetoothConnectedFeedbackIfNeeded();
    }
    if (should_invoke && cb) {
        cb(info);
    }
}

bool Wt2605cBluetoothController::EnterBluetoothMusicModeFromUi() {
    if (!initialized_) {
        return false;
    }
    EnsureStandbyMode();
    if (interactive_mode_running_.load(std::memory_order_acquire)) {
        interactive_reenter_uart_pending_.store(true, std::memory_order_release);
        return true;
    }
    return StartBluetoothInteractiveMode();
}

bool Wt2605cBluetoothController::ToggleBluetoothPauseResumeForUi() {
    if (!interactive_mode_running_.load(std::memory_order_acquire)) {
        return false;
    }
    std::string raw;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        raw = last_getsta_line_;
    }
    int dev = 0;
    int mid_sta = -1;
    int tail = 0;
    if (sscanf(raw.c_str(), "+GETSTA:%d,%d,%d", &dev, &mid_sta, &tail) == 3) {
        PostAtFireAndForget(mid_sta == 6 ? "AT+PP=1" : "AT+PP=0");
        return true;
    }
    PostAtFireAndForget("AT+GETSTA?");
    return true;
}

bool Wt2605cBluetoothController::BluetoothPausePlaybackForUi() {
    if (!interactive_mode_running_.load(std::memory_order_acquire)) {
        return false;
    }
    return SendBluetoothPp(true);
}

bool Wt2605cBluetoothController::BluetoothResumePlaybackForUi() {
    if (!interactive_mode_running_.load(std::memory_order_acquire)) {
        return false;
    }
    return SendBluetoothPp(false);
}
