#include "rgb_led_controller.h"
#include <esp_log.h>
#include <cstring>
#include <algorithm>

#include "board.h"
#include "led/rgb_lighting_led.h"

#define RGB_DEFAULT_BRIGHTNESS 32

RgbLedController::RgbLedController(gpio_num_t gpio) : gpio_(gpio) {
    auto& mcp_server = McpServer::GetInstance();

    mcp_server.AddTool("self.rgb_led.get_state",
        "【灯光状态查询】当用户问“灯现在是什么颜色”“灯开着还是关着”时调用，返回 RGB 灯当前开关状态和颜色信息。",
        PropertyList(),
        [this](const PropertyList& properties) -> ReturnValue {
            std::lock_guard<std::mutex> lock(mutex_);
            const char* color_name = "off";
            if (r_ > 0 || g_ > 0 || b_ > 0) {
                if (r_ >= g_ && r_ >= b_) color_name = g_ >= b_ ? "yellow" : "red";
                else if (g_ >= r_ && g_ >= b_) color_name = r_ >= b_ ? "yellow" : (b_ >= r_ ? "cyan" : "green");
                else color_name = r_ >= g_ ? "magenta" : "blue";
            }
            char buf[128];
            snprintf(buf, sizeof(buf),
                "{\"power\":%s,\"color\":\"%s\",\"r\":%u,\"g\":%u,\"b\":%u,\"brightness\":%u}",
                power_ ? "true" : "false", color_name, r_, g_, b_, brightness_);
            return std::string(buf);
        });

    mcp_server.AddTool("self.rgb_led.turn_on",
        "【打开灯光】当用户说“开灯”“打开 RGB 灯”“把灯打开”“亮一点”这类指令时调用。\n"
        "如果此前没有设置过颜色，则自动使用明亮的白色。",
        PropertyList(),
        [this](const PropertyList& properties) -> ReturnValue {
            std::lock_guard<std::mutex> lock(mutex_);
            power_ = true;
            ApplyLed();
            return true;
        });

    mcp_server.AddTool("self.rgb_led.turn_off",
        "【关闭灯光】当用户说“关灯”“关闭 RGB 灯”“把灯关了”“熄灯”这类指令时调用，关闭所有 RGB 灯光。",
        PropertyList(),
        [this](const PropertyList& properties) -> ReturnValue {
            std::lock_guard<std::mutex> lock(mutex_);
            power_ = false;
            ApplyLed();
            return true;
        });

    mcp_server.AddTool("self.rgb_led.set_color",
        "【设置灯光颜色】当用户说“灯调成红色/绿色/蓝色/黄色/青色/品红/白色”“把灯关成黑的/关掉颜色”时调用。\n"
        "参数 color 可选：red, green, blue, yellow, cyan, magenta, white, off。",
        PropertyList({ Property("color", kPropertyTypeString) }),
        [this](const PropertyList& properties) -> ReturnValue {
            std::string name = properties["color"].value<std::string>();
            std::lock_guard<std::mutex> lock(mutex_);
            uint8_t r = 0, g = 0, b = 0;
            if (!ParseColorName(name, r, g, b)) {
                return std::string("{\"error\":\"unknown color: ") + name + "\"}";
            }
            r_ = r; g_ = g; b_ = b;
            power_ = (name != "off");
            ApplyLed();
            return true;
        });

    mcp_server.AddTool("self.rgb_led.set_brightness",
        "【设置灯光亮度】当用户说“灯亮一点”“灯暗一点”“调到 50% 亮度”这类指令时调用。\n"
        "参数 level：0～100，表示亮度百分比，0 为最暗，100 为最亮。",
        PropertyList(std::vector<Property>{ Property("level", kPropertyTypeInteger) }),
        [this](const PropertyList& properties) -> ReturnValue {
            int level = properties["level"].value<int>();
            if (level < 0) level = 0;
            if (level > 100) level = 100;
            std::lock_guard<std::mutex> lock(mutex_);
            brightness_ = static_cast<uint8_t>(level);
            ApplyLed();
            return true;
        });
}

RgbLedController::~RgbLedController() {
}

void RgbLedController::ApplyLed() {
    auto* led = dynamic_cast<RgbLightingLed*>(Board::GetInstance().GetLed());
    if (!led) {
        return;
    }
    if (power_ && brightness_ > 0) {
        // 如果从未设置过颜色（默认 0,0,0），给一个默认白色，避免“开灯”看不到效果
        if (r_ == 0 && g_ == 0 && b_ == 0) {
            r_ = RGB_DEFAULT_BRIGHTNESS;
            g_ = RGB_DEFAULT_BRIGHTNESS;
            b_ = RGB_DEFAULT_BRIGHTNESS;
        }
        float scale = brightness_ / 100.0f;
        uint8_t rr = static_cast<uint8_t>(std::clamp(r_ * scale, 0.0f, 255.0f));
        uint8_t gg = static_cast<uint8_t>(std::clamp(g_ * scale, 0.0f, 255.0f));
        uint8_t bb = static_cast<uint8_t>(std::clamp(b_ * scale, 0.0f, 255.0f));
        led->SetPower(true);
        led->SetBrightnessPercent(brightness_);
        led->SetPrimaryColor(rr, gg, bb);
        // Default mode: solid (all LEDs on with brightness percent).
        led->SetSolidColor(rr, gg, bb);
    } else {
        led->SetPower(false);
    }
}

bool RgbLedController::ParseColorName(const std::string& name, uint8_t& r, uint8_t& g, uint8_t& b) {
    uint8_t v = RGB_DEFAULT_BRIGHTNESS;
    if (name == "red")       { r = v; g = 0; b = 0; return true; }
    if (name == "green")     { r = 0; g = v; b = 0; return true; }
    if (name == "blue")      { r = 0; g = 0; b = v; return true; }
    if (name == "yellow")    { r = v; g = v; b = 0; return true; }
    if (name == "cyan")      { r = 0; g = v; b = v; return true; }
    if (name == "magenta")   { r = v; g = 0; b = v; return true; }
    if (name == "white")     { r = v; g = v; b = v; return true; }
    if (name == "off")       { r = 0; g = 0; b = 0; return true; }
    return false;
}
