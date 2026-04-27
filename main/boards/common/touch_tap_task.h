#pragma once

#include <esp_lcd_touch.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <functional>

class TouchTapTask {
public:
    struct Config {
        TickType_t poll_interval_ticks = pdMS_TO_TICKS(20);
        TickType_t debounce_ticks = pdMS_TO_TICKS(300);
        int64_t max_tap_duration_us = 500 * 1000;
        int64_t double_tap_gap_us = 300 * 1000;
        uint32_t stack_words = 4096;
        UBaseType_t priority = 5;
        const char* task_name = "touch_task";
    };

    TouchTapTask() = default;
    ~TouchTapTask() { Stop(); }

    TouchTapTask(const TouchTapTask&) = delete;
    TouchTapTask& operator=(const TouchTapTask&) = delete;

    void Start(esp_lcd_touch_handle_t touch_handle, std::function<void()> on_tap);
    void Start(esp_lcd_touch_handle_t touch_handle, std::function<void()> on_tap, const Config& cfg);
    void Stop();

private:
    static void TaskTrampoline(void* arg);
    void Run();

    esp_lcd_touch_handle_t touch_handle_ = nullptr;
    std::function<void()> on_tap_;
    Config cfg_;
    TaskHandle_t task_ = nullptr;
};

