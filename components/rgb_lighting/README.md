# rgb_lighting (ESP-IDF 组件)

一个可复用的 WS2812/NeoPixel RGB 灯效组件，支持：

- **单灯珠精确控制**（index 粒度）
- **整条/全灭/刷新**
- **全局亮度**（0..255）
- **多种动态模式**（彗星拖尾、上推色带、彩虹流动、跑马灯、呼吸、随机闪烁、弹跳、火焰、VU 音柱、KITT 扫描、彩屑、节奏脉冲等）
- 可选 **按键（active-low）切换模式**（含消抖）

## 接入方式

把整个目录 `components/rgb_lighting/` 复制到你的 ESP-IDF 工程的 `components/` 下即可。

本组件通过组件管理器依赖 `espressif/led_strip`（见 `idf_component.yml`），首次构建会自动拉取。

## 基本用法

1) 在你的 `main.c` 里包含头文件：

```c
#include "rgb_lighting.h"
```

2) 初始化并启动后台任务（推荐）：

```c
static const int8_t map5x11[5 * 11] = {
    0,  1,  2,  3,  4,  5,  6,  7,  8,  9,  10,
    18, 17, 16, 15, -1, -1, -1, 14, 13, 12, 11,
    19, 20, 21, 22, -1, -1, -1, 23, 24, 25, 26,
    34, 33, 32, 31, -1, -1, -1, 30, 29, 28, 27,
    35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45,
};

rgb_lighting_t *fx = NULL;
rgb_lighting_config_t cfg = {
    .data_gpio = GPIO_NUM_48,
    .led_count = 46,
    .map = map5x11,
    .rows = 5,
    .cols = 11,
    .button_gpio = GPIO_NUM_11,   // BOOT 键；不需要就填 GPIO_NUM_NC
    .brightness = 96,
    .start_mode = RGB_LIGHTING_MODE_PUSH_STRIPES_UP,
};

ESP_ERROR_CHECK(rgb_lighting_init(&fx, &cfg));
ESP_ERROR_CHECK(rgb_lighting_start(fx, /*tick_ms*/ 20, /*prio*/ 5, /*stack*/ 4096));
```

> 不想用后台任务也可以：不调用 `rgb_lighting_start()`，自己在循环里定期调用 `rgb_lighting_tick(fx)`。

## 控制 API（常用）

- **切换模式**
  - `rgb_lighting_set_mode(fx, RGB_LIGHTING_MODE_...)`
  - `rgb_lighting_next_mode(fx)`
- **开关灯**
  - `rgb_lighting_set_power(fx, true/false)`
- **亮度**
  - `rgb_lighting_set_brightness(fx, 0..255)`
- **输入音量/强度（可选）**
  - `rgb_lighting_set_level(fx, 0..255)`
- **设置主颜色（可选）**
  - `rgb_lighting_set_primary_color(fx, (rgb_lighting_color_t){r,g,b});`
- **单灯珠精确控制**
  - `rgb_lighting_set_pixel(fx, index, (rgb_lighting_color_t){r,g,b});`
  - `rgb_lighting_show(fx);`

注意：调用 `set_pixel/set_all/clear` 会进入 **手动模式**（manual override），此时动画暂停；想恢复动画请调用 `rgb_lighting_set_mode()` 或 `rgb_lighting_next_mode()`。

## 模式列表

- `RGB_LIGHTING_MODE_COMET_COLUMNS`：矩阵列彗星（需要 map）
- `RGB_LIGHTING_MODE_PUSH_STRIPES_UP`：水平色带向上推（需要 map）
- `RGB_LIGHTING_MODE_RAINBOW_FLOW`：彩虹流动（1D）
- `RGB_LIGHTING_MODE_THEATER_CHASE`：跑马灯（1D）
- `RGB_LIGHTING_MODE_BREATHE`：呼吸（1D）
- `RGB_LIGHTING_MODE_SPARKLE`：随机闪烁（1D）
- `RGB_LIGHTING_MODE_BOUNCE`：弹跳点（1D）
- `RGB_LIGHTING_MODE_COMET_RAINBOW`：彩虹彗星（1D）
- `RGB_LIGHTING_MODE_FIRE`：火焰（1D）
- `RGB_LIGHTING_MODE_VU_METER`：VU 音柱（需要 map + `set_level()`）
- `RGB_LIGHTING_MODE_LARSON`：KITT 扫描灯（1D）
- `RGB_LIGHTING_MODE_CONFETTI`：彩屑（1D，可用 `set_level()` 控制密度）
- `RGB_LIGHTING_MODE_BEAT_PULSE`：节奏脉冲（1D，需要 `set_level()`）

