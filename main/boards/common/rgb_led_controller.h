#ifndef __RGB_LED_CONTROLLER_H__
#define __RGB_LED_CONTROLLER_H__

#include "mcp_server.h"
#include <driver/gpio.h>
#include <mutex>

// RGB LED 控制器：只做「逻辑状态 + MCP 接口」，真正的灯效由 RgbLightingLed/rgb_lighting 驱动。
class RgbLedController {
public:
    explicit RgbLedController(gpio_num_t gpio);
    ~RgbLedController();

private:
    void ApplyLed();
    bool ParseColorName(const std::string& name, uint8_t& r, uint8_t& g, uint8_t& b);

    gpio_num_t gpio_ = GPIO_NUM_NC;
    bool power_ = false;
    uint8_t r_ = 0, g_ = 0, b_ = 0;
    uint8_t brightness_ = 100;  // 亮度百分比，0-100
    std::mutex mutex_;
};

#endif // __RGB_LED_CONTROLLER_H__
