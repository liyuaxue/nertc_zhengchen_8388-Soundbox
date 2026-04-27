#include "dah11_sensor.h"

#include <esp_log.h>
#include <driver/gpio.h>
#include <esp_timer.h>
#include <esp_log_level.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <dht.h>

#include "config.h"
#include "mcp_server.h"

static const char* TAG_DAH11 = "DHT11";

// 简单的 DAH11/DHT11 单总线读取实现（阻塞式，约 5ms 内完成一次读取）

static inline void delay_us(uint32_t us)
{
    int64_t start = esp_timer_get_time();
    while ((esp_timer_get_time() - start) < us) {
        // busy wait
    }
}

static bool dah11_read_raw(uint8_t data[5])
{
    gpio_config_t io_conf = {};
    io_conf.intr_type = GPIO_INTR_DISABLE;
    io_conf.mode = GPIO_MODE_OUTPUT;
    io_conf.pin_bit_mask = 1ULL << DAH11_DATA_GPIO;
    io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io_conf.pull_up_en = GPIO_PULLUP_DISABLE;
    gpio_config(&io_conf);

    // 主机拉低至少 18ms，启动信号
    gpio_set_level(DAH11_DATA_GPIO, 0);
    delay_us(20 * 1000);

    // 拉高 20-40us
    gpio_set_level(DAH11_DATA_GPIO, 1);
    delay_us(40);

    // 切换为输入，等待传感器响应
    io_conf.mode = GPIO_MODE_INPUT;
    io_conf.pull_up_en = GPIO_PULLUP_ENABLE;
    gpio_config(&io_conf);

    uint32_t timeout_us = 200;
    int64_t start = esp_timer_get_time();
    // 等待传感器拉低
    while (gpio_get_level(DAH11_DATA_GPIO) == 1) {
        if (esp_timer_get_time() - start > timeout_us) {
            ESP_LOGW(TAG_DAH11, "No response (wait low)");
            return false;
        }
    }
    // 传感器低电平 80us
    start = esp_timer_get_time();
    while (gpio_get_level(DAH11_DATA_GPIO) == 0) {
        if (esp_timer_get_time() - start > 200) {
            ESP_LOGW(TAG_DAH11, "Response low too long");
            return false;
        }
    }
    // 传感器高电平 80us
    start = esp_timer_get_time();
    while (gpio_get_level(DAH11_DATA_GPIO) == 1) {
        if (esp_timer_get_time() - start > 200) {
            ESP_LOGW(TAG_DAH11, "Response high too long");
            return false;
        }
    }

    // 开始读取 40bit 数据
    for (int i = 0; i < 5; ++i) {
        data[i] = 0;
    }

    for (int i = 0; i < 40; ++i) {
        // 每一位先等低电平
        start = esp_timer_get_time();
        while (gpio_get_level(DAH11_DATA_GPIO) == 0) {
            if (esp_timer_get_time() - start > 200) {
                ESP_LOGW(TAG_DAH11, "Bit %d wait low timeout", i);
                return false;
            }
        }
        // 然后测高电平时间，>70us 表示 1，约 26-28us 表示 0
        start = esp_timer_get_time();
        while (gpio_get_level(DAH11_DATA_GPIO) == 1) {
            if (esp_timer_get_time() - start > 150) {
                break;
            }
        }
        int64_t high_us = esp_timer_get_time() - start;
        uint8_t bit = (high_us > 50) ? 1 : 0;
        data[i / 8] <<= 1;
        data[i / 8] |= bit;
    }

    // 校验和
    uint8_t sum = data[0] + data[1] + data[2] + data[3];
    if (sum != data[4]) {
        ESP_LOGW(TAG_DAH11, "Checksum error: %u != %u", sum, data[4]);
        return false;
    }

    return true;
}

Dah11Sensor::Dah11Sensor()
{
    // 传感器断开时，底层 dht 组件会高频打印错误；这里统一静默，交由本模块按需打印一次。
    esp_log_level_set("dht", ESP_LOG_NONE);

    auto& mcp = McpServer::GetInstance();

    mcp.AddTool("self.sensor.temperature_humidity.get",
        "读取 DAH11 温湿度传感器当前数据。\n"
        "适用场景：用户询问当前温度、湿度，或需要根据环境温湿度做决策时调用。\n"
        "返回 JSON：{\"success\":true,\"temperature_c\":25,\"humidity_percent\":60} 或失败信息。",
        PropertyList(),
        [this](const PropertyList& properties) -> ReturnValue {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!has_valid_data_) {
                return std::string("{\"success\":false,\"error\":\"no_data\"}");
            }
            char buf[128];
            snprintf(buf, sizeof(buf),
                     "{\"success\":true,\"temperature_c\":%.1f,\"humidity_percent\":%.1f}",
                     last_temperature_c_, last_humidity_percent_);
            return std::string(buf);
        });

    // 启动后台任务，每 3 秒更新一次传感器数据
    xTaskCreate(
        [](void* arg) {
            static_cast<Dah11Sensor*>(arg)->UpdateLoop();
        },
        "dah11_update",
        2048,
        this,
        5,
        nullptr);
}

Dah11Sensor::~Dah11Sensor() = default;

bool Dah11Sensor::ReadOnce(float& temperature_c, float& humidity_percent)
{
    // 使用 esp-idf-lib/dht 库读取 DHT11，提高时序兼容性
    esp_err_t last_err = ESP_FAIL;
    for (int attempt = 0; attempt < 3; ++attempt) {
        esp_err_t ret = dht_read_float_data(DHT_TYPE_DHT11, DAH11_DATA_GPIO, &humidity_percent, &temperature_c);
        if (ret == ESP_OK) {
            if (read_error_reported_) {
                ESP_LOGI(TAG_DAH11, "DHT11 recovered: T=%.1fC, H=%.1f%%", temperature_c, humidity_percent);
                read_error_reported_ = false;
            }
            return true;
        }
        last_err = ret;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (!read_error_reported_) {
        ESP_LOGW(TAG_DAH11, "DHT11 read failed after retries, sensor may be disconnected (err=%d)", last_err);
        read_error_reported_ = true;
    }
    return false;
}

void Dah11Sensor::UpdateLoop()
{
    while (true) {
        float t = 0.0f;
        float h = 0.0f;
        bool ok = ReadOnce(t, h);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (ok) {
                last_temperature_c_ = t;
                last_humidity_percent_ = h;
                has_valid_data_ = true;
                ESP_LOGI(TAG_DAH11, "DHT11 value: T=%.1fC, H=%.1f%%", t, h);
            }
        }
        // 每 3 秒读取一次
        vTaskDelay(pdMS_TO_TICKS(30000));
    }
}

