#include "rgb_lighting_led.h"

#include "board.h"

#include <esp_log.h>
#include <algorithm>
#include <esp_heap_caps.h>
#include <sdkconfig.h>

static const char* TAG = "RgbLightingLed";

static uint8_t PercentToU8(uint8_t percent_0_100) {
    if (percent_0_100 > 100) percent_0_100 = 100;
    // map 0..100 => 0..255
    return static_cast<uint8_t>((static_cast<uint16_t>(percent_0_100) * 255u) / 100u);
}

RgbLightingLed::RgbLightingLed(gpio_num_t data_gpio, uint16_t led_count) {
    rgb_lighting_config_t cfg = {};
    cfg.data_gpio = data_gpio;
    cfg.led_count = led_count;
    // Some audio-reactive / matrix-style modes require a 1D→matrix map.
    // Provide a simple 1D mapping for a vertical-bar style meter:
    // rows = led_count, cols = 1, map[r*cols + c] = r.
#if CONFIG_SPIRAM
    map_ = (int8_t*)heap_caps_calloc(led_count, sizeof(int8_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#endif
    if (map_ == nullptr) {
        map_ = (int8_t*)heap_caps_calloc(led_count, sizeof(int8_t), MALLOC_CAP_8BIT);
    }
    if (map_ != nullptr) {
        for (uint16_t i = 0; i < led_count; i++) {
            map_[i] = static_cast<int8_t>(i);
        }
        cfg.map = map_;
        cfg.rows = static_cast<uint8_t>(led_count);
        cfg.cols = 1;
    } else {
        cfg.map = nullptr;
        cfg.rows = 0;
        cfg.cols = 0;
    }
    cfg.button_gpio = GPIO_NUM_NC;
    cfg.button_debounce_ms = 250;
    cfg.start_mode = RGB_LIGHTING_MODE_RAINBOW_FLOW;
    cfg.brightness = PercentToU8(brightness_percent_);

    esp_err_t err = rgb_lighting_init(&fx_, &cfg);
    if (err != ESP_OK || fx_ == nullptr) {
        ESP_LOGE(TAG, "rgb_lighting_init failed: %s", esp_err_to_name(err));
        fx_ = nullptr;
        return;
    }
    // Start background animation task
    err = rgb_lighting_start(fx_, /*tick_ms*/ 20, /*prio*/ 5, /*stack*/ 4096);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "rgb_lighting_start failed: %s", esp_err_to_name(err));
    }
    // Factory default: power off
    rgb_lighting_set_power(fx_, false);
}

RgbLightingLed::~RgbLightingLed() {
    if (map_ != nullptr) {
        heap_caps_free(map_);
        map_ = nullptr;
    }
    if (!fx_) return;
    rgb_lighting_stop(fx_);
    rgb_lighting_deinit(fx_);
    fx_ = nullptr;
}

void RgbLightingLed::OnStateChanged() {
    if (!fx_) return;

    // Keep behavior minimal. If you want state-based patterns, extend here.
}

void RgbLightingLed::SetPower(bool on) {
    if (!fx_) return;
    rgb_lighting_set_power(fx_, on);
}

bool RgbLightingLed::GetPower() const {
    if (!fx_) return false;
    return rgb_lighting_get_power(fx_);
}

void RgbLightingLed::SetBrightnessPercent(uint8_t percent_0_100) {
    if (!fx_) return;
    if (percent_0_100 > 100) percent_0_100 = 100;
    brightness_percent_ = percent_0_100;
    rgb_lighting_set_brightness(fx_, PercentToU8(brightness_percent_));
}

uint8_t RgbLightingLed::GetBrightnessPercent() const {
    return brightness_percent_;
}

void RgbLightingLed::SetMode(rgb_lighting_mode_t mode) {
    if (!fx_) return;
    rgb_lighting_set_mode(fx_, mode);
}

rgb_lighting_mode_t RgbLightingLed::GetMode() const {
    if (!fx_) return RGB_LIGHTING_MODE_RAINBOW_FLOW;
    return rgb_lighting_get_mode(fx_);
}

void RgbLightingLed::NextMode() {
    if (!fx_) return;
    rgb_lighting_next_mode(fx_);
}

void RgbLightingLed::SetPrimaryColor(uint8_t r, uint8_t g, uint8_t b) {
    if (!fx_) return;
    rgb_lighting_set_primary_color(fx_, rgb_lighting_color_t{r, g, b});
}

void RgbLightingLed::SetLevel(uint8_t level_0_255) {
    if (!fx_) return;
    rgb_lighting_set_level(fx_, level_0_255);
}

void RgbLightingLed::SetSolidColor(uint8_t r, uint8_t g, uint8_t b) {
    if (!fx_) return;
    rgb_lighting_set_all(fx_, rgb_lighting_color_t{r, g, b});
    rgb_lighting_show(fx_);
}

void RgbLightingLed::Clear() {
    if (!fx_) return;
    rgb_lighting_clear(fx_);
    rgb_lighting_show(fx_);
}

bool RgbLightingLed::IsManualOverride() const {
    if (!fx_) {
        return false;
    }
    return rgb_lighting_get_manual_override(fx_);
}

bool RgbLightingLed::TryGetManualSolidSample(uint8_t* r, uint8_t* g, uint8_t* b) const {
    if (!fx_ || r == nullptr || g == nullptr || b == nullptr) {
        return false;
    }
    rgb_lighting_color_t c{};
    if (!rgb_lighting_get_manual_solid_sample(fx_, &c)) {
        return false;
    }
    *r = c.r;
    *g = c.g;
    *b = c.b;
    return true;
}

