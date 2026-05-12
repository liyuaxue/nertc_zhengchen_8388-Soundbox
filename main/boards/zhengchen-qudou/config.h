#ifndef _BOARD_CONFIG_H_
#define _BOARD_CONFIG_H_

#include <driver/gpio.h>

/** 上电尽早配置：GPIO5 输出高；GPIO4 高阻（输入、无上下拉） */
#define BOARD_GPIO5_OUTPUT_HIGH_PIN GPIO_NUM_5
#define BOARD_GPIO4_HIGH_Z_PIN      GPIO_NUM_4

#define CHARGER_DETECT_PIN         GPIO_NUM_47
#define BATTERY_LEVEL_ADC_CHANNEL  ADC_CHANNEL_9
#define BATTERY_REF_ADC_CHANNEL    ADC_CHANNEL_2

#define AUDIO_INPUT_SAMPLE_RATE  24000
#define AUDIO_OUTPUT_SAMPLE_RATE 24000

#define AUDIO_INPUT_REFERENCE    true

#define AUDIO_I2S_GPIO_MCLK      GPIO_NUM_38
#define AUDIO_I2S_GPIO_WS        GPIO_NUM_13
#define AUDIO_I2S_GPIO_BCLK      GPIO_NUM_14
#define AUDIO_I2S_GPIO_DIN       GPIO_NUM_12
#define AUDIO_I2S_GPIO_DOUT      GPIO_NUM_45

#define AUDIO_CODEC_PA_PIN       GPIO_NUM_NC
#define AUDIO_CODEC_I2C_SDA_PIN  GPIO_NUM_1
#define AUDIO_CODEC_I2C_SCL_PIN  GPIO_NUM_2
#define AUDIO_CODEC_ES8388_ADDR  ES8388_CODEC_DEFAULT_ADDR

#define TOUCH_I2C_SDA_PIN        GPIO_NUM_18
#define TOUCH_I2C_SCL_PIN        GPIO_NUM_17
#define TOUCH_INT_PIN            GPIO_NUM_16
#define TOUCH_RST_PIN            GPIO_NUM_NC

#define TOUCH_I2C_ADDR_7BIT      (0x2e)
#define TOUCH_I2C_SPEED_HZ       (400000)

#define TOUCH_SWAP_XY               true
#define TOUCH_MIRROR_X              false
#define TOUCH_MIRROR_Y              true

#define TOUCH_RAW_MAX_X             320
#define TOUCH_RAW_MAX_Y             480

#define TOUCH_CALIB_MIN_X             0
#define TOUCH_CALIB_MAX_X             319
#define TOUCH_CALIB_MIN_Y             0
#define TOUCH_CALIB_MAX_Y             479


#define BOOT_BUTTON_GPIO         GPIO_NUM_11
#define CON_VAL_GPIO             GPIO_NUM_15

#define DISPLAY_WIDTH   480
#define DISPLAY_HEIGHT  320
#define DISPLAY_MIRROR_X true
#define DISPLAY_MIRROR_Y true
#define DISPLAY_SWAP_XY  true
#define DISPLAY_INVERT_COLOR   true
#define DISPLAY_RGB_ORDER       LCD_RGB_ELEMENT_ORDER_BGR

#define DISPLAY_OFFSET_X  0 
#define DISPLAY_OFFSET_Y  0

#define DISPLAY_BACKLIGHT_PIN    GPIO_NUM_42
#define DISPLAY_BACKLIGHT_OUTPUT_INVERT true

/* Display SPI pins */
#define DISPLAY_SPI_MOSI_PIN    GPIO_NUM_41
#define DISPLAY_SPI_SCLK_PIN    GPIO_NUM_40
#define DISPLAY_SPI_MISO_PIN    GPIO_NUM_46
#define DISPLAY_SPI_CS_PIN      GPIO_NUM_21
#define DISPLAY_DC_PIN          GPIO_NUM_39
#define DISPLAY_RESET_PIN       GPIO_NUM_NC
#define DISPLAY_SPI_MODE        0
#define DISPLAY_SPI_CLOCK_HZ    80 * 1000 * 1000


#define XCLK_FREQ_HZ 24000000

#define ML307_RX_PIN GPIO_NUM_44
#define ML307_TX_PIN GPIO_NUM_43

#define DAH11_DATA_GPIO GPIO_NUM_7

#define WT2605_UART_TX_PIN GPIO_NUM_6
#define WT2605_UART_RX_PIN GPIO_NUM_8

/* RGB LED (WS2812, 1 LED, data pin) */
#define RGB_LED_GPIO GPIO_NUM_48
#define RGB_LED_COUNT 46

#endif // _BOARD_CONFIG_H_
