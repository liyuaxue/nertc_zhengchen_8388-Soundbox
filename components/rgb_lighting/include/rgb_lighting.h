// RGB lighting engine (WS2812 via ESP-IDF led_strip)
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "driver/gpio.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct rgb_lighting_t rgb_lighting_t;

typedef struct {
    uint8_t r;
    uint8_t g;
    uint8_t b;
} rgb_lighting_color_t;

typedef enum {
    RGB_LIGHTING_MODE_COMET_COLUMNS = 0,
    RGB_LIGHTING_MODE_PUSH_STRIPES_UP,
    RGB_LIGHTING_MODE_RAINBOW_FLOW,
    RGB_LIGHTING_MODE_THEATER_CHASE,
    RGB_LIGHTING_MODE_BREATHE,
    RGB_LIGHTING_MODE_SPARKLE,
    RGB_LIGHTING_MODE_BOUNCE,
    RGB_LIGHTING_MODE_COMET_RAINBOW,
    RGB_LIGHTING_MODE_FIRE,
    RGB_LIGHTING_MODE_LARSON,       // KITT scanner (1D)
    RGB_LIGHTING_MODE_CONFETTI,     // colorful confetti (1D)
    RGB_LIGHTING_MODE_BEAT_PULSE,   // level-reactive pulse (1D)
    RGB_LIGHTING_MODE_COUNT
} rgb_lighting_mode_t;

typedef struct {
    // Required
    gpio_num_t data_gpio;
    uint16_t led_count;

    // Optional: matrix mapping (for matrix-style effects).
    // map[r * cols + c] is the 0-based pixel index; -1 means "no LED".
    const int8_t *map;
    uint8_t rows;
    uint8_t cols;

    // Optional: a button (active-low) to cycle modes.
    gpio_num_t button_gpio;       // set to GPIO_NUM_NC to disable
    uint32_t button_debounce_ms;  // default 250

    // Defaults
    rgb_lighting_mode_t start_mode; // default RGB_LIGHTING_MODE_PUSH_STRIPES_UP
    uint8_t brightness;            // 0..255, default 96
} rgb_lighting_config_t;

esp_err_t rgb_lighting_init(rgb_lighting_t **out, const rgb_lighting_config_t *cfg);
esp_err_t rgb_lighting_deinit(rgb_lighting_t *ctx);

// Power & brightness
esp_err_t rgb_lighting_set_power(rgb_lighting_t *ctx, bool on);
bool rgb_lighting_get_power(rgb_lighting_t *ctx);
esp_err_t rgb_lighting_set_brightness(rgb_lighting_t *ctx, uint8_t brightness_0_255);
uint8_t rgb_lighting_get_brightness(rgb_lighting_t *ctx);

// Optional primary color used by some modes (e.g. BREATHE / BEAT_PULSE).
esp_err_t rgb_lighting_set_primary_color(rgb_lighting_t *ctx, rgb_lighting_color_t c);
rgb_lighting_color_t rgb_lighting_get_primary_color(rgb_lighting_t *ctx);

// Optional input for "audio reactive" modes.
// Range: 0..255 (0 = silence, 255 = max).
esp_err_t rgb_lighting_set_level(rgb_lighting_t *ctx, uint8_t level_0_255);
uint8_t rgb_lighting_get_level(rgb_lighting_t *ctx);

// Direct (exact) pixel control. Note: will disable animated mode until re-enabled via rgb_lighting_set_mode().
esp_err_t rgb_lighting_set_pixel(rgb_lighting_t *ctx, uint16_t index, rgb_lighting_color_t c);
esp_err_t rgb_lighting_set_all(rgb_lighting_t *ctx, rgb_lighting_color_t c);
esp_err_t rgb_lighting_clear(rgb_lighting_t *ctx);
esp_err_t rgb_lighting_show(rgb_lighting_t *ctx);

// Mode control
esp_err_t rgb_lighting_set_mode(rgb_lighting_t *ctx, rgb_lighting_mode_t mode);
rgb_lighting_mode_t rgb_lighting_get_mode(rgb_lighting_t *ctx);
esp_err_t rgb_lighting_next_mode(rgb_lighting_t *ctx);
/** True while solid/set_all/clear override is active (animated mode paused until next set_mode). */
bool rgb_lighting_get_manual_override(rgb_lighting_t *ctx);
/** If manual_override (solid buffer), copies LED0 RGB into out for UI sync; otherwise false. */
bool rgb_lighting_get_manual_solid_sample(rgb_lighting_t *ctx, rgb_lighting_color_t *out);

// Animation driving
// If you don't start the background task, call tick() periodically (e.g. every 10-20ms).
esp_err_t rgb_lighting_tick(rgb_lighting_t *ctx);
esp_err_t rgb_lighting_start(rgb_lighting_t *ctx, uint32_t tick_ms, int task_prio, uint32_t task_stack);
esp_err_t rgb_lighting_stop(rgb_lighting_t *ctx);

#ifdef __cplusplus
}
#endif

