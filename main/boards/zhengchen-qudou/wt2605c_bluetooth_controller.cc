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
#include "mcp_server.h"
#include "application.h"
#include "boards/common/board.h"
#include "display/lcd_display.h"
#include "display/music_player_ui.h"
#include "music_player/music_player.h"
#include "assets/lang_config.h"

static const char* TAG_WT2605C = "WT2605C_BT";
Wt2605cBluetoothController* Wt2605cBluetoothController::instance_ = nullptr;

Wt2605cBluetoothController::Wt2605cBluetoothController() {
    instance_ = this;
    initialized_ = InitUart();
    if (initialized_) {
        auto& mcp = McpServer::GetInstance();
        mcp.AddTool("self.bluetooth_audio.enter_player_mode",
            "进入蓝牙音乐模式：进入待命、打开蓝牙、开启歌词推送、切换音乐UI、等待用户连接并实时更新歌词和进度。若已连接蓝牙，则直接发送播放/暂停切换用于开始播放。",
            PropertyList(),
            [this](const PropertyList& properties) -> ReturnValue {
                EnsureStandbyMode();
                bool started = StartBluetoothInteractiveMode();
                if (!started) {
                    return std::string("{\"success\":false,\"error\":\"start_failed\"}");
                }
                // If already connected, treat "enter" as "start playing" for better UX.
                if (IsBluetoothConnected()) {
                    const bool ok = ExecuteControlAt("AT+PP");
                    return ok ? std::string("{\"success\":true,\"message\":\"bluetooth_connected_start_play\"}")
                              : std::string("{\"success\":false,\"message\":\"bluetooth_connected_start_play_failed\"}");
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
            "蓝牙音乐暂停。若已在暂停状态则不再发送切换指令（避免唤醒后误触继续播放）。",
            PropertyList(),
            [this](const PropertyList& properties) -> ReturnValue {
                if (!interactive_mode_running_.load(std::memory_order_acquire)) {
                    return std::string("{\"success\":false,\"error\":\"bluetooth_mode_inactive\",\"hint\":\"call self.bluetooth_audio.enter_player_mode first\"}");
                }
                int btconn_sta = -1;
                if (!FetchMusicSta(&btconn_sta)) {
                    return std::string("{\"success\":false,\"error\":\"getsta_failed\"}");
                }
                if (btconn_sta != 6) {
                    return std::string("{\"success\":true,\"action\":\"already_paused\"}");
                }
                const bool ok = ExecuteControlAt("AT+PP");
                return ok ? std::string("{\"success\":true,\"action\":\"paused\"}")
                          : std::string("{\"success\":false,\"action\":\"pause\"}");
            });
        mcp.AddTool("self.bluetooth_audio.resume",
            "蓝牙音乐继续播放。处于播放模式(btconnsta==6)时发送播放/暂停切换指令。",
            PropertyList(),
            [this](const PropertyList& properties) -> ReturnValue {
                if (!interactive_mode_running_.load(std::memory_order_acquire)) {
                    return std::string("{\"success\":false,\"error\":\"bluetooth_mode_inactive\",\"hint\":\"call self.bluetooth_audio.enter_player_mode first\"}");
                }
                int btconn_sta = -1;
                if (!FetchMusicSta(&btconn_sta)) {
                    return std::string("{\"success\":false,\"error\":\"getsta_failed\"}");
                }
                if (btconn_sta != 6) {
                    return std::string("{\"success\":false,\"error\":\"bluetooth_not_in_play_mode\"}");
                }
                const bool ok = ExecuteControlAt("AT+PP");
                return ok ? std::string("{\"success\":true,\"action\":\"resume_toggle_sent\"}")
                          : std::string("{\"success\":false,\"action\":\"resume_toggle_sent\"}");
            });
        mcp.AddTool("self.bluetooth_audio.turn_off",
            "关闭蓝牙音乐模式并关闭蓝牙。",
            PropertyList(),
            [this](const PropertyList& properties) -> ReturnValue {
                StopBluetoothInteractiveMode();
                const bool ok = ExecuteControlAt("AT+EDROFF", 1200);
                return ok ? std::string("{\"success\":true,\"action\":\"bluetooth_off\"}")
                          : std::string("{\"success\":false,\"action\":\"bluetooth_off\"}");
            });
        StartReceiverTask();
        StartBootstrapTask();
    }
}

Wt2605cBluetoothController::~Wt2605cBluetoothController() {
    if (instance_ == this) {
        instance_ = nullptr;
    }
    if (initialized_) {
        uart_driver_delete((uart_port_t)kUartPort);
    }
}

void Wt2605cBluetoothController::ShutdownForMusicPlayback() {
    if (instance_ == nullptr || !instance_->initialized_) {
        return;
    }
    instance_->EnsureStandbyMode();
    instance_->StopBluetoothInteractiveMode();
    std::vector<std::string> lines;
    const bool ok = instance_->SendAtCommand("AT+EDROFF", lines, 1200);
    ESP_LOGI(TAG_WT2605C, "ShutdownForMusicPlayback: AT+EDROFF %s", ok ? "OK" : "FAIL");
}

void Wt2605cBluetoothController::PauseForAiWakeup() {
    if (instance_ == nullptr || !instance_->initialized_) {
        return;
    }
    if (!instance_->interactive_mode_running_.load(std::memory_order_acquire)) {
        return;
    }
    int btconn_sta = -1;
    if (instance_->FetchMusicSta(&btconn_sta)) {
        if (btconn_sta != 6) {
            ESP_LOGI(TAG_WT2605C, "PauseForAiWakeup: skip AT+PP (btconnsta=%d)", btconn_sta);
            return;
        }
    } else {
        ESP_LOGW(TAG_WT2605C, "PauseForAiWakeup: GETSTA failed, fallback AT+PP");
    }
    std::vector<std::string> lines;
    const bool ok = instance_->SendAtCommand("AT+PP", lines, 900);
    ESP_LOGI(TAG_WT2605C, "PauseForAiWakeup: AT+PP %s", ok ? "OK" : "FAIL");
}

bool Wt2605cBluetoothController::IsBluetoothSessionActive() {
    return instance_ != nullptr && instance_->interactive_mode_running_.load(std::memory_order_acquire);
}

bool Wt2605cBluetoothController::InitUart() {
    uart_config_t uart_config = {
        .baud_rate = 115200,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .rx_flow_ctrl_thresh = 0,
        .source_clk = UART_SCLK_DEFAULT,
    };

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

bool Wt2605cBluetoothController::SendAtCommand(
    const std::string& cmd,
    std::vector<std::string>& lines,
    int timeout_ms,
    const std::vector<std::string>& success_prefixes) {
    if (!initialized_) {
        lines = {"ERR:UART_NOT_INITIALIZED"};
        return false;
    }

    std::lock_guard<std::mutex> at_lock(at_send_mutex_);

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
            if (line == "OK" || StartsWith(line, "ERR")) {
                command_in_progress_.store(false, std::memory_order_release);
                // Continue with generic success matching below.
                goto RESPONSE_DONE;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
RESPONSE_DONE:
    command_in_progress_.store(false, std::memory_order_release);

    if (std::find(lines.begin(), lines.end(), "OK") != lines.end()) {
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

bool Wt2605cBluetoothController::PlayPause() {
    std::vector<std::string> lines;
    return SendAtCommand("AT+PP", lines, 800);
}

bool Wt2605cBluetoothController::NextTrack() {
    std::vector<std::string> lines;
    return SendAtCommand("AT+NEXT", lines, 800);
}

bool Wt2605cBluetoothController::PrevTrack() {
    std::vector<std::string> lines;
    return SendAtCommand("AT+PREV", lines, 800);
}

bool Wt2605cBluetoothController::SetVolume(int volume) {
    if (volume < 0 || volume > 31) {
        return false;
    }
    std::vector<std::string> lines;
    return SendAtCommand("AT+VOL=" + std::to_string(volume), lines, 1000);
}

bool Wt2605cBluetoothController::EnableLyricsPush(bool enable) {
    std::vector<std::string> lines;
    bool ok = SendAtCommand(std::string("AT+LRC=") + (enable ? "1" : "0"), lines, 1000);
    return ok;
}

bool Wt2605cBluetoothController::IsBluetoothConnected() {
    std::vector<std::string> lines;
    bool ok = SendAtCommand("AT+EDRCONNSTA?", lines, 1000, {"+EDRCONNSTA:"});
    if (!ok) {
        return false;
    }
    for (const auto& line : lines) {
        if (StartsWithIgnoreCase(line, "+EDRCONNSTA:")) {
            int sta = 0;
            if (sscanf(line.c_str(), "+EDRCONNSTA:%d", &sta) == 1) {
                last_edr_connsta_ = sta;
                return (sta > 0);
            }
        }
    }
    return false;
}

bool Wt2605cBluetoothController::FetchMusicSta(int* btconn_sta) {
    if (btconn_sta == nullptr) {
        return false;
    }
    std::vector<std::string> sta_lines;
    if (!SendAtCommand("AT+GETSTA?", sta_lines, 900)) {
        ESP_LOGW(TAG_WT2605C, "AT+GETSTA? failed");
        return false;
    }
    for (const auto& line : sta_lines) {
        ESP_LOGI(TAG_WT2605C, "AT+GETSTA? RX: %s", line.c_str());
    }
    for (const auto& line : sta_lines) {
        if (StartsWithIgnoreCase(line, "+GETSTA:")) {
            int btsta = 0;
            int parsed_btconn_sta = 0;
            int musicsta = 0;
            if (sscanf(line.c_str(), "+GETSTA:%d,%d,%d", &btsta, &parsed_btconn_sta, &musicsta) == 3) {
                *btconn_sta = parsed_btconn_sta;
                ESP_LOGI(TAG_WT2605C, "AT+GETSTA? parsed btsta=%d btconnsta=%d musicsta=%d", btsta, parsed_btconn_sta, musicsta);
                return true;
            }
        }
    }
    ESP_LOGW(TAG_WT2605C, "AT+GETSTA? response missing +GETSTA line");
    return false;
}

bool Wt2605cBluetoothController::GetNowPlaying(Wt2605cPlaybackInfo& info) {
    std::vector<std::string> music_lines;
    std::vector<std::string> cur_lines;
    std::vector<std::string> total_lines;
    std::vector<std::string> sta_lines;
    SendAtCommand("AT+MUSICNAME?", music_lines, 900);
    bool ok = SendAtCommand("AT+GETSTA?", sta_lines, 900);
    if (!ok) {
        return false;
    }
    int play_sta = -1;
    for (const auto& line : sta_lines) {
        if (StartsWithIgnoreCase(line, "+GETSTA:")) {
            int dev = 0;
            int edr = 0;
            int music = 0;
            if (sscanf(line.c_str(), "+GETSTA:%d,%d,%d", &dev, &edr, &music) == 3) {
                play_sta = music;
            }
            info.status_raw = line;
            break;
        }
    }

    SendAtCommand("AT+TOTALTIME?", total_lines, 900);

    if (play_sta == 1) {
        ESP_LOGI(TAG_WT2605C, "TX: AT+CURTIME?");
        bool cur_ok = SendAtCommand("AT+CURTIME?", cur_lines, 900);
        if (!cur_ok) {
            // Playing state but CURTIME failed: mark unavailable for UI.
            last_cur_time_sec_ = -1;
            if (!cur_lines.empty()) {
                for (const auto& line : cur_lines) {
                    ESP_LOGI(TAG_WT2605C, "CURTIME RX: %s", line.c_str());
                }
            } else {
                ESP_LOGI(TAG_WT2605C, "CURTIME RX: <empty>");
            }
        }
        for (const auto& line : cur_lines) {
            if (StartsWithIgnoreCase(line, "+CURTIME:")) {
                ESP_LOGI(TAG_WT2605C, "CURTIME RX: %s", line.c_str());
            }
        }
    } else if (play_sta == 0 || play_sta == 2) {
        // stopped/paused: module may return ERR:1 for CURTIME, keep UI stable.
        if (play_sta == 0) {
            last_cur_time_sec_ = -1;
        }
    }

    info.music_name = last_music_name_;
    info.latest_lrc_line = last_lrc_line_;
    info.cur_time_sec = last_cur_time_sec_;
    info.total_time_sec = last_total_time_sec_;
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
    std::vector<std::string> lines;
    return SendAtCommand(cmd, lines, timeout_ms);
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
        return true;
    }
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
    MusicPlayer::SetMusicUIActive(false);
}

void Wt2605cBluetoothController::InteractiveModeLoop() {
    auto& app = Application::GetInstance();
    auto& board = Board::GetInstance();
    auto* display = board.GetDisplay();
    const std::string bt_name = cached_bluetooth_name_.empty() ? "Qudou" : cached_bluetooth_name_;
    const std::string connect_hint = std::string("请使用手机连接蓝牙\n") + bt_name;

    // Step 1: force standby (close AI channel + AI sleep)
    app.Close();
    app.Schedule([&app]() {
        app.SetAISleep();
        app.SetDeviceState(kDeviceStateIdle);
    });

    // Step 2: open bluetooth and LRC push
    std::vector<std::string> lines;
    // Reset playback cache when entering bluetooth mode.
    last_music_name_.clear();
    last_lrc_line_.clear();
    last_cur_time_sec_ = 0;
    last_total_time_sec_ = -1;
    SendAtCommand("AT+EDRON", lines, 1000);
    lines.clear();
    SendAtCommand("AT+LRC=1", lines, 1000, {"+LRC:"});

    // Step 3: initialize music UI baseline (--:-- until real playback is available)
    app.Schedule([&board]() {
        auto* lcd = dynamic_cast<LcdDisplay*>(board.GetDisplay());
        if (lcd && lcd->GetMusicPlayerUI()) {
            lcd->GetMusicPlayerUI()->Show();
            lcd->GetMusicPlayerUI()->SetStatusText("AI蓝牙音乐");
            lcd->GetMusicPlayerUI()->SetSongInfo("Bluetooth Music", "Waiting...");
            lcd->GetMusicPlayerUI()->SetTimes("--:--", "");
        }
    });

    bool connected_prev = false;
    bool ui_in_music_mode_prev = false;
    int reminder_ticks = 0;
    int playing_log_ticks = 0;
    app.Schedule([&board, connect_hint]() {
        auto* lcd = dynamic_cast<LcdDisplay*>(board.GetDisplay());
        if (lcd && lcd->GetMusicPlayerUI() && lcd->GetMusicPlayerUI()->IsVisible()) {
            lcd->GetMusicPlayerUI()->ShowHintPopup(connect_hint.c_str(), 0);
        }
    });
    while (interactive_mode_running_.load(std::memory_order_acquire)) {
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

        bool connected = IsBluetoothConnected();
        if (!connected) {
            reminder_ticks++;
            if (display && (reminder_ticks % 3 == 0)) {
                app.Schedule([&board, connect_hint]() {
                    auto* lcd = dynamic_cast<LcdDisplay*>(board.GetDisplay());
                    if (lcd && lcd->GetMusicPlayerUI() && lcd->GetMusicPlayerUI()->IsVisible()) {
                        lcd->GetMusicPlayerUI()->ShowHintPopup(connect_hint.c_str(), 0);
                    }
                });
            }
            // Not connected: keep left progress fixed at --:--.
            if (standby) {
                app.Schedule([&board]() {
                    auto* lcd = dynamic_cast<LcdDisplay*>(board.GetDisplay());
                    if (lcd && lcd->GetMusicPlayerUI()) {
                        auto* ui = lcd->GetMusicPlayerUI();
                        if (ui->IsVisible()) {
                            ui->SetTimes("--:--", "");
                        }
                    }
                });
            }
        } else {
            if (!connected_prev && display) {
                app.PlaySound(Lang::Sounds::OGG_SUCCESS);
                app.Schedule([&board]() {
                    auto* lcd = dynamic_cast<LcdDisplay*>(board.GetDisplay());
                    if (lcd && lcd->GetMusicPlayerUI() && lcd->GetMusicPlayerUI()->IsVisible()) {
                        lcd->GetMusicPlayerUI()->HideHintPopup();
                        lcd->GetMusicPlayerUI()->ShowHintPopup("连接蓝牙成功", 1500);
                    }
                });
            }
            Wt2605cPlaybackInfo info;
            if (GetNowPlaying(info)) {
                int btsta = 0;
                int btconnsta = 0;
                int musicsta = 0;
                const bool parsed_sta = (sscanf(info.status_raw.c_str(), "+GETSTA:%d,%d,%d", &btsta, &btconnsta, &musicsta) == 3);
                if (parsed_sta && btconnsta == 6) {
                    playing_log_ticks++;
                    if (playing_log_ticks >= 30) {
                        std::vector<std::string> cur_lines;
                        const bool cur_ok = SendAtCommand("AT+CURTIME?", cur_lines, 900);
                        ESP_LOGI(TAG_WT2605C, "30s playing probe: AT+CURTIME? %s (btsta=%d btconnsta=%d musicsta=%d)",
                                 cur_ok ? "OK" : "FAIL", btsta, btconnsta, musicsta);
                        for (const auto& line : cur_lines) {
                            ESP_LOGI(TAG_WT2605C, "30s playing probe RX: %s", line.c_str());
                        }
                        playing_log_ticks = 0;
                    }
                } else {
                    playing_log_ticks = 0;
                }

                std::function<void(const Wt2605cPlaybackInfo&)> cb;
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    cb = on_playback_update_;
                }
                if (cb) {
                    // Actively push once per loop (~1s) so UI progress follows CURTIME.
                    cb(info);
                }
            }
        }
        connected_prev = connected;
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

void Wt2605cBluetoothController::BootstrapLoop() {
    // Boot policy:
    // 0) default close bluetooth
    // 1) read and cache bluetooth name
    vTaskDelay(pdMS_TO_TICKS(300));

    std::vector<std::string> lines;
    bool off_ok = SendAtCommand("AT+EDROFF", lines, 1200);
    ESP_LOGI(TAG_WT2605C, "Boot setup: AT+EDROFF %s", off_ok ? "OK" : "FAIL");

    lines.clear();
    bool name_ok = SendAtCommand("AT+EDRNAME?", lines, 1500, {"+EDRNAME:"});
    if (name_ok) {
        for (const auto& line : lines) {
            if (StartsWithIgnoreCase(line, "+EDRNAME:")) {
                cached_bluetooth_name_ = Trim(line.substr(strlen("+EDRNAME:")));
                break;
            }
        }
        ESP_LOGI(TAG_WT2605C, "Boot setup: cached bt name=%s", cached_bluetooth_name_.c_str());
    } else {
        ESP_LOGW(TAG_WT2605C, "Boot setup: failed to read bt name");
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
            if (StartsWithIgnoreCase(line, "+CURTIME:") ||
                StartsWithIgnoreCase(line, "ERR:") ||
                StartsWithIgnoreCase(line, "+GETSTA:")) {
                // ESP_LOGI(TAG_WT2605C, "UART RX: %s", line.c_str());
            }
            HandleParsedLine(line);
        }
    }
}

void Wt2605cBluetoothController::HandleParsedLine(const std::string& line) {
    bool changed = false;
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
    } else if (StartsWithIgnoreCase(line, "+LRC:")) {
        last_lrc_line_ = Trim(line.substr(strlen("+LRC:")));
        changed = true;
    } else if (StartsWithIgnoreCase(line, "+EDRCONNSTA:")) {
        int sta = 0;
        size_t p = line.find(':');
        if (p != std::string::npos && sscanf(line.c_str() + p + 1, "%d", &sta) == 1) {
            last_edr_connsta_ = sta;
        }
    }

    if (changed && on_playback_update_) {
        Wt2605cPlaybackInfo info;
        info.music_name = last_music_name_;
        info.latest_lrc_line = last_lrc_line_;
        info.cur_time_sec = last_cur_time_sec_;
        info.total_time_sec = last_total_time_sec_;
        on_playback_update_(info);
    }
}
