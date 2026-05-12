#include "rgb_lighting.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "esp_heap_caps.h"
#include "sdkconfig.h"

#include "rgb_strip.h"

static const char *TAG = "rgb_lighting";

#if CONFIG_SPIRAM
static inline uint32_t rgb_fb_heap_caps(void) {
    return MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
}
#else
static inline uint32_t rgb_fb_heap_caps(void) {
    return MALLOC_CAP_DEFAULT;
}
#endif

typedef struct {
    rgb_lighting_color_t c;
} fb_px_t;

struct rgb_lighting_t {
    rgb_strip_t strip;
    SemaphoreHandle_t strip_mutex;
    SemaphoreHandle_t task_exited_sem;

    // config
    const int8_t *map;
    uint8_t rows;
    uint8_t cols;

    gpio_num_t button_gpio;
    uint32_t button_debounce_ms;

    // state
    bool power_on;
    bool manual_override;
    rgb_lighting_mode_t mode;
    uint8_t brightness;
    uint8_t level; // 0..255, for audio-reactive modes
    rgb_lighting_color_t primary_color;

    fb_px_t *fb; // length = led_count
    fb_px_t *fb_tmp; // length = led_count, used by matrix shifting modes
    uint16_t led_count;

    // animation state
    int col;
    int phase;
    int chase_phase;
    int bounce_pos;
    int bounce_dir;
    uint8_t hue;
    uint8_t breathe;
    int breathe_dir;
    uint8_t *fire_heat; // length = led_count

    // task + button queue
    TaskHandle_t task;
    volatile bool running;
    uint32_t tick_ms;
    QueueHandle_t btn_queue;
    int64_t last_press_us;
};

static inline uint8_t u8_clamp_add(uint8_t a, uint8_t b) {
    uint16_t s = (uint16_t)a + (uint16_t)b;
    return (s > 255) ? 255 : (uint8_t)s;
}

static inline rgb_lighting_color_t rgb_add(rgb_lighting_color_t a, rgb_lighting_color_t b) {
    return (rgb_lighting_color_t){
        .r = u8_clamp_add(a.r, b.r),
        .g = u8_clamp_add(a.g, b.g),
        .b = u8_clamp_add(a.b, b.b),
    };
}

static inline rgb_lighting_color_t rgb_scale(rgb_lighting_color_t c, uint8_t scale_0_255) {
    return (rgb_lighting_color_t){
        .r = (uint8_t)(((uint16_t)c.r * scale_0_255) >> 8),
        .g = (uint8_t)(((uint16_t)c.g * scale_0_255) >> 8),
        .b = (uint8_t)(((uint16_t)c.b * scale_0_255) >> 8),
    };
}

static rgb_lighting_color_t wheel(uint8_t pos) {
    if (pos < 85) {
        return (rgb_lighting_color_t){ .r = (uint8_t)(pos * 3), .g = (uint8_t)(255 - pos * 3), .b = 0 };
    } else if (pos < 170) {
        pos -= 85;
        return (rgb_lighting_color_t){ .r = (uint8_t)(255 - pos * 3), .g = 0, .b = (uint8_t)(pos * 3) };
    } else {
        pos -= 170;
        return (rgb_lighting_color_t){ .r = 0, .g = (uint8_t)(pos * 3), .b = (uint8_t)(255 - pos * 3) };
    }
}

static void fb_decay(rgb_lighting_t *ctx, uint8_t decay_0_255) {
    for (uint16_t i = 0; i < ctx->led_count; i++) {
        ctx->fb[i].c = rgb_scale(ctx->fb[i].c, decay_0_255);
    }
}

static esp_err_t fb_flush(rgb_lighting_t *ctx) {
    if (!ctx || !ctx->strip_mutex) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(ctx->strip_mutex, portMAX_DELAY);
    esp_err_t err = ESP_OK;
    if (!ctx->power_on) {
        err = rgb_strip_clear(&ctx->strip);
        xSemaphoreGive(ctx->strip_mutex);
        return err;
    }
    for (uint16_t i = 0; i < ctx->led_count; i++) {
        rgb_lighting_color_t s = rgb_scale(ctx->fb[i].c, ctx->brightness);
        err = rgb_strip_set_pixel(&ctx->strip, i, (rgb_color_t){ .r = s.r, .g = s.g, .b = s.b });
        if (err != ESP_OK) {
            break;
        }
    }
    if (err == ESP_OK) {
        err = rgb_strip_refresh(&ctx->strip);
    }
    xSemaphoreGive(ctx->strip_mutex);
    return err;
}

static bool has_matrix(const rgb_lighting_t *ctx) {
    return ctx->map != NULL && ctx->rows > 0 && ctx->cols > 0;
}

static int8_t map_at(const rgb_lighting_t *ctx, uint8_t r, uint8_t c) {
    return ctx->map[(uint16_t)r * ctx->cols + c];
}

static void clear_state(rgb_lighting_t *ctx) {
    ctx->col = 0;
    ctx->phase = 0;
    ctx->chase_phase = 0;
    ctx->bounce_pos = 0;
    ctx->bounce_dir = 1;
    ctx->hue = 0;
    ctx->breathe = 0;
    ctx->breathe_dir = 1;
    if (ctx->fb) {
        memset(ctx->fb, 0, sizeof(*ctx->fb) * ctx->led_count);
    }
    if (ctx->fb_tmp) {
        memset(ctx->fb_tmp, 0, sizeof(*ctx->fb_tmp) * ctx->led_count);
    }
    if (ctx->fire_heat) {
        memset(ctx->fire_heat, 0, ctx->led_count);
    }
}

static void IRAM_ATTR btn_isr(void *arg) {
    rgb_lighting_t *ctx = (rgb_lighting_t *)arg;
    if (!ctx || !ctx->btn_queue) return;
    uint32_t gpio_num = (uint32_t)ctx->button_gpio;
    BaseType_t hp_task_woken = pdFALSE;
    xQueueSendFromISR(ctx->btn_queue, &gpio_num, &hp_task_woken);
    if (hp_task_woken) {
        portYIELD_FROM_ISR();
    }
}

static void handle_button(rgb_lighting_t *ctx) {
    if (!ctx->btn_queue) return;
    uint32_t gpio_num;
    while (xQueueReceive(ctx->btn_queue, &gpio_num, 0) == pdTRUE) {
        (void)gpio_num;
        int64_t now = esp_timer_get_time();
        int64_t debounce_us = (int64_t)(ctx->button_debounce_ms ? ctx->button_debounce_ms : 250) * 1000;
        if (now - ctx->last_press_us > debounce_us) {
            ctx->last_press_us = now;
            ctx->mode = (rgb_lighting_mode_t)((ctx->mode + 1) % RGB_LIGHTING_MODE_COUNT);
            ctx->manual_override = false;
            clear_state(ctx);
        }
    }
}

static void render_mode(rgb_lighting_t *ctx) {
    // mode tuning
    uint8_t decay = 220;

    // default palette for "matrix" effects (5 rows)
    const rgb_lighting_color_t row_colors5[5] = {
        { .r = 96, .g = 0,  .b = 0  },
        { .r = 0,  .g = 96, .b = 0  },
        { .r = 96, .g = 96, .b = 0  },
        { .r = 96, .g = 0,  .b = 48 },
        { .r = 0,  .g = 0,  .b = 96 },
    };

    switch (ctx->mode) {
        case RGB_LIGHTING_MODE_COMET_COLUMNS: {
            if (!has_matrix(ctx)) break;
            decay = 210;
            fb_decay(ctx, decay);
            uint8_t rows = ctx->rows;
            uint8_t col = (uint8_t)(ctx->col % ctx->cols);
            for (uint8_t r = 0; r < rows; r++) {
                int8_t idx = map_at(ctx, r, col);
                if (idx >= 0) {
                    rgb_lighting_color_t c = (r < 5) ? row_colors5[r] : wheel((uint8_t)(ctx->hue + r * 7));
                    ctx->fb[(uint16_t)idx].c = rgb_add(ctx->fb[(uint16_t)idx].c, c);
                }
            }
            ctx->col = (ctx->col + 1) % ctx->cols;
            break;
        }

        case RGB_LIGHTING_MODE_PUSH_STRIPES_UP: {
            if (!has_matrix(ctx)) break;
            // True matrix shift: move content upward by one row, then inject a new stripe at bottom.
            // This avoids the "looks like only one LED" issue from simply decaying + injecting.
            if (!ctx->fb_tmp) break;

            // copy current fb to tmp
            memcpy(ctx->fb_tmp, ctx->fb, sizeof(*ctx->fb_tmp) * ctx->led_count);

            // clear fb first (we'll rebuild matrix area)
            for (uint16_t i = 0; i < ctx->led_count; i++) {
                ctx->fb[i].c = rgb_scale(ctx->fb[i].c, 200); // keep some ambient trail for non-matrix pixels
            }

            // shift each mapped cell: dst(row,col) = src(row+1,col)
            for (uint8_t r = 0; r + 1 < ctx->rows; r++) {
                for (uint8_t c = 0; c < ctx->cols; c++) {
                    int8_t dst = map_at(ctx, r, c);
                    int8_t src = map_at(ctx, (uint8_t)(r + 1), c);
                    if (dst < 0 || src < 0) continue;
                    ctx->fb[(uint16_t)dst].c = rgb_scale(ctx->fb_tmp[(uint16_t)src].c, 240);
                }
            }

            // inject new stripe at bottom row
            uint8_t bottom = (uint8_t)(ctx->rows - 1);
            rgb_lighting_color_t inject = (ctx->phase < 5) ? row_colors5[ctx->phase] : wheel((uint8_t)(ctx->hue + ctx->phase * 17));
            ctx->phase = (ctx->phase + 1) % 5;
            inject = rgb_scale(inject, 220);
            for (uint8_t c = 0; c < ctx->cols; c++) {
                int8_t idx = map_at(ctx, bottom, c);
                if (idx >= 0) {
                    ctx->fb[(uint16_t)idx].c = rgb_add(ctx->fb[(uint16_t)idx].c, inject);
                }
            }
            break;
        }

        case RGB_LIGHTING_MODE_RAINBOW_FLOW: {
            for (uint16_t i = 0; i < ctx->led_count; i++) {
                ctx->fb[i].c = rgb_scale(wheel((uint8_t)(ctx->hue + i * 256 / ctx->led_count)), 160);
            }
            ctx->hue++;
            break;
        }

        case RGB_LIGHTING_MODE_THEATER_CHASE: {
            // Make it less "all bright": low background + sharp dots.
            decay = 160;
            fb_decay(ctx, decay);
            rgb_lighting_color_t c = rgb_scale(wheel(ctx->hue), 200);
            for (uint16_t i = 0; i < ctx->led_count; i++) {
                if (((i + ctx->chase_phase) % 3) == 0) {
                    ctx->fb[i].c = rgb_add(ctx->fb[i].c, c);
                }
            }
            ctx->chase_phase = (ctx->chase_phase + 1) % 3;
            ctx->hue += 3;
            break;
        }

        case RGB_LIGHTING_MODE_BREATHE: {
            // Use primary_color (user configurable). If primary_color is 0, fallback to wheel().
            rgb_lighting_color_t base = ctx->primary_color;
            if (base.r == 0 && base.g == 0 && base.b == 0) {
                base = wheel(ctx->hue);
            }
            uint8_t amp = ctx->breathe;
            uint8_t scale = (uint8_t)(32 + ((uint16_t)amp * 160 >> 8)); // 32..192
            rgb_lighting_color_t c = rgb_scale(base, scale);
            for (uint16_t i = 0; i < ctx->led_count; i++) {
                ctx->fb[i].c = c;
            }
            int nb = (int)ctx->breathe + ctx->breathe_dir * 4;
            if (nb >= 255) { nb = 255; ctx->breathe_dir = -1; ctx->hue++; }
            if (nb <= 0) { nb = 0; ctx->breathe_dir = 1; ctx->hue++; }
            ctx->breathe = (uint8_t)nb;
            break;
        }

        case RGB_LIGHTING_MODE_SPARKLE: {
            decay = 210;
            fb_decay(ctx, decay);
            for (int k = 0; k < 3; k++) {
                uint32_t r = esp_random();
                uint16_t idx = (uint16_t)(r % ctx->led_count);
                rgb_lighting_color_t c = rgb_scale(wheel((uint8_t)(r >> 24)), 220);
                ctx->fb[idx].c = rgb_add(ctx->fb[idx].c, c);
            }
            break;
        }

        case RGB_LIGHTING_MODE_BOUNCE: {
            decay = 205;
            fb_decay(ctx, decay);
            ctx->fb[(uint16_t)ctx->bounce_pos].c = rgb_add(ctx->fb[(uint16_t)ctx->bounce_pos].c, rgb_scale(wheel(ctx->hue), 220));
            ctx->bounce_pos += ctx->bounce_dir;
            if (ctx->bounce_pos <= 0) { ctx->bounce_pos = 0; ctx->bounce_dir = 1; }
            if (ctx->bounce_pos >= (int)ctx->led_count - 1) { ctx->bounce_pos = (int)ctx->led_count - 1; ctx->bounce_dir = -1; }
            ctx->hue += 2;
            break;
        }

        case RGB_LIGHTING_MODE_COMET_RAINBOW: {
            decay = 214;
            fb_decay(ctx, decay);
            ctx->fb[(uint16_t)ctx->bounce_pos].c = rgb_add(ctx->fb[(uint16_t)ctx->bounce_pos].c, rgb_scale(wheel(ctx->hue), 240));
            ctx->bounce_pos++;
            if (ctx->bounce_pos >= (int)ctx->led_count) ctx->bounce_pos = 0;
            ctx->hue += 3;
            break;
        }

        case RGB_LIGHTING_MODE_FIRE: {
            if (!ctx->fire_heat) break;
            for (uint16_t i = 0; i < ctx->led_count; i++) {
                uint8_t cooldown = (uint8_t)(esp_random() % 18);
                ctx->fire_heat[i] = (ctx->fire_heat[i] > cooldown) ? (uint8_t)(ctx->fire_heat[i] - cooldown) : 0;
            }
            for (int k = (int)ctx->led_count - 1; k >= 2; k--) {
                ctx->fire_heat[k] = (uint8_t)(((uint16_t)ctx->fire_heat[k - 1] + (uint16_t)ctx->fire_heat[k - 2] + (uint16_t)ctx->fire_heat[k - 2]) / 3);
            }
            if ((esp_random() & 0xFF) < 120) {
                int y = (int)(esp_random() % 4);
                uint8_t add = (uint8_t)(160 + (esp_random() % 96));
                ctx->fire_heat[y] = u8_clamp_add(ctx->fire_heat[y], add);
            }
            for (uint16_t i = 0; i < ctx->led_count; i++) {
                uint8_t t = ctx->fire_heat[i];
                rgb_lighting_color_t c;
                if (t < 85) {
                    c = (rgb_lighting_color_t){ .r = (uint8_t)(t * 3), .g = 0, .b = 0 };
                } else if (t < 170) {
                    uint8_t tt = (uint8_t)(t - 85);
                    c = (rgb_lighting_color_t){ .r = 255, .g = (uint8_t)(tt * 3), .b = 0 };
                } else {
                    uint8_t tt = (uint8_t)(t - 170);
                    c = (rgb_lighting_color_t){ .r = 255, .g = 255, .b = (uint8_t)(tt * 3) };
                }
                ctx->fb[i].c = rgb_scale(c, 180);
            }
            break;
        }

        case RGB_LIGHTING_MODE_LARSON: {
            decay = 210;
            fb_decay(ctx, decay);
            // Move a bright dot back/forth (classic scanner) with hue drift.
            ctx->fb[(uint16_t)ctx->bounce_pos].c = rgb_add(ctx->fb[(uint16_t)ctx->bounce_pos].c, rgb_scale(wheel(ctx->hue), 255));
            ctx->bounce_pos += ctx->bounce_dir;
            if (ctx->bounce_pos <= 0) { ctx->bounce_pos = 0; ctx->bounce_dir = 1; }
            if (ctx->bounce_pos >= (int)ctx->led_count - 1) { ctx->bounce_pos = (int)ctx->led_count - 1; ctx->bounce_dir = -1; }
            ctx->hue += 1;
            break;
        }

        case RGB_LIGHTING_MODE_CONFETTI: {
            decay = 220;
            fb_decay(ctx, decay);
            // Sprinkle more when level is higher.
            uint8_t count = (uint8_t)(1 + (ctx->level >> 6)); // 1..4
            for (uint8_t k = 0; k < count; k++) {
                uint32_t r = esp_random();
                uint16_t idx = (uint16_t)(r % ctx->led_count);
                rgb_lighting_color_t c = rgb_scale(wheel((uint8_t)(r >> 24)), (uint8_t)(160 + (ctx->level >> 1)));
                ctx->fb[idx].c = rgb_add(ctx->fb[idx].c, c);
            }
            break;
        }

        case RGB_LIGHTING_MODE_BEAT_PULSE: {
            // Whole-strip pulse based on level (great for a simple envelope follower).
            rgb_lighting_color_t base = wheel(ctx->hue);
            uint8_t scale = (uint8_t)(16 + ((uint16_t)ctx->level * 240 >> 8)); // 16..255
            rgb_lighting_color_t c = rgb_scale(base, scale);
            for (uint16_t i = 0; i < ctx->led_count; i++) {
                ctx->fb[i].c = c;
            }
            ctx->hue += 2;
            break;
        }

        default:
            break;
    }
}

esp_err_t rgb_lighting_tick(rgb_lighting_t *ctx) {
    if (!ctx) return ESP_ERR_INVALID_ARG;

    handle_button(ctx);

    if (ctx->manual_override) {
        return fb_flush(ctx);
    }

    if (!ctx->power_on) {
        return fb_flush(ctx);
    }

    render_mode(ctx);
    return fb_flush(ctx);
}

static void lighting_task(void *arg) {
    rgb_lighting_t *ctx = (rgb_lighting_t *)arg;
    while (ctx && ctx->running) {
        rgb_lighting_tick(ctx);
        vTaskDelay(pdMS_TO_TICKS(ctx->tick_ms ? ctx->tick_ms : 20));
    }
    if (ctx && ctx->task_exited_sem) {
        xSemaphoreGive(ctx->task_exited_sem);
    }
    vTaskDelete(NULL);
}

esp_err_t rgb_lighting_start(rgb_lighting_t *ctx, uint32_t tick_ms, int task_prio, uint32_t task_stack) {
    if (!ctx) return ESP_ERR_INVALID_ARG;
    if (ctx->running) return ESP_ERR_INVALID_STATE;
    ctx->tick_ms = (tick_ms == 0) ? 20 : tick_ms;
    uint32_t stack = (task_stack == 0) ? 4096 : task_stack;
    int prio = (task_prio == 0) ? 5 : task_prio;
    ctx->running = true;
    TaskHandle_t handle = NULL;
    if (xTaskCreate(lighting_task, "rgb_lighting", stack, ctx, prio, &handle) != pdPASS) {
        ctx->running = false;
        return ESP_ERR_NO_MEM;
    }
    ctx->task = handle;
    return ESP_OK;
}

esp_err_t rgb_lighting_stop(rgb_lighting_t *ctx) {
    if (!ctx) return ESP_ERR_INVALID_ARG;
    ctx->running = false;
    if (ctx->task != NULL && ctx->task_exited_sem != NULL) {
        if (xSemaphoreTake(ctx->task_exited_sem, pdMS_TO_TICKS(5000)) != pdTRUE) {
            ESP_LOGW(TAG, "lighting task exit timeout (strip may still be in use)");
        }
        ctx->task = NULL;
    }
    return ESP_OK;
}

esp_err_t rgb_lighting_init(rgb_lighting_t **out, const rgb_lighting_config_t *cfg) {
    if (!out || !cfg) return ESP_ERR_INVALID_ARG;
    if (cfg->led_count == 0) return ESP_ERR_INVALID_ARG;

    rgb_lighting_t *ctx = (rgb_lighting_t *)heap_caps_calloc(1, sizeof(rgb_lighting_t), MALLOC_CAP_DEFAULT);
    if (!ctx) return ESP_ERR_NO_MEM;

    ctx->led_count = cfg->led_count;
    ctx->map = cfg->map;
    ctx->rows = cfg->rows;
    ctx->cols = cfg->cols;
    ctx->button_gpio = cfg->button_gpio;
    ctx->button_debounce_ms = cfg->button_debounce_ms ? cfg->button_debounce_ms : 250;
    ctx->power_on = true;
    ctx->manual_override = false;
    ctx->brightness = cfg->brightness ? cfg->brightness : 96;
    ctx->level = 0;
    ctx->primary_color = (rgb_lighting_color_t){ .r = 0, .g = 96, .b = 0 }; // default green
    ctx->mode = (cfg->start_mode < RGB_LIGHTING_MODE_COUNT) ? cfg->start_mode : RGB_LIGHTING_MODE_PUSH_STRIPES_UP;

    ctx->fb = (fb_px_t *)heap_caps_calloc(ctx->led_count, sizeof(fb_px_t), rgb_fb_heap_caps());
    if (!ctx->fb) {
        ctx->fb = (fb_px_t *)heap_caps_calloc(ctx->led_count, sizeof(fb_px_t), MALLOC_CAP_DEFAULT);
    }
    if (!ctx->fb) {
        heap_caps_free(ctx);
        return ESP_ERR_NO_MEM;
    }

    ctx->fb_tmp = (fb_px_t *)heap_caps_calloc(ctx->led_count, sizeof(fb_px_t), rgb_fb_heap_caps());
    if (!ctx->fb_tmp) {
        ctx->fb_tmp = (fb_px_t *)heap_caps_calloc(ctx->led_count, sizeof(fb_px_t), MALLOC_CAP_DEFAULT);
    }
    if (!ctx->fb_tmp) {
        heap_caps_free(ctx->fb);
        heap_caps_free(ctx);
        return ESP_ERR_NO_MEM;
    }

    ctx->fire_heat = (uint8_t *)heap_caps_calloc(ctx->led_count, sizeof(uint8_t), rgb_fb_heap_caps());
    if (!ctx->fire_heat) {
        ctx->fire_heat = (uint8_t *)heap_caps_calloc(ctx->led_count, sizeof(uint8_t), MALLOC_CAP_DEFAULT);
    }
    if (!ctx->fire_heat) {
        heap_caps_free(ctx->fb_tmp);
        heap_caps_free(ctx->fb);
        heap_caps_free(ctx);
        return ESP_ERR_NO_MEM;
    }

    ctx->strip_mutex = xSemaphoreCreateMutex();
    ctx->task_exited_sem = xSemaphoreCreateBinary();
    if (ctx->strip_mutex == NULL || ctx->task_exited_sem == NULL) {
        if (ctx->strip_mutex) {
            vSemaphoreDelete(ctx->strip_mutex);
            ctx->strip_mutex = NULL;
        }
        if (ctx->task_exited_sem) {
            vSemaphoreDelete(ctx->task_exited_sem);
            ctx->task_exited_sem = NULL;
        }
        heap_caps_free(ctx->fire_heat);
        heap_caps_free(ctx->fb_tmp);
        heap_caps_free(ctx->fb);
        heap_caps_free(ctx);
        return ESP_ERR_NO_MEM;
    }

    xSemaphoreTake(ctx->strip_mutex, portMAX_DELAY);
    esp_err_t err = rgb_strip_init(&ctx->strip, cfg->data_gpio, cfg->led_count);
    xSemaphoreGive(ctx->strip_mutex);
    if (err != ESP_OK) {
        vSemaphoreDelete(ctx->strip_mutex);
        ctx->strip_mutex = NULL;
        vSemaphoreDelete(ctx->task_exited_sem);
        ctx->task_exited_sem = NULL;
        heap_caps_free(ctx->fire_heat);
        heap_caps_free(ctx->fb_tmp);
        heap_caps_free(ctx->fb);
        heap_caps_free(ctx);
        return err;
    }

    if (ctx->button_gpio != GPIO_NUM_NC) {
        ctx->btn_queue = xQueueCreate(8, sizeof(uint32_t));
        gpio_config_t io_conf = {
            .pin_bit_mask = 1ULL << ctx->button_gpio,
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_ENABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_NEGEDGE,
        };
        ESP_ERROR_CHECK(gpio_config(&io_conf));
        esp_err_t isr_err = gpio_install_isr_service(0);
        if (isr_err != ESP_OK && isr_err != ESP_ERR_INVALID_STATE) {
            ESP_ERROR_CHECK(isr_err);
        }
        ESP_ERROR_CHECK(gpio_isr_handler_add(ctx->button_gpio, btn_isr, ctx));
    }

    clear_state(ctx);
    *out = ctx;
    return ESP_OK;
}

esp_err_t rgb_lighting_deinit(rgb_lighting_t *ctx) {
    if (!ctx) return ESP_ERR_INVALID_ARG;
    rgb_lighting_stop(ctx);
    if (ctx->button_gpio != GPIO_NUM_NC) {
        gpio_isr_handler_remove(ctx->button_gpio);
    }
    if (ctx->strip_mutex != NULL) {
        xSemaphoreTake(ctx->strip_mutex, portMAX_DELAY);
        rgb_strip_clear(&ctx->strip);
        rgb_strip_deinit(&ctx->strip);
        xSemaphoreGive(ctx->strip_mutex);
        vSemaphoreDelete(ctx->strip_mutex);
        ctx->strip_mutex = NULL;
    } else {
        rgb_strip_deinit(&ctx->strip);
    }
    if (ctx->task_exited_sem != NULL) {
        vSemaphoreDelete(ctx->task_exited_sem);
        ctx->task_exited_sem = NULL;
    }
    if (ctx->btn_queue) vQueueDelete(ctx->btn_queue);
    if (ctx->fb_tmp) heap_caps_free(ctx->fb_tmp);
    if (ctx->fb) heap_caps_free(ctx->fb);
    if (ctx->fire_heat) heap_caps_free(ctx->fire_heat);
    heap_caps_free(ctx);
    return ESP_OK;
}

esp_err_t rgb_lighting_set_power(rgb_lighting_t *ctx, bool on) {
    if (!ctx) return ESP_ERR_INVALID_ARG;
    if (ctx->strip_mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(ctx->strip_mutex, portMAX_DELAY);
    ctx->power_on = on;
    esp_err_t err = ESP_OK;
    if (!on) {
        for (uint16_t i = 0; i < ctx->led_count; i++) {
            ctx->fb[i].c = (rgb_lighting_color_t){0};
        }
        err = rgb_strip_clear(&ctx->strip);
    }
    xSemaphoreGive(ctx->strip_mutex);
    return err;
}

bool rgb_lighting_get_power(rgb_lighting_t *ctx) {
    return ctx ? ctx->power_on : false;
}

esp_err_t rgb_lighting_set_brightness(rgb_lighting_t *ctx, uint8_t brightness_0_255) {
    if (!ctx) return ESP_ERR_INVALID_ARG;
    ctx->brightness = brightness_0_255;
    return ESP_OK;
}

uint8_t rgb_lighting_get_brightness(rgb_lighting_t *ctx) {
    return ctx ? ctx->brightness : 0;
}

esp_err_t rgb_lighting_set_primary_color(rgb_lighting_t *ctx, rgb_lighting_color_t c) {
    if (!ctx) return ESP_ERR_INVALID_ARG;
    ctx->primary_color = c;
    return ESP_OK;
}

rgb_lighting_color_t rgb_lighting_get_primary_color(rgb_lighting_t *ctx) {
    return ctx ? ctx->primary_color : (rgb_lighting_color_t){0};
}

esp_err_t rgb_lighting_set_level(rgb_lighting_t *ctx, uint8_t level_0_255) {
    if (!ctx) return ESP_ERR_INVALID_ARG;
    ctx->level = level_0_255;
    return ESP_OK;
}

uint8_t rgb_lighting_get_level(rgb_lighting_t *ctx) {
    return ctx ? ctx->level : 0;
}

esp_err_t rgb_lighting_set_pixel(rgb_lighting_t *ctx, uint16_t index, rgb_lighting_color_t c) {
    if (!ctx) return ESP_ERR_INVALID_ARG;
    if (index >= ctx->led_count) return ESP_ERR_INVALID_ARG;
    ctx->manual_override = true;
    ctx->fb[index].c = c;
    return ESP_OK;
}

esp_err_t rgb_lighting_set_all(rgb_lighting_t *ctx, rgb_lighting_color_t c) {
    if (!ctx) return ESP_ERR_INVALID_ARG;
    ctx->manual_override = true;
    for (uint16_t i = 0; i < ctx->led_count; i++) {
        ctx->fb[i].c = c;
    }
    return ESP_OK;
}

esp_err_t rgb_lighting_clear(rgb_lighting_t *ctx) {
    if (!ctx) return ESP_ERR_INVALID_ARG;
    ctx->manual_override = true;
    for (uint16_t i = 0; i < ctx->led_count; i++) {
        ctx->fb[i].c = (rgb_lighting_color_t){0};
    }
    return ESP_OK;
}

esp_err_t rgb_lighting_show(rgb_lighting_t *ctx) {
    if (!ctx) return ESP_ERR_INVALID_ARG;
    return fb_flush(ctx);
}

esp_err_t rgb_lighting_set_mode(rgb_lighting_t *ctx, rgb_lighting_mode_t mode) {
    if (!ctx) return ESP_ERR_INVALID_ARG;
    if (mode >= RGB_LIGHTING_MODE_COUNT) return ESP_ERR_INVALID_ARG;
    ctx->mode = mode;
    ctx->manual_override = false;
    clear_state(ctx);
    return ESP_OK;
}

rgb_lighting_mode_t rgb_lighting_get_mode(rgb_lighting_t *ctx) {
    return ctx ? ctx->mode : RGB_LIGHTING_MODE_COUNT;
}

esp_err_t rgb_lighting_next_mode(rgb_lighting_t *ctx) {
    if (!ctx) return ESP_ERR_INVALID_ARG;
    return rgb_lighting_set_mode(ctx, (rgb_lighting_mode_t)((ctx->mode + 1) % RGB_LIGHTING_MODE_COUNT));
}

bool rgb_lighting_get_manual_override(rgb_lighting_t *ctx) {
    return ctx ? ctx->manual_override : false;
}

bool rgb_lighting_get_manual_solid_sample(rgb_lighting_t *ctx, rgb_lighting_color_t *out) {
    if (!ctx || !out) {
        return false;
    }
    if (!ctx->manual_override || ctx->led_count == 0) {
        return false;
    }
    *out = ctx->fb[0].c;
    return true;
}

