idf_component_register(
    SRCS
        "src/rgb_lighting.c"
        "src/rgb_strip.c"
    INCLUDE_DIRS "include"
    REQUIRES
        freertos
        driver
        esp_timer
        esp_system
        esp_common
        led_strip
)

