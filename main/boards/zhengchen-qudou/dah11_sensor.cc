#include "dah11_sensor.h"

#include <esp_log.h>
#include <esp_timer.h>
#include <esp_log_level.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <dht.h>

#include "config.h"
#include "mcp_server.h"

static const char* TAG_DAH11 = "DHT11";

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

bool Dah11Sensor::GetCachedReading(float& temperature_c, float& humidity_percent) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!has_valid_data_) {
        return false;
    }
    temperature_c = last_temperature_c_;
    humidity_percent = last_humidity_percent_;
    return true;
}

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

