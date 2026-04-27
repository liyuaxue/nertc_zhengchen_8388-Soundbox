// Minimal WS2812/NeoPixel strip helper (ESP-IDF led_strip + RMT)
#pragma once

#include <stdint.h>
#include "driver/gpio.h"
#include "esp_err.h"
#include "led_strip.h"

typedef struct {
    led_strip_handle_t handle;
    uint16_t led_count;
} rgb_strip_t;

typedef struct {
    uint8_t r;
    uint8_t g;
    uint8_t b;
} rgb_color_t;

esp_err_t rgb_strip_init(rgb_strip_t *strip, gpio_num_t gpio, uint16_t led_count);
esp_err_t rgb_strip_deinit(rgb_strip_t *strip);

esp_err_t rgb_strip_set_pixel(rgb_strip_t *strip, uint16_t index, rgb_color_t c);
esp_err_t rgb_strip_set_all(rgb_strip_t *strip, rgb_color_t c);
esp_err_t rgb_strip_refresh(rgb_strip_t *strip);
esp_err_t rgb_strip_clear(rgb_strip_t *strip);

