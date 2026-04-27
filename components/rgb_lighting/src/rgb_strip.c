#include "rgb_strip.h"

#include <string.h>

static const char *TAG = "rgb_strip";

esp_err_t rgb_strip_init(rgb_strip_t *strip, gpio_num_t gpio, uint16_t led_count) {
    (void)TAG;
    if (strip == NULL || led_count == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(strip, 0, sizeof(*strip));
    strip->led_count = led_count;

    led_strip_config_t strip_config = {
        .strip_gpio_num = gpio,
        .max_leds = led_count,
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
        .led_model = LED_MODEL_WS2812,
        .flags = {
            .invert_out = 0,
        },
    };

    led_strip_rmt_config_t rmt_config = {
        .resolution_hz = 10 * 1000 * 1000, // 10MHz
        .flags = {
            .with_dma = 0,
        },
    };

    esp_err_t err = led_strip_new_rmt_device(&strip_config, &rmt_config, &strip->handle);
    if (err != ESP_OK) {
        return err;
    }

    return rgb_strip_clear(strip);
}

esp_err_t rgb_strip_deinit(rgb_strip_t *strip) {
    if (strip == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (strip->handle != NULL) {
        led_strip_del(strip->handle);
        strip->handle = NULL;
    }
    strip->led_count = 0;
    return ESP_OK;
}

esp_err_t rgb_strip_set_pixel(rgb_strip_t *strip, uint16_t index, rgb_color_t c) {
    if (strip == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (strip->handle == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (index >= strip->led_count) {
        return ESP_ERR_INVALID_ARG;
    }
    return led_strip_set_pixel(strip->handle, index, c.r, c.g, c.b);
}

esp_err_t rgb_strip_set_all(rgb_strip_t *strip, rgb_color_t c) {
    if (strip == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (strip->handle == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    for (uint16_t i = 0; i < strip->led_count; i++) {
        esp_err_t err = led_strip_set_pixel(strip->handle, i, c.r, c.g, c.b);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}

esp_err_t rgb_strip_refresh(rgb_strip_t *strip) {
    if (strip == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (strip->handle == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    return led_strip_refresh(strip->handle);
}

esp_err_t rgb_strip_clear(rgb_strip_t *strip) {
    if (strip == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (strip->handle == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    return led_strip_clear(strip->handle);
}

