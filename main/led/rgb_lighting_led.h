#pragma once

#include "led/led.h"
#include "rgb_lighting.h"

#include <driver/gpio.h>
#include <esp_err.h>
#include <stdint.h>

class RgbLightingLed : public Led {
public:
    RgbLightingLed(gpio_num_t data_gpio, uint16_t led_count);
    ~RgbLightingLed() override;

    void OnStateChanged() override;

    // High-level controls (thread-safe enough for current usage pattern)
    void SetPower(bool on);
    bool GetPower() const;
    void SetBrightnessPercent(uint8_t percent_0_100);
    uint8_t GetBrightnessPercent() const;

    void SetMode(rgb_lighting_mode_t mode);
    rgb_lighting_mode_t GetMode() const;
    void NextMode();

    void SetPrimaryColor(uint8_t r, uint8_t g, uint8_t b);
    // For audio-reactive modes (e.g. BEAT_PULSE / CONFETTI).
    // Range: 0..255 (0 = silence, 255 = max).
    void SetLevel(uint8_t level_0_255);
    // Default/static mode: set all pixels to one color (no animation).
    void SetSolidColor(uint8_t r, uint8_t g, uint8_t b);
    void Clear();

    /** True when strip holds a static buffer (SetSolidColor/set_all); animated mode is frozen until SetMode/NextMode. */
    bool IsManualOverride() const;
    /** If strip is in manual solid mode, returns first LED RGB for UI hue sync. */
    bool TryGetManualSolidSample(uint8_t* r, uint8_t* g, uint8_t* b) const;

private:
    rgb_lighting_t* fx_ = nullptr;
    uint8_t brightness_percent_ = 40; // default ~ 102/255
    // Optional matrix mapping used by some audio-reactive modes (e.g. matrix-style effects).
    // For now we map a 1D strip into a rows x 1 "matrix".
    int8_t* map_ = nullptr;
};

