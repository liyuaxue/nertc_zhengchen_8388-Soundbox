#include "chsc6x_esp_platform.h"

#include <string.h>
#include <esp_log.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

static const char* TAG = "CHSC6X_ESP";

static chsc6x_esp_ctx_t s_ctx = {
    .i2c_bus = NULL,
    .int_gpio = GPIO_NUM_NC,
    .rst_gpio = GPIO_NUM_NC,
    .i2c_addr_7bit = CHSC6X_I2C_ADDR_7BIT,
};

static i2c_master_dev_handle_t s_dev = NULL;
static uint16_t s_addr_7bit = CHSC6X_I2C_ADDR_7BIT;
static SemaphoreHandle_t s_i2c_mutex = NULL;

void chsc6x_esp_init_ctx(const chsc6x_esp_ctx_t* ctx) {
    if (!ctx) {
        return;
    }
    s_ctx = *ctx;

    if (s_i2c_mutex == NULL) {
        s_i2c_mutex = xSemaphoreCreateMutex();
    }

    // 自动建立 device handle（允许失败，不要影响系统启动）
    (void)chsc6x_esp_open();
}

static void chsc6x_delay_ms(int ms) {
    if (ms <= 0) {
        return;
    }
    vTaskDelay(pdMS_TO_TICKS(ms));
}

static esp_err_t chsc6x_try_addr(uint16_t addr_7bit) {
    if (!s_ctx.i2c_bus) {
        return ESP_ERR_INVALID_STATE;
    }
    // probe 只做 ACK 检测
    return i2c_master_probe(s_ctx.i2c_bus, addr_7bit, 50);
}

esp_err_t chsc6x_esp_open(void) {
    if (!s_ctx.i2c_bus) {
        return ESP_ERR_INVALID_STATE;
    }

    // 已经打开就直接返回
    if (s_dev != NULL) {
        return ESP_OK;
    }

    // 参考驱动里 CHSC6X_I2C_ID 标注为 8bit(0x5c)，在 IDF 里需要 7bit。
    // 因此这里自动探测：优先用板级传入配置值，失败再尝试 addr>>1。
    const uint16_t a1 = (uint16_t)(s_ctx.i2c_addr_7bit ? s_ctx.i2c_addr_7bit : CHSC6X_I2C_ADDR_7BIT);
    const uint16_t a2 = (a1 >> 1);
    esp_err_t p1 = chsc6x_try_addr(a1);
    esp_err_t p2 = (a2 > 0 && a2 < 0x80) ? chsc6x_try_addr(a2) : ESP_FAIL;
    if (p1 == ESP_OK) {
        s_addr_7bit = a1;
    } else if (p2 == ESP_OK) {
        s_addr_7bit = a2;
        ESP_LOGW(TAG, "I2C addr seems 8-bit in config, using 7-bit=0x%02X (from 0x%02X>>1)", (int)s_addr_7bit, (int)a1);
    } else {
        ESP_LOGW(TAG, "I2C probe failed at 0x%02X and 0x%02X", (int)a1, (int)a2);
        return p1 != ESP_OK ? p1 : p2;
    }

    i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = s_addr_7bit,
        .scl_speed_hz = 400000,
        .scl_wait_us = 0,
        .flags = {
            .disable_ack_check = 0,
        },
    };
    esp_err_t err = i2c_master_bus_add_device(s_ctx.i2c_bus, &cfg, &s_dev);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "add device failed: %s", esp_err_to_name(err));
        s_dev = NULL;
        return err;
    }
    ESP_LOGI(TAG, "CHSC6X device opened at 0x%02X", (int)s_addr_7bit);
    return ESP_OK;
}

void chsc6x_esp_reset(chsc6x_reset_mode_t mode) {
    if (s_ctx.rst_gpio == GPIO_NUM_NC) {
        // 有些板子 RST 未接出，直接延时即可
        if (mode == CHSC6X_RESET_HW_ACTIVE) {
            chsc6x_delay_ms(2);
        } else if (mode == CHSC6X_RESET_HW_CMD) {
            chsc6x_delay_ms(30);
        }
        return;
    }

    gpio_set_direction(s_ctx.rst_gpio, GPIO_MODE_OUTPUT);
    gpio_set_level(s_ctx.rst_gpio, 0);
    chsc6x_delay_ms(20);
    gpio_set_level(s_ctx.rst_gpio, 1);

    if (mode == CHSC6X_RESET_HW_ACTIVE) {
        chsc6x_delay_ms(2);
    } else if (mode == CHSC6X_RESET_HW_CMD) {
        chsc6x_delay_ms(30);
    }
}

static esp_err_t chsc6x_i2c_read(uint8_t reg, uint8_t* data, size_t len) {
    if (!data || len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = chsc6x_esp_open();
    if (err != ESP_OK) {
        return err;
    }
    if (s_dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    if (s_i2c_mutex) {
        xSemaphoreTake(s_i2c_mutex, pdMS_TO_TICKS(50));
    }

    // 有些芯片在电源/初始化阶段容易 NACK，做一次快速重试
    for (int attempt = 0; attempt < 2; ++attempt) {
        err = i2c_master_transmit(s_dev, &reg, 1, 200);
        if (err == ESP_OK) {
            err = i2c_master_receive(s_dev, data, len, 200);
        }
        if (err == ESP_OK) {
            break;
        }
        chsc6x_delay_ms(2);
    }

    if (s_i2c_mutex) {
        xSemaphoreGive(s_i2c_mutex);
    }
    return err;
}

esp_err_t chsc6x_esp_read_frame(chsc6x_frame_t* frame) {
    if (!frame) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(frame, 0, sizeof(*frame));

    // 参考原厂协议：从 0x00 连续读取至少 16 字节
    uint8_t buf[24] = {0};
    esp_err_t err = chsc6x_i2c_read(0x00, buf, 16);
    if (err != ESP_OK) {
        // 避免刷屏：只在状态变化时输出错误
        static esp_err_t s_last_err = ESP_OK;
        if (s_last_err != err) {
            s_last_err = err;
            ESP_LOGE(TAG, "read frame failed: %s", esp_err_to_name(err));
        }
        return err;
    }

    uint8_t point_num = buf[2] & 0x07;

    // 过滤掉全 0 或全 0xFF 的无效帧：当作“当前没有有效触摸数据”，不算硬错误
    if ((buf[2] == 0 && buf[3] == 0 && buf[4] == 0 && buf[6] == 0) ||
        (buf[2] == 0xFF && buf[3] == 0xFF && buf[4] == 0xFF && buf[6] == 0xFF)) {
        frame->point_num = 0;
        return ESP_OK;
    }

    if (point_num == 0) {
        // 所有点已抬起
        frame->point_num = 0;
        return ESP_OK;
    }

    if (point_num > CHSC6X_MAX_POINTS_NUM) {
        point_num = CHSC6X_MAX_POINTS_NUM;
    }

    frame->point_num = point_num;
    for (uint8_t i = 0; i < point_num; ++i) {
        uint8_t base = 6 * i + 3;
        uint8_t state = buf[base] & 0xC0;
        if (state == 0xC0) {
            // slot empty
            continue;
        }
        chsc6x_point_t* p = &frame->points[i];
        p->x = (uint16_t)(buf[base] & 0x0F) << 8 | buf[base + 1];
        p->y = (uint16_t)(buf[base + 2] & 0x0F) << 8 | buf[base + 3];
        p->flag = buf[base] >> 4;
        p->id = buf[base + 2] >> 4;
    }

    return ESP_OK;
}

