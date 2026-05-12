#include "application.h"
#include "board.h"
#include "display.h"
#include "system_info.h"
#include "audio_codec.h"
#include "mqtt_protocol.h"
#include "websocket_protocol.h"
#if CONFIG_CONNECTION_TYPE_NERTC
#include "nertc_protocol.h"
#endif
#include "assets/lang_config.h"
#include "mcp_server.h"
#include "assets.h"
#include "settings.h"
#include "music_rgb_lighting_prefs.h"
#include "led/rgb_lighting_led.h"
#include "boards/zhengchen-qudou/wt2605c_bluetooth_controller.h"
#ifdef HAVE_LVGL
#include "display/lcd_display.h"
#include <lvgl.h>
#if defined(CONFIG_USE_MUSIC_PLAYER)
#include "display/music_player_ui.h"
#endif
#if defined(CONFIG_ENABLE_SCHEDULE_REMINDER) && CONFIG_ENABLE_SCHEDULE_REMINDER
#include "display/clock_desktop_ui.h"
#endif
#endif

#if defined(CONFIG_ENABLE_SCHEDULE_REMINDER) && CONFIG_ENABLE_SCHEDULE_REMINDER
#include "features/schedule_reminder/schedule_reminder.h"
#if defined(CONFIG_ENABLE_SCHEDULE_MCP_TOOLS) && CONFIG_ENABLE_SCHEDULE_MCP_TOOLS
#include "features/schedule_reminder/schedule_manager.h"
#endif
#endif

#include <cstring>
#include <cinttypes>
#include <esp_log.h>
#include <cJSON.h>
#include <driver/gpio.h>
#include <arpa/inet.h>
#include <font_awesome.h>
#include <esp_random.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#define TAG "Application"

#define NERTC_AI_START_TOPIC "(wakeup_command#系统指令：用户刚刚喊了你的名字把你唤醒了) 请用一句非常简短、元气满满、开心激动的语气回应用户。 要求：表现出因为被呼唤而感到高兴；可以适当加入可爱的语气词；字数控制在 15 个字以内；不要输出任何解释性文字，直接输出你要说的那句话。"

static const char* const STATE_STRINGS[] = {
    "unknown",
    "starting",
    "configuring",
    "idle",
    "connecting",
    "listening",
    "speaking",
    "upgrading",
    "activating",
    "audio_testing",
    "fatal_error",
    "invalid_state"
};

Application::Application() {
    event_group_ = xEventGroupCreate();

#if CONFIG_USE_DEVICE_AEC && CONFIG_USE_SERVER_AEC
#error "CONFIG_USE_DEVICE_AEC and CONFIG_USE_SERVER_AEC cannot be enabled at the same time"
#elif CONFIG_USE_DEVICE_AEC
    aec_mode_ = kAecOnDeviceSide;
#elif CONFIG_USE_SERVER_AEC
    aec_mode_ = kAecOnServerSide;
#elif CONFIG_USE_NERTC_SERVER_AEC
    aec_mode_ = kAecOnNertc;
#else
    aec_mode_ = kAecOff;
#endif

    Settings settings("aec", false);
    int32_t saved_mode = settings.GetInt("mode", -1);
    if (saved_mode >= 0 && saved_mode <= kAecOnServerSide) {
        aec_mode_ = static_cast<AecMode>(saved_mode);
    }

    esp_timer_create_args_t clock_timer_args = {
        .callback = [](void* arg) {
            Application* app = (Application*)arg;
            xEventGroupSetBits(app->event_group_, MAIN_EVENT_CLOCK_TICK);
        },
        .arg = this,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "clock_timer",
        .skip_unhandled_events = true
    };
    esp_timer_create(&clock_timer_args, &clock_timer_handle_);
}

Application::~Application() {
    if (clock_timer_handle_ != nullptr) {
        esp_timer_stop(clock_timer_handle_);
        esp_timer_delete(clock_timer_handle_);
    }
    vEventGroupDelete(event_group_);
}

void Application::CheckAssetsVersion() {
    auto& board = Board::GetInstance();
    auto display = board.GetDisplay();
    auto& assets = Assets::GetInstance();

    if (!assets.partition_valid()) {
        ESP_LOGW(TAG, "Assets partition is disabled for board %s", BOARD_NAME);
        return;
    }
    
    Settings settings("assets", true);
    // Check if there is a new assets need to be downloaded
    std::string download_url = settings.GetString("download_url");

    if (!download_url.empty()) {
        settings.EraseKey("download_url");

        char message[256];
        snprintf(message, sizeof(message), Lang::Strings::FOUND_NEW_ASSETS, download_url.c_str());
        Alert(Lang::Strings::LOADING_ASSETS, message, "cloud_arrow_down", Lang::Sounds::OGG_UPGRADE);
        
        // Wait for the audio service to be idle for 3 seconds
        vTaskDelay(pdMS_TO_TICKS(3000));
        SetDeviceState(kDeviceStateUpgrading);
        board.SetPowerSaveMode(false);
        display->SetChatMessage("system", Lang::Strings::PLEASE_WAIT);

        bool success = assets.Download(download_url, [display](int progress, size_t speed) -> void {
            std::thread([display, progress, speed]() {
                char buffer[32];
                snprintf(buffer, sizeof(buffer), "%d%% %uKB/s", progress, speed / 1024);
                display->SetChatMessage("system", buffer);
            }).detach();
        });

        board.SetPowerSaveMode(true);
        vTaskDelay(pdMS_TO_TICKS(1000));

        if (!success) {
            Alert(Lang::Strings::ERROR, Lang::Strings::DOWNLOAD_ASSETS_FAILED, "circle_xmark", Lang::Sounds::OGG_EXCLAMATION);
            vTaskDelay(pdMS_TO_TICKS(2000));
            return;
        }
    }

   
    display->SetChatMessage("system", "");
    display->SetEmotion("microchip_ai");
}

void Application::CheckNewVersion(Ota& ota) {
    const int MAX_RETRY = 10;
    int retry_count = 0;
    int retry_delay = 10; // 初始重试延迟为10秒

    auto& board = Board::GetInstance();
    while (true) {
        SetDeviceState(kDeviceStateActivating);
        auto display = board.GetDisplay();
        display->SetStatus(Lang::Strings::CHECKING_NEW_VERSION);

        esp_err_t err = ota.CheckVersion();
        if (err != ESP_OK) {
            retry_count++;
            if (retry_count >= MAX_RETRY) {
                ESP_LOGE(TAG, "Too many retries, exit version check");
                return;
            }

            char error_message[128];
            snprintf(error_message, sizeof(error_message), "code=%d, url=%s", err, ota.GetCheckVersionUrl().c_str());
            char buffer[256];
            snprintf(buffer, sizeof(buffer), Lang::Strings::CHECK_NEW_VERSION_FAILED, retry_delay, error_message);
            Alert(Lang::Strings::ERROR, buffer, "cloud_slash", Lang::Sounds::OGG_EXCLAMATION);

            ESP_LOGW(TAG, "Check new version failed, retry in %d seconds (%d/%d)", retry_delay, retry_count, MAX_RETRY);
            for (int i = 0; i < retry_delay; i++) {
                vTaskDelay(pdMS_TO_TICKS(1000));
                if (device_state_ == kDeviceStateIdle) {
                    break;
                }
            }
            retry_delay *= 2; // 每次重试后延迟时间翻倍
            continue;
        }
        retry_count = 0;
        retry_delay = 10; // 重置重试延迟时间

        activation_needs_binding_qr_ = ota.HasActivationCode();
        if (activation_needs_binding_qr_) {
            activation_display_message_ = ota.GetActivationMessage();
        } else {
            activation_display_message_.clear();
        }
#ifdef HAVE_LVGL
        Schedule([]() {
            auto* lcd = dynamic_cast<LcdDisplay*>(Board::GetInstance().GetDisplay());
            if (lcd == nullptr) {
                return;
            }
            if (Application::GetInstance().ActivationNeedsBindingQr()) {
                lcd->SetUiSurface(LcdDisplay::UiSurface::AiSession);
                lcd->RefreshEmotionForCurrentDeviceState();
            } else if (Application::GetInstance().GetDeviceState() == kDeviceStateActivating) {
                lcd->SetUiSurface(LcdDisplay::UiSurface::Home);
            }
        });
#endif

        if (ota.HasNewVersion()) {
            if (UpgradeFirmware(ota)) {
                return; // This line will never be reached after reboot
            }
            // If upgrade failed, continue to normal operation (don't break, just fall through)
        }

        // No new version, mark the current version as valid
        ota.MarkCurrentVersionValid();
        if (!ota.HasActivationCode() && !ota.HasActivationChallenge()) {
            activation_needs_binding_qr_ = false;
            activation_display_message_.clear();
            xEventGroupSetBits(event_group_, MAIN_EVENT_CHECK_NEW_VERSION_DONE);
            // Exit the loop if done checking new version
            break;
        }

        display->SetStatus(Lang::Strings::ACTIVATION);
        // Activation code is shown to the user and waiting for the user to input
        if (ota.HasActivationCode()) {
            ShowActivationCode(ota.GetActivationCode(), ota.GetActivationMessage());
        }

        // This will block the loop until the activation is done or timeout
        for (int i = 0; i < 10; ++i) {
            ESP_LOGI(TAG, "Activating... %d/%d", i + 1, 10);
            esp_err_t err = ota.Activate();
            if (err == ESP_OK) {
                activation_needs_binding_qr_ = false;
                activation_display_message_.clear();
                xEventGroupSetBits(event_group_, MAIN_EVENT_CHECK_NEW_VERSION_DONE);
                break;
            } else if (err == ESP_ERR_TIMEOUT) {
                vTaskDelay(pdMS_TO_TICKS(3000));
            } else {
                vTaskDelay(pdMS_TO_TICKS(10000));
            }
            if (device_state_ == kDeviceStateIdle) {
                break;
            }
        }
    }
}

void Application::ShowActivationCode(const std::string& code, const std::string& message) {
    activation_display_message_ = message;

    struct digit_sound {
        char digit;
        const std::string_view& sound;
    };
    static const std::array<digit_sound, 10> digit_sounds{{
        digit_sound{'0', Lang::Sounds::OGG_0},
        digit_sound{'1', Lang::Sounds::OGG_1}, 
        digit_sound{'2', Lang::Sounds::OGG_2},
        digit_sound{'3', Lang::Sounds::OGG_3},
        digit_sound{'4', Lang::Sounds::OGG_4},
        digit_sound{'5', Lang::Sounds::OGG_5},
        digit_sound{'6', Lang::Sounds::OGG_6},
        digit_sound{'7', Lang::Sounds::OGG_7},
        digit_sound{'8', Lang::Sounds::OGG_8},
        digit_sound{'9', Lang::Sounds::OGG_9}
    }};

    // This sentence uses 9KB of SRAM, so we need to wait for it to finish
#ifdef HAVE_LVGL
    Alert(Lang::Strings::ACTIVATION, "", "link", Lang::Sounds::OGG_ACTIVATION);
#else
    Alert(Lang::Strings::ACTIVATION, message.c_str(), "link", Lang::Sounds::OGG_ACTIVATION);
#endif

    for (const auto& digit : code) {
        auto it = std::find_if(digit_sounds.begin(), digit_sounds.end(),
            [digit](const digit_sound& ds) { return ds.digit == digit; });
        if (it != digit_sounds.end()) {
            audio_service_.PlaySound(it->sound);
        }
    }
}

void Application::Alert(const char* status, const char* message, const char* emotion, const std::string_view& sound) {
    ESP_LOGW(TAG, "Alert [%s] %s: %s", emotion, status, message);
    auto display = Board::GetInstance().GetDisplay();
    display->SetStatus(status);
    display->SetEmotion("error");
    display->SetChatMessage("system", message);
    if (!sound.empty()) {
        audio_service_.PlaySound(sound);
    }
}

void Application::DismissAlert() {
    if (device_state_ == kDeviceStateIdle) {
        auto display = Board::GetInstance().GetDisplay();
        display->SetStatus(Lang::Strings::STANDBY);
        display->SetEmotion("neutral");
        display->SetChatMessage("system", "");
    }
}

void Application::EnterAiSession() {
#ifdef CONFIG_USE_MUSIC_PLAYER
    /* 含白噪音：IsMusicUIActive 常为 false，需单独判断 IsWhiteNoiseActive */
    if (MusicPlayer::IsMusicUIActive() || MusicPlayer::IsWhiteNoiseActive()) {
        MusicPlayer::GetInstance().InterruptPlay();
    }
#endif
    if (!protocol_) {
        ESP_LOGE(TAG, "Protocol not initialized");
        return;
    }
    if (device_state_ != kDeviceStateIdle) {
        return;
    }
    Schedule([this]() {
        Wt2605cBluetoothController::PauseForAiWakeup();
        if (!protocol_->IsAudioChannelOpened()) {
            SetDeviceState(kDeviceStateConnecting);
            if (!protocol_->OpenAudioChannel()) {
                auto display = Board::GetInstance().GetDisplay();
                if (display != nullptr) {
                    display->SetEmotion("error");
                }
                return;
            }
            ai_sleep_ = false;
        }

        SetListeningMode(aec_mode_ == kAecOff ? kListeningModeAutoStop : kListeningModeRealtime);
    });
}

void Application::ToggleChatState() {
#ifdef CONFIG_USE_MUSIC_PLAYER
    // Avoid turning off user-controlled RGB when no music/white-noise session is active.
    if (MusicPlayer::IsMusicUIActive() || MusicPlayer::IsWhiteNoiseActive()) {
        MusicPlayer::GetInstance().InterruptPlay();
    }
#endif
    if (device_state_ == kDeviceStateActivating) {
        SetDeviceState(kDeviceStateIdle);
        return;
    } else if (device_state_ == kDeviceStateWifiConfiguring) {
        audio_service_.EnableAudioTesting(true);
        SetDeviceState(kDeviceStateAudioTesting);
        return;
    } else if (device_state_ == kDeviceStateAudioTesting) {
        audio_service_.EnableAudioTesting(false);
        SetDeviceState(kDeviceStateWifiConfiguring);
        return;
    }

    if (!protocol_) {
        ESP_LOGE(TAG, "Protocol not initialized");
        return;
    }

    if (device_state_ == kDeviceStateIdle) {
        EnterAiSession();
    } else if (device_state_ == kDeviceStateSpeaking) {
        Schedule([this]() {
            AbortSpeaking(kAbortReasonNone);
        });
    } else if (device_state_ == kDeviceStateListening) {
        Schedule([this]() {
            protocol_->CloseAudioChannel();
        });
    }
}

void Application::StartListening() {
    if (device_state_ == kDeviceStateActivating) {
        SetDeviceState(kDeviceStateIdle);
        return;
    } else if (device_state_ == kDeviceStateWifiConfiguring) {
        audio_service_.EnableAudioTesting(true);
        SetDeviceState(kDeviceStateAudioTesting);
        return;
    }

    if (!protocol_) {
        ESP_LOGE(TAG, "Protocol not initialized");
        return;
    }
    
    if (device_state_ == kDeviceStateIdle) {
        Schedule([this]() {
            if (!protocol_->IsAudioChannelOpened()) {
                SetDeviceState(kDeviceStateConnecting);
                if (!protocol_->OpenAudioChannel()) {
                    // 连接失败，设置表情为error
                    auto display = Board::GetInstance().GetDisplay();
                    if (display != nullptr) {
                        display->SetEmotion("error");
                    }
                    return;
                }
                ai_sleep_ = false;
            }

            SetListeningMode(kListeningModeManualStop);
        });
    } else if (device_state_ == kDeviceStateSpeaking) {
        Schedule([this]() {
            AbortSpeaking(kAbortReasonNone);
            SetListeningMode(kListeningModeManualStop);
        });
    }
}

void Application::StopListening() {
    if (device_state_ == kDeviceStateAudioTesting) {
        audio_service_.EnableAudioTesting(false);
        SetDeviceState(kDeviceStateWifiConfiguring);
        return;
    }

    const std::array<int, 3> valid_states = {
        kDeviceStateListening,
        kDeviceStateSpeaking,
        kDeviceStateIdle,
    };
    // If not valid, do nothing
    if (std::find(valid_states.begin(), valid_states.end(), device_state_) == valid_states.end()) {
        return;
    }

    Schedule([this]() {
        if (device_state_ == kDeviceStateListening) {
            protocol_->SendStopListening();
            SetDeviceState(kDeviceStateIdle);
        }
    });
}

void Application::Start() {
    auto& board = Board::GetInstance();
    auto display = board.GetDisplay();

    auto& assets = Assets::GetInstance();
    if (assets.partition_valid() && assets.checksum_valid()) {
        assets.Apply();
        SystemInfo::PrintHeapStats("after_assets_apply");
    }

    SetDeviceState(kDeviceStateStarting);

    // Boot effect: pick a random RGB mode during initialization.
    if (auto* rgb_led = dynamic_cast<RgbLightingLed*>(board.GetLed())) {
        static const rgb_lighting_mode_t kBootModes[] = {
            RGB_LIGHTING_MODE_RAINBOW_FLOW,
            RGB_LIGHTING_MODE_BREATHE,
            RGB_LIGHTING_MODE_THEATER_CHASE,
            RGB_LIGHTING_MODE_COMET_RAINBOW,
            RGB_LIGHTING_MODE_LARSON,
            RGB_LIGHTING_MODE_CONFETTI
        };
        const uint32_t idx = esp_random() % (sizeof(kBootModes) / sizeof(kBootModes[0]));
        rgb_led->SetMode(kBootModes[idx]);
        rgb_led->SetPower(true);
        boot_rgb_active_ = true;
    }

    // 音乐 RGB 偏好存 NVS；必须在 LVGL 任务跑之前于主线程预加载，否则灯光页「切音乐模式」会在 lvgl 栈上 nvs_get 触发
    // esp_task_stack_is_sane_cache_disabled() 断言（见 MusicRgbLightingPrefs::SetRandomPerTrackEnabled / LoadUnlocked）。
    MusicRgbLightingPrefs::EnsureLoaded();

    ESP_LOGI(TAG, "%s", SystemInfo::GetUserAgent().c_str());

    /* Setup the audio service */
    auto codec = board.GetAudioCodec();
    audio_service_.Initialize(codec);
    audio_service_.Start();
    SystemInfo::PrintHeapStats("after_audio_start");

    AudioServiceCallbacks callbacks;
    callbacks.on_send_queue_available = [this]() {
        xEventGroupSetBits(event_group_, MAIN_EVENT_SEND_AUDIO);
    };
    callbacks.on_wake_word_detected = [this](const std::string& wake_word) {
        xEventGroupSetBits(event_group_, MAIN_EVENT_WAKE_WORD_DETECTED);
    };
    callbacks.on_vad_change = [this](bool speaking) {
        xEventGroupSetBits(event_group_, MAIN_EVENT_VAD_CHANGE);
    };
#ifdef CONFIG_USE_MUSIC_PLAYER
    callbacks.on_playback_level = [](uint8_t level_0_255) {
        MusicPlayer::GetInstance().OnAudioLevel(level_0_255);
    };
#endif
    audio_service_.SetCallbacks(callbacks);

    // Start the main event loop task with priority 3
    xTaskCreate([](void* arg) {
        ((Application*)arg)->MainEventLoop();
        vTaskDelete(NULL);
    }, "main_event_loop", 2048 * 4, this, 3, &main_event_loop_task_handle_);

    /* Start the clock timer to update the status bar */
    esp_timer_start_periodic(clock_timer_handle_, 1000000);

    /* Wait for the network to be ready */
    board.StartNetwork();

    // Update the status bar immediately to show the network state
    display->UpdateStatusBar(true);

    // Check for new assets version
    CheckAssetsVersion();

    // read nertc config file
    ReadNertcConfig();

    // Check for new firmware version or get the MQTT broker address
    Ota ota;
    CheckNewVersion(ota);
    int interrupteMode = ota.GetOtaAgentInterruptMode();
    agent_interrupt_mode_ = interrupteMode;
    aec_mode_ = interrupteMode == 0 ? kAecOff : aec_mode_;
    // Save AEC mode to Settings so GetAppliedOutputVolume() can read it correctly
    Settings aec_settings("aec", true);
    aec_settings.SetInt("mode", static_cast<int32_t>(aec_mode_));
    if (codec) {
        Settings audio_settings("audio", false);
        int saved_volume = audio_settings.GetInt("output_volume", codec->output_volume());
        if (saved_volume <= 0) {
            saved_volume = 10;
        }
        codec->SetOutputVolume(saved_volume);
    }
#ifdef CONFIG_USE_MUSIC_PLAYER
    if (ota.GetSupportAirMusicPlayer() && (Board::GetInstance().GetBoardType() != "ml307" || ota.GetSupportAirMusicIn4G())){
        MusicPlayer::GetInstance().Initialize(codec, &audio_service_);
        SystemInfo::PrintHeapStats("after_music_player_init");
    }
#endif
    // Initialize the protocol
    display->SetStatus(Lang::Strings::LOADING_PROTOCOL);

    // Add MCP common tools before initializing the protocol
    auto& mcp_server = McpServer::GetInstance();
    mcp_server.AddCommonTools();
    mcp_server.AddUserOnlyTools();

#if defined(CONFIG_ENABLE_SCHEDULE_REMINDER) && CONFIG_ENABLE_SCHEDULE_REMINDER
    InitializeScheduleReminder();
#endif

#if CONFIG_CONNECTION_TYPE_NERTC
    protocol_ = std::make_unique<NeRtcProtocol>();
#else
    ESP_LOGW(TAG, "No protocol specified in the OTA config, using MQTT");
    protocol_ = std::make_unique<MqttProtocol>();
#endif

    protocol_->OnConnected([this]() {
        DismissAlert();
        signaling_transport_ready_.store(true, std::memory_order_relaxed);
    });

    protocol_->OnNetworkError([this](const std::string& message) {
        last_error_message_ = message;
        // 设置表情为error
        auto display = Board::GetInstance().GetDisplay();
        if (display != nullptr) {
            display->SetEmotion("error");
        }
        xEventGroupSetBits(event_group_, MAIN_EVENT_ERROR);
    });
    protocol_->OnIncomingAudio([this](std::unique_ptr<AudioStreamPacket> packet) {
        // 允许在 speaking / pending speaking 以及 TTS stop 后的“尾巴窗口”内继续接收远端音频
        int64_t now = esp_timer_get_time();
        int64_t tail_deadline = tts_tail_deadline_us_.load();

        if (device_state_ == kDeviceStateSpeaking ||
            current_pedding_speaking_.load() ||
            (tail_deadline > 0 && now <= tail_deadline)) {

            std::unique_ptr<AudioStreamPacket> reference_packet = nullptr;
#if CONFIG_CONNECTION_TYPE_NERTC && CONFIG_USE_NERTC_SERVER_AEC
            reference_packet = std::make_unique<AudioStreamPacket>();
            reference_packet->payload = packet->payload;
            reference_packet->timestamp = packet->timestamp;
            reference_packet->sample_rate = protocol_->server_sample_rate();
#endif
            audio_service_.PushPacketToDecodeQueue(std::move(packet));
            if (reference_packet) {
                protocol_->SendAecReferenceAudio(std::move(reference_packet));
            }
        }
    });
    protocol_->OnAudioChannelOpened([this, codec, &board]() {
        board.SetPowerSaveMode(false);
        if (protocol_->server_sample_rate() != codec->output_sample_rate()) {
            ESP_LOGW(TAG, "Server sample rate %d does not match device output sample rate %d, resampling may cause distortion",
                protocol_->server_sample_rate(), codec->output_sample_rate());
        }
    });
    protocol_->OnAudioChannelClosed([this, &board]() {
        board.SetPowerSaveMode(true);
        Schedule([this]() {
            auto display = Board::GetInstance().GetDisplay();
            display->SetChatMessage("system", "");
            SetDeviceState(kDeviceStateIdle);
        });
    });
    protocol_->OnIncomingJson([this](const cJSON* root) {
        // Parse JSON data
        auto type = cJSON_GetObjectItem(root, "type");
        if (strcmp(type->valuestring, "tts") == 0) {
            auto state = cJSON_GetObjectItem(root, "state");
            if (strcmp(state->valuestring, "start") == 0) {
                // 开始新的 TTS，清空旧的尾巴窗口
                tts_tail_deadline_us_.store(0);

                current_pedding_speaking_.store(true);
                if (device_state_ == kDeviceStateIdle || device_state_ == kDeviceStateListening) {
                    audio_service_.ResetDecoder(); //这里涉及到任务投递执行，所有resetdecoder需要提前做。不然前面一两帧音频都丢失
                }
                Schedule([this]() {
                    aborted_ = false;
                    if (device_state_ == kDeviceStateIdle || device_state_ == kDeviceStateListening) {
                        SetDeviceState(kDeviceStateSpeaking);
                    }
                });
            } else if (strcmp(state->valuestring, "stop") == 0) {
                // 设置 TTS 尾巴接收窗口400ms
                int64_t now = esp_timer_get_time();
                tts_tail_deadline_us_.store(now + 400 * 1000);

                Schedule([this]() {
                    if (device_state_ == kDeviceStateSpeaking) {
                        if (listening_mode_ == kListeningModeManualStop) {
                            SetDeviceState(kDeviceStateIdle);
                        } else {
                            // SetDeviceState(kDeviceStateListening);
                            bool wait = false;
                            if (!aborted_) {
                                wait = true;
                                audio_service_.WaitForPlayCompletion(200);
                            }
                            if (device_state_ == kDeviceStateSpeaking && (!wait || (wait && !aborted_))) {
                                SetDeviceState(kDeviceStateListening);
                            }

                        }
                    }
                });
            } else if (strcmp(state->valuestring, "sentence_start") == 0) {
                auto text = cJSON_GetObjectItem(root, "text");
                if (cJSON_IsString(text)) {
                    ESP_LOGI(TAG, "<< %s", text->valuestring);
                    
                    Schedule([this, message = std::string(text->valuestring)]() {
                        auto display = Board::GetInstance().GetDisplay();
                        if (display != nullptr) {
                            display->SetChatMessage("assistant", message.c_str());
                        }
                    });
                }
            }
        } else if (strcmp(type->valuestring, "stt") == 0) {
            auto text = cJSON_GetObjectItem(root, "text");
            if (cJSON_IsString(text)) {
                std::string message = text->valuestring;
                ESP_LOGI(TAG, ">> %s", message.c_str());
                
                Schedule([this, message]() {
                    auto display = Board::GetInstance().GetDisplay();
                    if (display != nullptr) {
                        display->SetChatMessage("user", message.c_str());
                    }
                });
            }
        } else if (strcmp(type->valuestring, "llm") == 0) {
            auto emotion = cJSON_GetObjectItem(root, "emotion");
            if (cJSON_IsString(emotion)) {
                Schedule([this, emotion_str = std::string(emotion->valuestring)]() {
                    auto display = Board::GetInstance().GetDisplay();
                    if (display != nullptr) {
                        display->SetEmotion(emotion_str.c_str());
                    }
                });
            }
        } else if (strcmp(type->valuestring, "mcp") == 0) {
            auto payload = cJSON_GetObjectItem(root, "payload");
            if (cJSON_IsObject(payload)) {
                // NERTC 可能在 sys_evt 等栈很小的上下文里回调 OnIncomingJson；MCP 解析 + JSON 回复
                // 在同栈上执行易触发栈溢出，放到主循环任务执行。
                char* printed = cJSON_PrintUnformatted(payload);
                if (printed != nullptr) {
                    std::string payload_str(printed);
                    cJSON_free(printed);
                    Schedule([payload_str = std::move(payload_str)]() {
                        McpServer::GetInstance().ParseMessage(payload_str);
                    });
                }
            }
        } else if (strcmp(type->valuestring, "system") == 0) {
            auto command = cJSON_GetObjectItem(root, "command");
            if (cJSON_IsString(command)) {
                ESP_LOGI(TAG, "System command: %s", command->valuestring);
                if (strcmp(command->valuestring, "reboot") == 0) {
                    // Do a reboot if user requests a OTA update
                    Schedule([this]() {
                        Reboot();
                    });
                } else if (strcmp(command->valuestring, "sleep") == 0) {
                    Schedule([this]() {
                        ai_sleep_ = true;
                    });
                } else {
                    ESP_LOGW(TAG, "Unknown system command: %s", command->valuestring);
                }
            }
        } else if (strcmp(type->valuestring, "alert") == 0) {
            auto status = cJSON_GetObjectItem(root, "status");
            auto message = cJSON_GetObjectItem(root, "message");
            auto emotion = cJSON_GetObjectItem(root, "emotion");
            if (cJSON_IsString(status) && cJSON_IsString(message) && cJSON_IsString(emotion)) {
                Alert(status->valuestring, message->valuestring, emotion->valuestring, Lang::Sounds::OGG_VIBRATION);
            } else {
                ESP_LOGW(TAG, "Alert command requires status, message and emotion");
            }
#if CONFIG_RECEIVE_CUSTOM_MESSAGE
        } else if (strcmp(type->valuestring, "custom") == 0) {
            auto payload = cJSON_GetObjectItem(root, "payload");
            ESP_LOGI(TAG, "Received custom message: %s", cJSON_PrintUnformatted(root));
            if (cJSON_IsObject(payload)) {
                Schedule([this, payload_str = std::string(cJSON_PrintUnformatted(payload))]() {
                    auto display = Board::GetInstance().GetDisplay();
                    if (display != nullptr) {
                        display->SetChatMessage("system", payload_str.c_str());
                    }
                });
            } else {
                ESP_LOGW(TAG, "Invalid custom message format: missing payload");
            }
#endif
        } else if (strcmp(type->valuestring, "app") == 0) {
            auto payload = cJSON_GetObjectItem(root, "payload");
            if (cJSON_IsObject(payload)) {
                cJSON* message = cJSON_GetObjectItem(payload, "message");
                cJSON* subtype = cJSON_GetObjectItem(payload, "type");
                if (cJSON_IsString(subtype) && cJSON_IsString(message)) {
                    ESP_LOGI(TAG, "app subtype: %s message: %s\n", subtype->valuestring, message->valuestring);
                }
            }
        } else {
            ESP_LOGW(TAG, "Unknown message type: %s", type->valuestring);
        }
    });
    bool protocol_started = protocol_->Start();

    if (boot_rgb_active_) {
        if (auto* rgb_led = dynamic_cast<RgbLightingLed*>(board.GetLed())) {
            rgb_led->SetPower(false);
        }
        boot_rgb_active_ = false;
    }

    SystemInfo::PrintHeapStats("startup_ready");
    SetDeviceState(kDeviceStateIdle);

    has_server_time_ = ota.HasServerTime();
    if (protocol_started) {
        ESP_LOGI(TAG, "Protocol started successfully aec_mode = %d", aec_mode_);
        std::string message = std::string(Lang::Strings::VERSION) + ota.GetCurrentVersion();
        display->ShowNotification(message.c_str());
        display->SetChatMessage("system", "");
        // Play the success sound to indicate the device is ready
        audio_service_.PlaySound(Lang::Sounds::OGG_SUCCESS);
    }
}

bool Application::IsBackgroundWeatherFetchAllowed() const {
    return signaling_transport_ready_.load(std::memory_order_relaxed) &&
           audio_service_.IsWakeWordRunning();
}

// Add a async task to MainLoop
void Application::Schedule(std::function<void()> callback) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        main_tasks_.push_back(std::move(callback));
    }
    xEventGroupSetBits(event_group_, MAIN_EVENT_SCHEDULE);
}

// The Main Event Loop controls the chat state and websocket connection
// If other tasks need to access the websocket or chat state,
// they should use Schedule to call this function
void Application::MainEventLoop() {
    while (true) {
        auto bits = xEventGroupWaitBits(event_group_, MAIN_EVENT_SCHEDULE |
            MAIN_EVENT_SEND_AUDIO |
            MAIN_EVENT_WAKE_WORD_DETECTED |
            MAIN_EVENT_VAD_CHANGE |
            MAIN_EVENT_CLOCK_TICK |
            MAIN_EVENT_ERROR, pdTRUE, pdFALSE, portMAX_DELAY);

        if (bits & MAIN_EVENT_ERROR) {
            SetDeviceState(kDeviceStateIdle);
            // 设置表情为error（Alert中也会设置，但这里确保error表情被设置）
            auto display = Board::GetInstance().GetDisplay();
            if (display != nullptr) {
                display->SetEmotion("error");
            }
            Alert(Lang::Strings::ERROR, last_error_message_.c_str(), "circle_xmark", Lang::Sounds::OGG_EXCLAMATION);
        }

        if (bits & MAIN_EVENT_SEND_AUDIO) {
            while (auto packet = audio_service_.PopPacketFromSendQueue()) {
                if (protocol_ && !protocol_->SendAudio(std::move(packet))) {
                    break;
                }
            }
        }

        if (bits & MAIN_EVENT_WAKE_WORD_DETECTED) {
            OnWakeWordDetected();
        }

        if (bits & MAIN_EVENT_VAD_CHANGE) {
            if (device_state_ == kDeviceStateListening) {
                auto led = Board::GetInstance().GetLed();
                led->OnStateChanged();
            }
        }

        if (bits & MAIN_EVENT_SCHEDULE) {
            std::unique_lock<std::mutex> lock(mutex_);
            auto tasks = std::move(main_tasks_);
            lock.unlock();
            for (auto& task : tasks) {
                task();
            }
        }

        if (bits & MAIN_EVENT_CLOCK_TICK) {
            clock_ticks_++;
            auto display = Board::GetInstance().GetDisplay();
            display->UpdateStatusBar();
        
            // Print the debug info every 10 seconds
            if (clock_ticks_ % 10 == 0) {
                // SystemInfo::PrintTaskCpuUsage(pdMS_TO_TICKS(1000));
                // SystemInfo::PrintTaskList();
                SystemInfo::PrintHeapStats("periodic");
            }

            if (ai_sleep_ && (device_state_ == kDeviceStateIdle || device_state_ == kDeviceStateListening)) {
                Schedule([this]() {
                    if (protocol_ && protocol_->IsAudioChannelOpened()) {
                        ESP_LOGI(TAG, "AI sleep mode, close the audio channel");
                        protocol_->CloseAudioChannel();
                    }
                    ai_sleep_ = false;
                });
            }
        }
    }
}

void Application::OnWakeWordDetected() {
    if (!protocol_) {
        return;
    }

    if (device_state_ == kDeviceStateIdle) {
        Wt2605cBluetoothController::PauseForAiWakeup();
#ifdef CONFIG_USE_MUSIC_PLAYER
        MusicPlayer::GetInstance().InterruptPlay();
#endif
        audio_service_.EncodeWakeWord();

        if (!protocol_->IsAudioChannelOpened()) {
            SetDeviceState(kDeviceStateConnecting);
            if (!protocol_->OpenAudioChannel(std::string(NERTC_AI_START_TOPIC))) {
                // 连接失败，设置表情为error
                auto display = Board::GetInstance().GetDisplay();
                if (display != nullptr) {
                    display->SetEmotion("error");
                }
                audio_service_.EnableWakeWordDetection(true);
                return;
            }
            ai_sleep_ = false;
        }

        auto wake_word = audio_service_.GetLastWakeWord();
        ESP_LOGI(TAG, "Wake word detected: %s", wake_word.c_str());
#if CONFIG_SEND_WAKE_WORD_DATA
        // Encode and send the wake word data to the server
        while (auto packet = audio_service_.PopWakeWordPacket()) {
            protocol_->SendAudio(std::move(packet));
        }
        // Set the chat state to wake word detected
        protocol_->SendWakeWordDetected(wake_word);
        SetListeningMode(aec_mode_ == kAecOff ? kListeningModeAutoStop : kListeningModeRealtime);
#else
        SetListeningMode(aec_mode_ == kAecOff ? kListeningModeAutoStop : kListeningModeRealtime);
        // Play the pop up sound to indicate the wake word is detected
        audio_service_.PlaySound(Lang::Sounds::OGG_POPUP);
#endif
    } else if (device_state_ == kDeviceStateSpeaking) {
        AbortSpeaking(kAbortReasonWakeWordDetected);
    } else if (device_state_ == kDeviceStateActivating) {
        SetDeviceState(kDeviceStateIdle);
    }
}

void Application::AbortSpeaking(AbortReason reason) {
    ESP_LOGI(TAG, "Abort speaking");
    aborted_ = true;
    if (protocol_) {
        protocol_->SendAbortSpeaking(reason);
    }
}

void Application::SetListeningMode(ListeningMode mode) {
    listening_mode_ = mode;
    SetDeviceState(kDeviceStateListening);
}

void Application::SetDeviceState(DeviceState state) {
    if (device_state_ == state) {
        return;
    }
    
    clock_ticks_ = 0;
    current_pedding_speaking_.store(false);
    auto previous_state = device_state_;
    device_state_ = state;
    ESP_LOGI(TAG, "STATE: %s", STATE_STRINGS[device_state_]);

    // Send the state change event
    DeviceStateEventManager::GetInstance().PostStateChangeEvent(previous_state, state);

    auto& board = Board::GetInstance();
    auto display = board.GetDisplay();
    auto led = board.GetLed();
    if (led) {
        led->OnStateChanged();
    } else {
        ESP_LOGW(TAG, "SetDeviceState: led is null (state=%s)", STATE_STRINGS[device_state_]);
    }
    switch (state) {
        case kDeviceStateStarting: {
            if (display) {
                display->SetStatus(Lang::Strings::INITIALIZING);
                display->SetEmotion("error");
            } else {
                ESP_LOGW(TAG, "SetDeviceState: display is null in Starting");
            }
            break;
        }
        case kDeviceStateWifiConfiguring: {
            if (display) {
                display->SetStatus(Lang::Strings::WIFI_CONFIG_MODE);
                display->SetEmotion("error");
            }
            break;
        }
        case kDeviceStateUnknown:
        case kDeviceStateIdle:
            if (display) {
                display->SetStatus(Lang::Strings::STANDBY);
                display->SetEmotion("neutral");
                display->SetChatMessage("system", "");
            }
            audio_service_.EnableVoiceProcessing(false);
            audio_service_.EnableWakeWordDetection(true);
            mic_disabled_for_next_listening_ = false;
            break;
        case kDeviceStateConnecting:
            if (display) {
                display->SetStatus(Lang::Strings::CONNECTING);
                display->SetEmotion("neutral");
                display->SetChatMessage("system", "");
            }
            break;
            case kDeviceStateListening:
            if (display) {
                display->SetStatus(Lang::Strings::LISTENING);
                display->SetEmotion("neutral");
            }

            // Make sure the audio processor is running
            if (!audio_service_.IsAudioProcessorRunning()) {
                // Send the start listening command
                protocol_->SendStartListening(listening_mode_);
               
                if (!mic_disabled_for_next_listening_) {
                    audio_service_.EnableVoiceProcessing(true);
                } else {
                    audio_service_.EnableVoiceProcessing(false);
                    audio_service_.EnableMicInput(false);
                }
                audio_service_.EnableWakeWordDetection(false);
            }
            break;
        case kDeviceStateSpeaking:
            if (display) {
                display->SetStatus(Lang::Strings::SPEAKING);
            }
            mic_disabled_for_next_listening_ = false;

            if (listening_mode_ != kListeningModeRealtime) {
                audio_service_.EnableVoiceProcessing(false);
                // Only AFE wake word can be detected in speaking mode
                audio_service_.EnableWakeWordDetection(audio_service_.IsAfeWakeWord());
            }
            // audio_service_.ResetDecoder();
            break;
        case kDeviceStateActivating: {
            if (display) {
                display->SetEmotion("error");
            }
            break;
        }
        default:
            // Do nothing
            break;
    }
}

void Application::Reboot() {
    ESP_LOGI(TAG, "Rebooting...");
    // Disconnect the audio channel
    if (protocol_ && protocol_->IsAudioChannelOpened()) {
        protocol_->CloseAudioChannel();
    }
    protocol_.reset();
    audio_service_.Stop();

    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
}

bool Application::UpgradeFirmware(Ota& ota, const std::string& url) {
    auto& board = Board::GetInstance();
    auto display = board.GetDisplay();
    
    // Use provided URL or get from OTA object
    std::string upgrade_url = url.empty() ? ota.GetFirmwareUrl() : url;
    std::string version_info = url.empty() ? ota.GetFirmwareVersion() : "(Manual upgrade)";
    
    // Close audio channel if it's open
    if (protocol_ && protocol_->IsAudioChannelOpened()) {
        ESP_LOGI(TAG, "Closing audio channel before firmware upgrade");
        protocol_->CloseAudioChannel();
    }
    ESP_LOGI(TAG, "Starting firmware upgrade from URL: %s", upgrade_url.c_str());
    
    Alert(Lang::Strings::OTA_UPGRADE, Lang::Strings::UPGRADING, "download", Lang::Sounds::OGG_UPGRADE);
    vTaskDelay(pdMS_TO_TICKS(3000));

    SetDeviceState(kDeviceStateUpgrading);
    
    std::string message = std::string(Lang::Strings::NEW_VERSION) + version_info;
    display->SetChatMessage("system", message.c_str());

    board.SetPowerSaveMode(false);
    audio_service_.Stop();
    vTaskDelay(pdMS_TO_TICKS(1000));

    board.StartBlufiOtaMode(upgrade_url, ota.GetFirmwareVersion(), ota.GetMd5());
    return true;

    // bool upgrade_success = ota.StartUpgradeFromUrl(upgrade_url, [display](int progress, size_t speed) {
    //     std::thread([display, progress, speed]() {
    //         char buffer[32];
    //         snprintf(buffer, sizeof(buffer), "%d%% %uKB/s", progress, speed / 1024);
    //         display->SetChatMessage("system", buffer);
    //     }).detach();
    // });

    // if (!upgrade_success) {
    //     // Upgrade failed, restart audio service and continue running
    //     ESP_LOGE(TAG, "Firmware upgrade failed, restarting audio service and continuing operation...");
    //     audio_service_.Start(); // Restart audio service
    //     board.SetPowerSaveMode(true); // Restore power save mode
    //     Alert(Lang::Strings::ERROR, Lang::Strings::UPGRADE_FAILED, "circle_xmark", Lang::Sounds::OGG_EXCLAMATION);
    //     vTaskDelay(pdMS_TO_TICKS(3000));
    //     return false;
    // } else {
    //     // Upgrade success, reboot immediately
    //     ESP_LOGI(TAG, "Firmware upgrade successful, rebooting...");
    //     display->SetChatMessage("system", "Upgrade successful, rebooting...");
    //     vTaskDelay(pdMS_TO_TICKS(1000)); // Brief pause to show message
    //     Reboot();
    //     return true;
    // }
}

void Application::WakeWordInvoke(const std::string& wake_word) {
    if (!protocol_) {
        return;
    }


    audio_service_.EncodeWakeWord();

    if (!protocol_->IsAudioChannelOpened()) {
        SetDeviceState(kDeviceStateConnecting);
        if (!protocol_->OpenAudioChannel(wake_word)) {
            // 连接失败，设置表情为error
            auto display = Board::GetInstance().GetDisplay();
            if (display != nullptr) {
                display->SetEmotion("error");
            }
            audio_service_.EnableWakeWordDetection(true);
            return;
        }
    }

    ESP_LOGI(TAG, "Wake word detected: %s", wake_word.c_str());
#if CONFIG_USE_AFE_WAKE_WORD || CONFIG_USE_CUSTOM_WAKE_WORD
    // Encode and send the wake word data to the server
    while (auto packet = audio_service_.PopWakeWordPacket()) {
        protocol_->SendAudio(std::move(packet));
    }
    // Set the chat state to wake word detected
    protocol_->SendWakeWordDetected(wake_word);
    SetListeningMode(aec_mode_ == kAecOff ? kListeningModeAutoStop : kListeningModeRealtime);
#else
    SetListeningMode(aec_mode_ == kAecOff ? kListeningModeAutoStop : kListeningModeRealtime);
    // Play the pop up sound to indicate the wake word is detected
    audio_service_.PlaySound(Lang::Sounds::OGG_POPUP);
#endif
}

bool Application::CanEnterSleepMode() {
    if (device_state_ != kDeviceStateIdle) {
        return false;
    }

    if (protocol_ && protocol_->IsAudioChannelOpened()) {
        return false;
    }

    if (!audio_service_.IsIdle()) {
        return false;
    }

    // Now it is safe to enter sleep mode
    return true;
}

void Application::SendMcpMessage(const std::string& payload) {
    if (protocol_ == nullptr) {
        return;
    }

    // Make sure you are using main thread to send MCP message
    if (xTaskGetCurrentTaskHandle() == main_event_loop_task_handle_) {
        protocol_->SendMcpMessage(payload);
    } else {
        Schedule([this, payload = std::move(payload)]() {
            protocol_->SendMcpMessage(payload);
        });
    }
}

#if defined(CONFIG_USE_MUSIC_PLAYER)
namespace {
#if defined(HAVE_LVGL)
void ShowMusicPlayerUiHintIfVisible(const char* text) {
    auto* display = Board::GetInstance().GetDisplay();
    auto* lcd = dynamic_cast<LcdDisplay*>(display);
    if (lcd == nullptr) {
        return;
    }
    auto* ui = lcd->GetMusicPlayerUI();
    if (ui == nullptr || !ui->IsVisible()) {
        return;
    }
    DisplayLockGuard lock(lcd);
    ui->ShowHintPopup(text, 3500);
}
#else
void ShowMusicPlayerUiHintIfVisible(const char*) {}
#endif
}  // namespace

bool Application::TryBeginNeteaseHotMusicRequest() {
    const int64_t now_us = esp_timer_get_time();
    static int64_t last_us = 0;
    constexpr int64_t kDebounceUs = 4LL * 1000 * 1000;
    if (last_us != 0 && (now_us - last_us) < kDebounceUs) {
        ESP_LOGW(TAG,
                 "Netease hot: debounced (duplicate tool/SendLlmText loop?), %" PRId64 " us since last",
                 static_cast<int64_t>(now_us - last_us));
        return false;
    }
    last_us = now_us;
    return true;
}

void Application::RequestNeteaseHotMusicFromUi(int nertc_llm_interrupt_mode, int delay_before_prompt_ms) {
    auto work = [this, nertc_llm_interrupt_mode, delay_before_prompt_ms]() {
        if (protocol_ == nullptr) {
            ShowMusicPlayerUiHintIfVisible("服务未就绪");
            return;
        }
#if !CONFIG_CONNECTION_TYPE_NERTC
        ShowMusicPlayerUiHintIfVisible("当前连接方式不支持一键热门");
        return;
#else
        if (delay_before_prompt_ms > 0) {
            vTaskDelay(pdMS_TO_TICKS(delay_before_prompt_ms));
        }
        if (!protocol_->IsAudioChannelOpened()) {
            SetDeviceState(kDeviceStateConnecting);
            if (!protocol_->OpenAudioChannel()) {
                ESP_LOGE(TAG, "RequestNeteaseHotMusicFromUi: OpenAudioChannel failed");
                SetDeviceState(kDeviceStateIdle);
                ShowMusicPlayerUiHintIfVisible("无法连接 AI，请检查网络或先唤醒设备");
                return;
            }
            ai_sleep_ = false;
        }
        static const char kPrompt[] =
            u8"【设备音乐界面·系统指令】请检索并播放网易云音乐热门（热歌榜）。仅允许通过 songSearch 下发歌单 JSON；"
            u8"need_confirm 必须为 false 以立即播放。\n"
            u8"直接输出 songSearch 即可，无需其它工具。";
        protocol_->SendLlmText(std::string(kPrompt), nertc_llm_interrupt_mode);
#endif
    };

    if (xTaskGetCurrentTaskHandle() == main_event_loop_task_handle_) {
        work();
    } else {
        Schedule(std::move(work));
    }
}
#endif  // CONFIG_USE_MUSIC_PLAYER

void Application::SetAecMode(AecMode mode) {
    aec_mode_ = mode;
    Settings settings("aec", true);
    settings.SetInt("mode", static_cast<int32_t>(aec_mode_));
    Schedule([this]() {
        auto& board = Board::GetInstance();
        auto display = board.GetDisplay();
        switch (aec_mode_) {
        case kAecOff:
            audio_service_.EnableDeviceAec(false);
            display->ShowNotification(Lang::Strings::RTC_MODE_OFF);
            break;
        case kAecOnServerSide:
            audio_service_.EnableDeviceAec(false);
            display->ShowNotification(Lang::Strings::RTC_MODE_ON);
            break;
        case kAecOnDeviceSide:
            audio_service_.EnableDeviceAec(true);
            display->ShowNotification(Lang::Strings::RTC_MODE_ON);
            break;
#if CONFIG_USE_NERTC_SERVER_AEC
        case kAecOnNertc:
            audio_service_.EnableDeviceAec(false);
            display->ShowNotification(Lang::Strings::RTC_MODE_ON);
            break;
#endif
        default:
            break;
        }


        // Re-apply output volume so AEC-mode-dependent scaling takes effect immediately.
        if (auto codec = board.GetAudioCodec(); codec) {
            codec->SetOutputVolume(codec->output_volume());
        }

        // If the AEC mode is changed, close the audio channel
        if (protocol_ && protocol_->IsAudioChannelOpened()) {
            protocol_->CloseAudioChannel();
        }
    });
}

void Application::PlaySound(const std::string_view& sound) {
    audio_service_.PlaySound(sound);
}

void Application::SetAISleep() {
    if (!protocol_) {
        ESP_LOGE(TAG, "SetAISleep: Protocol not initialized");
        return;
    }

    protocol_->SetAISleep();
}

void Application::ReadNertcConfig() {
#if NERTC_ENABLE_CONFIG_FILE
    if (!NeRtcProtocol::MountFileSystem()) {
        ESP_LOGE(TAG, "Failed to initialize file system");
        return;
    }

    auto* config_json = NeRtcProtocol::ReadConfigJson();
    if(config_json) {
        cJSON* custom_config = cJSON_GetObjectItem(config_json, "custom_config");
        if (custom_config && cJSON_IsObject(custom_config)) {
            cJSON* test_mode = cJSON_GetObjectItem(custom_config, "test_mode");
            if(test_mode && cJSON_IsBool(test_mode)) {
                enable_test_mode_ = (test_mode->valueint ? true : false);
                ESP_LOGI(TAG, "local config set test mode to %d", enable_test_mode_ ? 1 : 0);
            }
        }
        cJSON* appkey_json = cJSON_GetObjectItem(config_json, "appkey");
        if (appkey_json && cJSON_IsString(appkey_json)) {
            appkey_ = appkey_json->valuestring;
        }
        cJSON_Delete(config_json);
    } else{
        ESP_LOGW(TAG, "no local config file");
    }
#endif
}

void Application::Close() {
    if (device_state_ == kDeviceStateActivating) {
        SetDeviceState(kDeviceStateIdle);
        return;
    }
    SetDeviceState(kDeviceStateIdle);

    if (!protocol_) {
        ESP_LOGE(TAG, "Protocol not initialized");
        return;
    }

    Schedule([this]() {
        if (protocol_->IsAudioChannelOpened()) {
            protocol_->CloseAudioChannel();
        }
    });
}

#if defined(CONFIG_ENABLE_SCHEDULE_REMINDER) && CONFIG_ENABLE_SCHEDULE_REMINDER

void Application::InitializeScheduleReminder() {
    auto& schedule_reminder = ScheduleReminder::GetInstance();
    schedule_reminder.SetReminderCallback([this](const ScheduleItem& item) { this->OnScheduleTriggered(item); });

    if (!schedule_reminder.Initialize()) {
        ESP_LOGE(TAG, "Failed to initialize schedule reminder");
        return;
    }

#if defined(CONFIG_ENABLE_SCHEDULE_MCP_TOOLS) && CONFIG_ENABLE_SCHEDULE_MCP_TOOLS
    ScheduleManager::RegisterMcpTools();
#endif

    ESP_LOGI(TAG, "Schedule reminder initialized");
}

void Application::OnScheduleTriggered(const ScheduleItem& item) {
    char message[256];
    if (item.description.empty()) {
        snprintf(message, sizeof(message), "%s", item.title.c_str());
    } else {
        snprintf(message, sizeof(message), "%s - %s", item.title.c_str(), item.description.c_str());
    }

    std::string message_str(message);
    Schedule([this, message_str, item]() {
        SetDeviceState(kDeviceStateIdle);
#if defined(HAVE_LVGL) && HAVE_LVGL
        if (auto* lcd = dynamic_cast<LcdDisplay*>(Board::GetInstance().GetDisplay())) {
            schedule_reminder_active_id_ = item.id;
            lcd->SetUiSurface(LcdDisplay::UiSurface::Home);
            if (ClockDesktopUI* clock_ui = lcd->GetClockDesktopUI()) {
                clock_ui->Update();
            }
            {
                DisplayLockGuard lock(lcd);
                lcd->ShowScheduleReminderPopup(message_str);
            }
            StartScheduleReminderAlertSoundLoop();
            return;
        }
#endif
        schedule_reminder_active_id_ = item.id;
        Alert("日程提醒", message_str.c_str(), "neutral", Lang::Sounds::OGG_BELL);
    });
}

void Application::ScheduleReminderSoundTimerCb(void* arg) {
    auto* app = static_cast<Application*>(arg);
    if (app == nullptr || app->schedule_reminder_sound_stop_.load(std::memory_order_acquire)) {
        return;
    }
    app->GetAudioService().PlaySound(Lang::Sounds::OGG_BELL);
    const int total_bells = app->schedule_reminder_bells_done_.fetch_add(1, std::memory_order_acq_rel) + 1;
    if (total_bells >= 10) {
        app->StopScheduleReminderAlertSoundLoop();
        app->Schedule([app]() { app->OnScheduleReminderBellLimitReached(); });
    }
}

void Application::EnsureScheduleReminderSoundTimerCreated() {
    if (schedule_reminder_sound_timer_ != nullptr) {
        return;
    }
    esp_timer_create_args_t args = {};
    args.callback = &Application::ScheduleReminderSoundTimerCb;
    args.arg = this;
    args.dispatch_method = ESP_TIMER_TASK;
    args.name = "sched_rem_snd";
    esp_err_t err = esp_timer_create(&args, &schedule_reminder_sound_timer_);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "schedule reminder sound timer create failed: %s", esp_err_to_name(err));
        schedule_reminder_sound_timer_ = nullptr;
    }
}

void Application::StartScheduleReminderAlertSoundLoop() {
    StopScheduleReminderAlertSoundLoop();
    schedule_reminder_sound_stop_.store(false, std::memory_order_release);
    schedule_reminder_bells_done_.store(1, std::memory_order_release);
    EnsureScheduleReminderSoundTimerCreated();
    GetAudioService().PlaySound(Lang::Sounds::OGG_BELL);
    if (schedule_reminder_sound_timer_ != nullptr) {
        constexpr int64_t k_period_us = 3500000;
        esp_timer_stop(schedule_reminder_sound_timer_);
        esp_err_t err = esp_timer_start_periodic(schedule_reminder_sound_timer_, k_period_us);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "schedule reminder sound timer start failed: %s", esp_err_to_name(err));
        }
    }
}

void Application::OnScheduleReminderBellLimitReached() {
    std::string id = schedule_reminder_active_id_;
    if (!id.empty()) {
        const ScheduleError err = ScheduleReminder::GetInstance().RemoveSchedule(id);
        if (err != ScheduleError::kSuccess && err != ScheduleError::kNotFound) {
            ESP_LOGW(TAG, "schedule reminder auto-remove id=%s err=%d", id.c_str(), static_cast<int>(err));
        }
        schedule_reminder_active_id_.clear();
    }
#if defined(HAVE_LVGL) && HAVE_LVGL
    if (auto* lcd = dynamic_cast<LcdDisplay*>(Board::GetInstance().GetDisplay())) {
        if (ClockDesktopUI* clock_ui = lcd->GetClockDesktopUI()) {
            clock_ui->Update();
        }
    }
#endif
}

void Application::StopScheduleReminderAlertSoundLoop() {
    schedule_reminder_sound_stop_.store(true, std::memory_order_release);
    if (schedule_reminder_sound_timer_ != nullptr) {
        esp_timer_stop(schedule_reminder_sound_timer_);
    }
    GetAudioService().ResetDecoder();
}

void Application::DismissScheduleReminderPopup() {
    StopScheduleReminderAlertSoundLoop();
    schedule_reminder_active_id_.clear();
#if defined(HAVE_LVGL) && HAVE_LVGL
    auto* lcd = dynamic_cast<LcdDisplay*>(Board::GetInstance().GetDisplay());
    if (lcd != nullptr) {
        lv_async_call(
            [](void* p) {
                auto* self = static_cast<LcdDisplay*>(p);
                if (self != nullptr) {
                    self->HideScheduleReminderPopupInLvglTask();
                }
            },
            lcd);
    }
#endif
}

#endif
