#ifndef __CHSC6X_ESP_PLATFORM_H__
#define __CHSC6X_ESP_PLATFORM_H__

#include <stdint.h>
#include <driver/i2c_master.h>
#include <driver/gpio.h>

// 默认地址（当板级没有显式传入时使用）
#define CHSC6X_I2C_ADDR_7BIT   (0x5c)

// 简化：最多支持 2 点
#define CHSC6X_MAX_POINTS_NUM  2

// 原始坐标分辨率（读寄存器出来的坐标范围），
// 会在上层根据 TOUCH_RAW_MAX_X/Y 做缩放或直接映射。
#define CHSC6X_RES_MAX_X       1080
#define CHSC6X_RES_MAX_Y       2340

// 复位模式（与参考实现语义保持一致）
typedef enum {
    CHSC6X_RESET_NONE = 0,
    CHSC6X_RESET_HW_CMD,
    CHSC6X_RESET_HW_ACTIVE,
} chsc6x_reset_mode_t;

// 单点事件
typedef struct {
    uint16_t x;
    uint16_t y;
    uint8_t  flag;  // 0: down, 1: down/move, 2: up 等，直接照芯片协议
    uint8_t  id;    // 触摸点 ID
} chsc6x_point_t;

// 一帧触摸数据
typedef struct {
    uint8_t point_num;
    chsc6x_point_t points[CHSC6X_MAX_POINTS_NUM];
} chsc6x_frame_t;

// 与板级 `Zhengchen_Qudou` 共享的句柄，由板级初始化时传入
typedef struct {
    i2c_master_bus_handle_t i2c_bus;
    gpio_num_t int_gpio;
    gpio_num_t rst_gpio;
    uint16_t i2c_addr_7bit;
} chsc6x_esp_ctx_t;

#ifdef __cplusplus
extern "C" {
#endif

// 初始化静态上下文（保存 I2C bus 和 GPIO）
void chsc6x_esp_init_ctx(const chsc6x_esp_ctx_t* ctx);

// 可选：重新探测并建立 I2C 设备句柄（内部会在 init_ctx 时自动调用）
esp_err_t chsc6x_esp_open(void);

// 发送简单复位序列：拉低 RST，再拉高，按模式延时
void chsc6x_esp_reset(chsc6x_reset_mode_t mode);

// 从寄存器 0x00 读取一帧原始数据并解析为 chsc6x_frame_t。
// 返回 ESP_OK 表示帧有效，ESP_FAIL/其他错误表示无触摸或通讯异常。
esp_err_t chsc6x_esp_read_frame(chsc6x_frame_t* frame);

#ifdef __cplusplus
}
#endif

#endif // __CHSC6X_ESP_PLATFORM_H__

