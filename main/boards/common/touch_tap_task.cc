#include "touch_tap_task.h"

#include <esp_timer.h>

void TouchTapTask::Start(esp_lcd_touch_handle_t touch_handle, std::function<void()> on_tap) {
    Start(touch_handle, std::move(on_tap), Config{});
}

void TouchTapTask::Start(esp_lcd_touch_handle_t touch_handle, std::function<void()> on_tap, const Config& cfg) {
    if (task_ != nullptr) {
        return;
    }
    if (touch_handle == nullptr) {
        return;
    }

    touch_handle_ = touch_handle;
    on_tap_ = std::move(on_tap);
    cfg_ = cfg;

    xTaskCreate(TaskTrampoline, cfg_.task_name, cfg_.stack_words, this, cfg_.priority, &task_);
}

void TouchTapTask::Stop() {
    if (task_ != nullptr) {
        vTaskDelete(task_);
        task_ = nullptr;
    }
    touch_handle_ = nullptr;
    on_tap_ = nullptr;
}

void TouchTapTask::TaskTrampoline(void* arg) {
    auto* self = static_cast<TouchTapTask*>(arg);
    if (self == nullptr) {
        vTaskDelete(nullptr);
        return;
    }
    self->Run();
}

void TouchTapTask::Run() {
    if (touch_handle_ == nullptr) {
        vTaskDelete(nullptr);
        return;
    }

    bool pressed = false;
    int64_t press_us = 0;
    int64_t last_tap_release_us = 0;

    while (true) {
        esp_lcd_touch_read_data(touch_handle_);

        esp_lcd_touch_point_data_t points[1];
        uint8_t point_num = 0;
        const esp_err_t data_err =
            esp_lcd_touch_get_data(touch_handle_, points, &point_num, 1);
        const bool touching = (data_err == ESP_OK && point_num > 0);

        if (touching) {
            if (!pressed) {
                pressed = true;
                press_us = esp_timer_get_time();
            }
        } else {
            if (pressed) {
                pressed = false;
                const int64_t now_us = esp_timer_get_time();
                const int64_t dt_us = now_us - press_us;
                if (dt_us > 0 && dt_us <= cfg_.max_tap_duration_us) {
                    // Double-tap: only trigger on second tap within gap.
                    if (last_tap_release_us > 0 && (now_us - last_tap_release_us) <= cfg_.double_tap_gap_us) {
                        last_tap_release_us = 0;
                        if (on_tap_) {
                            on_tap_();
                        }
                        vTaskDelay(cfg_.debounce_ticks);
                    } else {
                        last_tap_release_us = now_us;
                    }
                } else {
                    last_tap_release_us = 0;
                }
            }
        }

        vTaskDelay(cfg_.poll_interval_ticks);
    }
}

