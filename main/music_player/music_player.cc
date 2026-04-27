#include "music_player.h"
#include <vector>
#include <cstring>
#include <cmath>
#include <atomic>
#include <string_view>
#include "mcp_server.h"
#include "application.h"
#include "board.h"
#include "led/rgb_lighting_led.h"
#include "music_player_ui.h"
#include "display/lcd_display.h"
#include "display/lvgl_display/lvgl_theme.h"
#include "boards/zhengchen-qudou/wt2605c_bluetooth_controller.h"
#include <esp_timer.h>
#include <esp_system.h>

bool MusicPlayer::music_ui_active_ = false;
// 工具：单通道重采样到目标采样率
static std::vector<int16_t> resample(const std::vector<int16_t>& in,
                                      int inRate, int outRate) {
    double ratio = static_cast<double>(inRate) / outRate;
    int outLen = static_cast<int>(std::ceil(in.size() / ratio));
    std::vector<int16_t> out(outLen);

    for (int i = 0; i < outLen; ++i) {
        double srcIdx = i * ratio;
        int   idx0    = static_cast<int>(srcIdx);
        int   idx1    = std::min(idx0 + 1, static_cast<int>(in.size()) - 1);
        double frac   = srcIdx - idx0;
        out[i] = static_cast<int16_t>(std::round(
                    in[idx0] * (1.0 - frac) + in[idx1] * frac));
    }
    return out;
}

// 主接口
void TransferInpuAudioIntoGivenParamAudio(const char* input_data,
                                           int input_len,
                                           int input_sample,
                                           int input_channel,
                                           int out_putchannel,
                                           int out_sample,
                                           std::vector<int16_t>& out_put_samples)
{
    out_put_samples.clear();
    if (!input_data || input_len <= 0) return;

    // 1. 字节流 → 16-bit 采样
    int samples_in = input_len / 2;          // 16-bit 每采样 2 字节
    std::vector<int16_t> pcm_in(samples_in);
    std::memcpy(pcm_in.data(), input_data, input_len);

    // 2. 按输入/输出声道做转换，保留立体声信息
    if (input_channel == 2 && out_putchannel == 2) {
        // 立体声保持：左右声道分别重采样，再交错回去
        int frame_count = samples_in / 2;
        std::vector<int16_t> left(frame_count), right(frame_count);
        for (int i = 0, j = 0; i < frame_count; ++i, j += 2) {
            left[i] = pcm_in[j];
            right[i] = pcm_in[j + 1];
        }
        auto left_resampled = resample(left, input_sample, out_sample);
        auto right_resampled = resample(right, input_sample, out_sample);
        int out_frames = std::min(left_resampled.size(), right_resampled.size());
        out_put_samples.resize(out_frames * 2);
        for (int i = 0, j = 0; i < out_frames; ++i, j += 2) {
            out_put_samples[j] = left_resampled[i];
            out_put_samples[j + 1] = right_resampled[i];
        }
        return;
    }

    // 其余情况统一到单声道后再做目标声道展开
    std::vector<int16_t> mono;
    if (input_channel == 2) {
        int frame_count = samples_in / 2;
        mono.resize(frame_count);
        const int16_t* p = pcm_in.data();
        for (int i = 0; i < frame_count; ++i) {
            mono[i] = static_cast<int16_t>((static_cast<int32_t>(p[i * 2]) + static_cast<int32_t>(p[i * 2 + 1])) / 2);
        }
    } else {
        mono = std::move(pcm_in);
    }

    std::vector<int16_t> resampled = resample(mono, input_sample, out_sample);
    if (out_putchannel == 2) {
        int frames = resampled.size();
        out_put_samples.resize(frames * 2);
        for (int i = 0, j = 0; i < frames; ++i, j += 2) {
            out_put_samples[j] = resampled[i];
            out_put_samples[j + 1] = resampled[i];
        }
        return;
    }
    out_put_samples = std::move(resampled);
}

int DataOutCb(unsigned char*data, int data_size, void *arg){
    auto player = static_cast<MusicPlayer*>(arg);
    return player->DataCallback(data, data_size);
}

void InfoCb(int sample_rate, int channels, int bits, void *arg){
    auto player = static_cast<MusicPlayer*>(arg);
    player->InfoCallback(sample_rate, channels, bits);
}

void PlayStateCb(music_player_state_t state, void *arg){
    auto player = static_cast<MusicPlayer*>(arg);
    player->PlayStateCallback(state);
}

// When a track-switch happens, we mark pending and only rotate RGB mode
// after the player really enters PLAYING state.
static bool g_pending_music_rgb_cycle = false;

static void CycleMusicRgbMode();

// White noise playback: use a monotonically increasing token to cancel old tasks.
static std::atomic<uint32_t> g_white_noise_play_token{0};

static void HideMusicPlayerUI() {
    Application::GetInstance().Schedule([]() {
        auto* display = Board::GetInstance().GetDisplay();
        auto* lcd_display = dynamic_cast<LcdDisplay*>(display);
        if (lcd_display == nullptr) {
            return;
        }
        auto* music_ui = lcd_display->GetMusicPlayerUI();
        if (music_ui != nullptr && music_ui->IsVisible()) {
            music_ui->Hide();
        }
    });
}

static void CancelWhiteNoisePlayback() {
    // Increment token so any running task will notice cancellation.
    g_white_noise_play_token.fetch_add(1);
}

static void ShutdownBluetoothForOnlineMusic() {
    Wt2605cBluetoothController::ShutdownForMusicPlayback();
}

static std::string NormalizeWhiteNoiseType(const std::string& input) {
    // Accept both English keys and Chinese names.
    if (input.find("雨") != std::string::npos || input.find("rain") != std::string::npos) return "rain";
    if (input.find("风") != std::string::npos || input.find("wind") != std::string::npos) return "wind";
    if (input.find("海浪") != std::string::npos || input.find("waves") != std::string::npos || input.find("wave") != std::string::npos || input.find("ocean") != std::string::npos || input.find("sea") != std::string::npos) return "waves";
    if (input.find("火苗") != std::string::npos || input.find("flame") != std::string::npos || input.find("fire") != std::string::npos) return "flame";
    if (input.find("溪流") != std::string::npos || input.find("stream") != std::string::npos || input.find("river") != std::string::npos) return "stream";
    if (input.find("虫鸣") != std::string::npos || input.find("insect") != std::string::npos || input.find("bug") != std::string::npos) return "insect";
    return {};
}

// Embedded OGG (created by ESP-IDF EMBED_FILES).
// Naming follows scripts/gen_lang.py:
//   _binary_<base_name>_ogg_start / _binary_<base_name>_ogg_end
extern const char ogg_rain_start[] asm("_binary_rain_ogg_start");
extern const char ogg_rain_end[] asm("_binary_rain_ogg_end");
extern const char ogg_wind_start[] asm("_binary_wind_ogg_start");
extern const char ogg_wind_end[] asm("_binary_wind_ogg_end");
extern const char ogg_waves_start[] asm("_binary_waves_ogg_start");
extern const char ogg_waves_end[] asm("_binary_waves_ogg_end");
extern const char ogg_flame_start[] asm("_binary_flame_ogg_start");
extern const char ogg_flame_end[] asm("_binary_flame_ogg_end");
extern const char ogg_stream_start[] asm("_binary_stream_ogg_start");
extern const char ogg_stream_end[] asm("_binary_stream_ogg_end");
extern const char ogg_insect_start[] asm("_binary_insect_ogg_start");
extern const char ogg_insect_end[] asm("_binary_insect_ogg_end");

static bool TryGetEmbeddedWhiteNoiseOgg(const std::string& key, const char*& ptr, size_t& size) {
    const char* start = nullptr;
    const char* end = nullptr;
    if (key == "rain") {
        start = ogg_rain_start; end = ogg_rain_end;
    } else if (key == "wind") {
        start = ogg_wind_start; end = ogg_wind_end;
    } else if (key == "waves") {
        start = ogg_waves_start; end = ogg_waves_end;
    } else if (key == "flame") {
        start = ogg_flame_start; end = ogg_flame_end;
    } else if (key == "stream") {
        start = ogg_stream_start; end = ogg_stream_end;
    } else if (key == "insect") {
        start = ogg_insect_start; end = ogg_insect_end;
    } else {
        return false;
    }
    if (start == nullptr || end == nullptr || end < start) {
        return false;
    }
    ptr = start;
    size = static_cast<size_t>(end - start);
    return size > 0;
}

MusicPlayer::MusicPlayer(){
    
}

void MusicPlayer::InfoCallback(int sample_rate, int channels, int bits){
    sample_rate_ = sample_rate;
    channels_ = channels;
    bits_ = bits;
}

void MusicPlayer::PlayStateCallback(music_player_state_t state){
    std::lock_guard<std::mutex> lock(call_back_mutex_);
    current_state_ = state;
    ESP_LOGI("MusicPlayer", "Music player state changed: %d", state);

    auto* led = dynamic_cast<RgbLightingLed*>(Board::GetInstance().GetLed());
    if (led != nullptr) {
        if (current_state_ == MUSIC_PLAYER_STATE_PLAYING) {
            led->SetPower(true);
            // Requirement: only cycle mode while playing.
            if (g_pending_music_rgb_cycle) {
                g_pending_music_rgb_cycle = false;
                CycleMusicRgbMode();
            }
        } else if (current_state_ == MUSIC_PLAYER_STATE_STOPPED) {
            led->SetPower(false);
        }
    }

    if(current_state_ == MUSIC_PLAYER_STATE_FINISHED || current_state_ == MUSIC_PLAYER_STATE_ERROR){
        bool continued = false;
        if(!CurrentPlayingLastMusic() && is_air_music_playing_){
            // 在线音乐且不是最后一首，继续播放下一首，不关闭 UI
            continued = PlayNextAirMusic();
        }

        if (!continued) {
            if (led != nullptr) {
                led->SetPower(false);
            }
            // 所有音乐播放结束或出错，隐藏音乐 UI 并清除标记
            MusicPlayer::SetMusicUIActive(false);
            Application::GetInstance().Schedule([]() {
                auto* display = Board::GetInstance().GetDisplay();
                auto* lcd_display = dynamic_cast<LcdDisplay*>(display);
                if (lcd_display == nullptr) {
                    return;
                }
                auto* music_ui = lcd_display->GetMusicPlayerUI();
                if (music_ui != nullptr && music_ui->IsVisible()) {
                    music_ui->Hide();
                }
            });
        }
    }
}

int MusicPlayer::DataCallback(uint8_t *data, int data_size){
    if(codec_ == nullptr){
        return -1;
    }
    std::vector<int16_t> pcm;
    //convert data to int16_t pcm
    TransferInpuAudioIntoGivenParamAudio(reinterpret_cast<const char*>(data),
                                          data_size,
                                          sample_rate_,
                                          channels_,
                                          codec_->output_channels(),
                                          codec_->output_sample_rate(),
                                          pcm);
    if (!codec_->output_enabled()) {
        codec_->EnableOutput(true);
    }
    codec_->OutputData(pcm);
    // Drive audio-reactive RGB modes using PCM peak level.
    {
        int32_t peak = 0;
        for (const auto& s : pcm) {
            int32_t a = s >= 0 ? s : -s;
            if (a > peak) peak = a;
        }
        uint8_t level = static_cast<uint8_t>((static_cast<uint32_t>(peak) * 255u) / 32768u);
        OnAudioLevel(level);
    }
    audio_service_->UpdateLastOutputTime();
    return data_size;
}

// 帮助函数：根据当前歌曲信息刷新音乐播放 UI
static void UpdateMusicPlayerUI(const MusicInfo& info) {
    ESP_LOGI("MusicPlayer", "UpdateMusicPlayerUI title='%s' artist='%s'",
             info.name.c_str(),
             info.artist.c_str());
    Application::GetInstance().Schedule([info]() {
        auto* display = Board::GetInstance().GetDisplay();
        auto* lcd_display = dynamic_cast<LcdDisplay*>(display);
        if (lcd_display == nullptr) {
            return;
        }
        auto* music_ui = lcd_display->GetMusicPlayerUI();
        if (music_ui == nullptr) {
            return;
        }
        auto* theme = static_cast<LvglTheme*>(lcd_display->GetTheme());
        if (theme != nullptr) {
            music_ui->SetTheme(theme);
        }
        // Ensure online music mode always restores its own status text.
        music_ui->SetStatusText("网易云AI音乐");
        std::string title = info.name;
        std::string artist = !info.artist.empty() ? info.artist : info.album;
        music_ui->SetSongInfo(title, artist);
        music_ui->SetTimes("00:00", "");   // 目前没有总时长信息
        music_ui->SetProgress(0.0f);
        music_ui->Show();
    });
    // 标记音乐 UI 为激活状态
    MusicPlayer::SetMusicUIActive(true);
}

void MusicPlayer::InterruptPlay() {
    if (!initialed) {
        return;
    }
    // Also interrupt any white-noise playback.
    CancelWhiteNoisePlayback();
    if (audio_service_ != nullptr) {
        audio_service_->ResetDecoder();
    }
    StopAirPlay();
    if (auto* led = dynamic_cast<RgbLightingLed*>(Board::GetInstance().GetLed())) {
        led->SetPower(false);
    }
    if (current_state_ == music_player_state_t::MUSIC_PLAYER_STATE_PLAYING) {
        ESP_LOGI("MusicPlayer", "InterruptPlay: stopping current music playback");
        StopPlay();
    }
    // 中断播放时，关闭音乐 UI 标记并隐藏音乐界面
    MusicPlayer::SetMusicUIActive(false);
    HideMusicPlayerUI();
}

void MusicPlayer::OnAudioLevel(uint8_t level_0_255) {
    auto* led = dynamic_cast<RgbLightingLed*>(Board::GetInstance().GetLed());
    if (led == nullptr) return;
    if (!led->GetPower()) return;

    auto mode = led->GetMode();
    // Only a few modes are driven by ctx->level in rgb_lighting.c
    if (mode == RGB_LIGHTING_MODE_VU_METER ||
        mode == RGB_LIGHTING_MODE_BEAT_PULSE ||
        mode == RGB_LIGHTING_MODE_CONFETTI) {
        led->SetLevel(level_0_255);
    }
}


int MusicPlayer::Initialize(AudioCodec* codec, AudioService* audio_service, std::string sd_card_music_path) {
    if(initialed){
        return 0;
    }
    initialed = true;
    if(codec_ == nullptr){
        codec_ = codec;
        audio_service_ = audio_service;
        mp3_player_init(DataOutCb, InfoCb, PlayStateCb, this);
        mp3_online_player_.Mp3OnlinePlayerInit(DataOutCb, InfoCb, PlayStateCb, this);
    }
    if(!sd_card_music_path.empty())
    {
        music_list_manager_.InitLocalMusicListAuto(sd_card_music_path);
    }
    //add mcp tools
    McpServer::GetInstance().AddTool("self.music_player.play_online_music", 
       "[STRICT] 这是一个播放控制指令。当对话上下文中已列出带编号(0, 1, 2...)的歌曲清单，且用户给出以下反馈时必须立即调用：\n"
        "1. 纯数字(如: '0'、'1')\n"
        "2. 序数词(如: '第一首'、'最后一张')\n"
        "3. 播放意图+编号(如: '播放第2个'、'听序号0')\n"
        "【重要转换规则】：无论用户说'第一首'还是'1'，你必须将其转换为对应的 0-based 索引。例如：用户说'第一首'，传入 index=0；用户说'0'，传入 index=0。\n"
        "【禁令牌】：若指令包含'本地'字样则不触发。",
        PropertyList({Property("index", kPropertyTypeInteger)}), 
        [this](const PropertyList& properties) -> ReturnValue {
            std::string param = "index";
            ESP_LOGI("MusicPlayer", "Received play_online_music tool call");
            try{
                // Switching from white-noise to online music must stop current noise.
                CancelWhiteNoisePlayback();
                if (audio_service_ != nullptr) {
                    audio_service_->ResetDecoder();
                }
                if (auto* led = dynamic_cast<RgbLightingLed*>(Board::GetInstance().GetLed())) {
                    led->SetPower(false);
                }
                int play_index = properties[param].value<int>();
                if(music_list_manager_.PlayCachedAirMusicByIndex(play_index)){
                    if(PlayCurrentAirMusic()){
                        Application::GetInstance().Close();
                        return R"({"operator":"success","message":"Music playing from cached list"})";;
                    }
                }
                if(PlayAirMusicByIndex(play_index)){
                    Application::GetInstance().Close();
                    return R"({"operator":"success","message":"Music playing"})";;
                }
                if(!music_list_manager_.IsAirMusicListEmpty() && PlayAirMusicByIndex(0)){
                    Application::GetInstance().Close();
                    return R"({"operator":"success","message":"Music playing, but play_index out of range, play the first music"})";
                }
                return R"({"operator":"fail","message":"No music found at given index"})";
            }
            catch(...){
                return R"({"operator":"fail","message":"Invalid play_index"})";
            }
        });
#if 0
        McpServer::GetInstance().AddTool("self.music_player.play_local_music", 
            "Play music from given music name "
            "当用户想要播放本地sd卡中音乐时，可以调用此工具，并传入音乐的名字{name}。", 
            PropertyList({Property("name", kPropertyTypeString)}), 
            [this](const PropertyList& properties) -> ReturnValue {
                std::string param = "name";
                std::string mp3_path = properties[param].value<std::string>();
                if(!mp3_path.empty()){
                    Application::GetInstance().Close();
                    this->Play(mp3_path.c_str());
                    return R"({"operator":"success","message":"Music playing"})";;
                }
                //to do fallback play
                return R"({"operator":"fail","message":"mp3_uri is empty"})";
            });
#endif
    McpServer::GetInstance().AddTool("self.music_player.stop_music",
        "Stop playing music "
        "当用户想要停止播放音乐时，可以调用此工具。", 
        PropertyList(), 
        [this](const PropertyList& properties) -> ReturnValue {
            ESP_LOGI("MusicPlayer", "Received stop_music tool call");
            CancelWhiteNoisePlayback();
            if (audio_service_ != nullptr) {
                audio_service_->ResetDecoder();
            }
            this->StopAirPlay();
            MusicPlayer::SetMusicUIActive(false);
            if (auto* led = dynamic_cast<RgbLightingLed*>(Board::GetInstance().GetLed())) {
                led->SetPower(false);
            }
            HideMusicPlayerUI();
            return R"({"operator":"success","message":"Music stopped"})";
        });

    McpServer::GetInstance().AddTool("self.music_player.play_white_noise",
        "播放白噪音（雨声/风声/海浪声/火苗声/溪流声/虫鸣声）。\n"
        "当用户要求播放类似“雨声/风声/海浪声/火苗声/溪流声/虫鸣声”的白噪音时调用。\n"
        "duration_minutes 用于控制播放时长，默认 10 分钟。",
        PropertyList({
            Property("type", kPropertyTypeString, std::string("rain")),
            Property("duration_minutes", kPropertyTypeInteger, 10, 1, 120),
        }),
        [this](const PropertyList& properties) -> ReturnValue {
            try {
                if (audio_service_ == nullptr) {
                    return R"({"operator":"fail","message":"Audio service not initialized"})";
                }

                const auto input_type = properties["type"].value<std::string>();
                const auto duration_minutes = properties["duration_minutes"].value<int>();

                const auto key = NormalizeWhiteNoiseType(input_type);
                if (key.empty()) {
                    return R"({"operator":"fail","message":"Invalid white noise type"})";
                }

                const char* asset_ptr = nullptr;
                size_t asset_size = 0;
                if (!TryGetEmbeddedWhiteNoiseOgg(key, asset_ptr, asset_size) || asset_ptr == nullptr || asset_size == 0) {
                    return R"({"operator":"fail","message":"White noise ogg not embedded into firmware"})";
                }

                // Stop any current music playback and cancel previous noise.
                this->InterruptPlay();

                // Token is already bumped in InterruptPlay().
                const uint32_t token = g_white_noise_play_token.load();

                // Play success: show player UI and switch to idle (like online music).
                MusicInfo info;
                if (key == "rain") info.name = "雨声";
                else if (key == "wind") info.name = "风声";
                else if (key == "waves") info.name = "海浪声";
                else if (key == "flame") info.name = "火苗声";
                else if (key == "stream") info.name = "溪流声";
                else if (key == "insect") info.name = "虫鸣声";
                else info.name = "白噪音";
                UpdateMusicPlayerUI(info);
                Application::GetInstance().Schedule([]() {
                    auto* display = Board::GetInstance().GetDisplay();
                    auto* lcd_display = dynamic_cast<LcdDisplay*>(display);
                    if (lcd_display == nullptr) {
                        return;
                    }
                    auto* music_ui = lcd_display->GetMusicPlayerUI();
                    if (music_ui != nullptr) {
                        music_ui->SetStatusText("白噪音模式");
                    }
                });

                if (auto* led = dynamic_cast<RgbLightingLed*>(Board::GetInstance().GetLed())) {
                    led->SetPower(true);
                    CycleMusicRgbMode();
                }

                Application::GetInstance().Close();

                struct WhiteNoiseTaskParams {
                    MusicPlayer* player = nullptr;
                    const char* data = nullptr;
                    size_t size = 0;
                    uint32_t token = 0;
                    int duration_minutes = 10;
                };

                auto* params = new WhiteNoiseTaskParams();
                params->player = this;
                params->data = asset_ptr;
                params->size = asset_size;
                params->token = token;
                params->duration_minutes = duration_minutes;

                xTaskCreate(
                    [](void* arg) {
                        auto* p = static_cast<WhiteNoiseTaskParams*>(arg);
                        if (p == nullptr || p->player == nullptr || p->player->audio_service_ == nullptr) {
                            delete p;
                            vTaskDelete(nullptr);
                            return;
                        }

                        const int64_t end_us = esp_timer_get_time() +
                            static_cast<int64_t>(p->duration_minutes) * 60 * 1000000;

                        // Clear any previous queued opus packets before starting.
                        p->player->audio_service_->ResetDecoder();

                        while (p->token == g_white_noise_play_token.load()) {
                            const int64_t now_us = esp_timer_get_time();
                            if (now_us >= end_us) {
                                break;
                            }

                            const int64_t remaining_us = end_us - now_us;
                            int timeout_ms = static_cast<int>(remaining_us / 1000);
                            if (timeout_ms < 1) timeout_ms = 1;

                            p->player->audio_service_->PlaySound(
                                std::string_view(p->data, p->size));
                            // Wait until playback queue drains or duration expires.
                            (void)p->player->audio_service_->WaitForPlayCompletion(timeout_ms);

                            // If duration is over, we stop immediately.
                            if (esp_timer_get_time() >= end_us) {
                                break;
                            }
                        }

                        // Only stop if this task is still the latest one.
                        if (p->token == g_white_noise_play_token.load()) {
                            p->player->audio_service_->ResetDecoder();
                            MusicPlayer::SetMusicUIActive(false);
                            if (auto* led = dynamic_cast<RgbLightingLed*>(Board::GetInstance().GetLed())) {
                                led->SetPower(false);
                            }
                            HideMusicPlayerUI();
                            Application::GetInstance().Close();
                        }
                        delete p;
                        vTaskDelete(nullptr);
                    },
                    "white_noise",
                    4096,
                    params,
                    4,
                    nullptr
                );

                return R"({"operator":"success","message":"White noise playing"})";
            } catch (...) {
                return R"({"operator":"fail","message":"Failed to start white noise"})";
            }
        });

    McpServer::GetInstance().AddTool("self.music_player.stop_white_noise",
        "Stop playing white noise.",
        PropertyList(),
        [this](const PropertyList& properties) -> ReturnValue {
            CancelWhiteNoisePlayback();
            if (audio_service_ != nullptr) {
                audio_service_->ResetDecoder();
            }
            MusicPlayer::SetMusicUIActive(false);
            if (auto* led = dynamic_cast<RgbLightingLed*>(Board::GetInstance().GetLed())) {
                led->SetPower(false);
            }
            HideMusicPlayerUI();
            Application::GetInstance().Close();
            return R"({"operator":"success","message":"White noise stopped"})";
        });

    McpServer::GetInstance().AddTool("self.music_player.next_music", 
        "Play next music "
        "当用户想听下一首音乐时，可以调用此工具",
        PropertyList(), 
        [this](const PropertyList& properties) -> ReturnValue {
            ESP_LOGI("MusicPlayer", "Received next_music tool call");
            if (Wt2605cBluetoothController::IsBluetoothSessionActive()) {
                return R"({"operator":"fail","message":"Bluetooth music mode is active, use self.bluetooth_audio.next_track"})";
            }
            // Switching from white-noise to next music must stop current noise.
            CancelWhiteNoisePlayback();
            if (audio_service_ != nullptr) {
                audio_service_->ResetDecoder();
            }
            if (auto* led = dynamic_cast<RgbLightingLed*>(Board::GetInstance().GetLed())) {
                led->SetPower(false);
            }
            if(this->PlayNextAirMusic()){
                Application::GetInstance().Close();
                return R"({"operator":"success","message":"Playing next music"})";
            }
            return R"({"operator":"failed","message":"Playing next music"})";
        });
    McpServer::GetInstance().AddTool("self.music_player.previous_music", 
        "Play previous music "
        "当用户想听上一首音乐时，可以调用此工具", 
        PropertyList(), 
        [this](const PropertyList& properties) -> ReturnValue {
            ESP_LOGI("MusicPlayer", "Received previous_music tool call");
            if (Wt2605cBluetoothController::IsBluetoothSessionActive()) {
                return R"({"operator":"fail","message":"Bluetooth music mode is active, use self.bluetooth_audio.prev_track"})";
            }
            // Switching from white-noise to previous music must stop current noise.
            CancelWhiteNoisePlayback();
            if (audio_service_ != nullptr) {
                audio_service_->ResetDecoder();
            }
            if (auto* led = dynamic_cast<RgbLightingLed*>(Board::GetInstance().GetLed())) {
                led->SetPower(false);
            }
            if(this->PlayPreviousAirMusic()){
                Application::GetInstance().Close();
                return R"({"operator":"success","message":"Playing previous music"})";
            }
            return R"({"operator":"fail","message":"Playing previous music"})";
        });
    return 0;
}

static void CycleMusicRgbMode() {
    auto* led = dynamic_cast<RgbLightingLed*>(Board::GetInstance().GetLed());
    if (!led) return;

    static const rgb_lighting_mode_t modes[] = {
        RGB_LIGHTING_MODE_COMET_COLUMNS,
        RGB_LIGHTING_MODE_PUSH_STRIPES_UP,
        RGB_LIGHTING_MODE_RAINBOW_FLOW,
        RGB_LIGHTING_MODE_THEATER_CHASE,
        RGB_LIGHTING_MODE_BREATHE,
        RGB_LIGHTING_MODE_SPARKLE,
        RGB_LIGHTING_MODE_BOUNCE,
        RGB_LIGHTING_MODE_FIRE,
        RGB_LIGHTING_MODE_COMET_RAINBOW,
        RGB_LIGHTING_MODE_VU_METER,
        RGB_LIGHTING_MODE_LARSON,
        RGB_LIGHTING_MODE_CONFETTI,
        RGB_LIGHTING_MODE_BEAT_PULSE,
    };
    const size_t count = sizeof(modes) / sizeof(modes[0]);
    led->SetPower(true);
    // Randomize RGB mode per playback start.
    const size_t idx = static_cast<size_t>(esp_random()) % count;
    led->SetMode(modes[idx]);
}

bool MusicPlayer::PlayAirMusicByIndex(int index){
    MusicInfo music = music_list_manager_.GetAirMusicByIndex(index);
    if(!music.uri.empty()){
        ShutdownBluetoothForOnlineMusic();
        g_pending_music_rgb_cycle = true;
        Play(music.uri.c_str());
        if (is_air_music_playing_) {
            UpdateMusicPlayerUI(music);
        }
        return true;
    }
    return false;
}

bool MusicPlayer::PlayCurrentAirMusic(){
    MusicInfo music = music_list_manager_.GetCurrentAirMusic();
    if(!music.uri.empty()){
        ShutdownBluetoothForOnlineMusic();
        g_pending_music_rgb_cycle = true;
        Play(music.uri.c_str());
        if (is_air_music_playing_) {
            UpdateMusicPlayerUI(music);
        }
        return true;
    }
    return false;
}

bool MusicPlayer::PlayNextAirMusic(){
    MusicInfo music = music_list_manager_.GetNextAirMusic();
    if(!music.uri.empty()){
        ShutdownBluetoothForOnlineMusic();
        g_pending_music_rgb_cycle = true;
        Play(music.uri.c_str());
        if (is_air_music_playing_) {
            UpdateMusicPlayerUI(music);
        }
        return true;
    }
    return false;
}

bool MusicPlayer::PlayPreviousAirMusic(){
    MusicInfo music = music_list_manager_.GetPreviousAirMusic();
    if(!music.uri.empty()){
        ShutdownBluetoothForOnlineMusic();
        g_pending_music_rgb_cycle = true;
        Play(music.uri.c_str());
        if (is_air_music_playing_) {
            UpdateMusicPlayerUI(music);
        }
        return true;
    }
    return false;
}

void MusicPlayer::Play(const char* mp3_path){
    if(!initialed){
        return;
    }
    ESP_LOGI("MusicPlayer", "Playing music: %s", mp3_path);
    //这里判断MP3_path 是不是以http开头或者https开头，如果是则认为是在线音乐，否则认为是本地音乐
    is_air_music_playing_ = (strncmp(mp3_path, "http://", 7) == 0 || strncmp(mp3_path, "https://", 8) == 0);
    if(codec_ == nullptr){
        return;
    }
    if (is_air_music_playing_) {
        // mp3_online_player_.StartStreaming(mp3_path);
        struct Params{
            Mp3OnlinePlayer* ptr;
            std::string url;
        };
        Params* input = new Params;
        input->ptr = &mp3_online_player_;
        input->url = std::string(mp3_path);
        xTaskCreate(
        [](void* arg){
            Params* p = (Params*)arg;
            Mp3OnlinePlayer* palyer = p->ptr;
            palyer->StartStreaming(p->url);
            delete p;
            vTaskDelete(NULL);
        }, "tmp_play", 2 * 1024, input, 8,  NULL); 
    } else {
        mp3_player_play(mp3_path, false, this);
    }
}

void MusicPlayer::UpdateAirMusicListAndPlay(const std::vector<MusicInfo>& music_list, bool play_now){
    if(play_now){
        music_list_manager_.ClearCacheAirMusicList();
        music_list_manager_.SetAirMusicList(music_list);
        bool res = PlayCurrentAirMusic();
        if(res){
            Application::GetInstance().Close();
        }
    }
    music_list_manager_.CacheAirMusicList(music_list);
}