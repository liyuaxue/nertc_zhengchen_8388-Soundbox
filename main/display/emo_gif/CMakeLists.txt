# GIF / 图标资源（显式列表，便于裁剪与后期换 UI）
set(EMO_GIF_SRCS
    "Frame.c"
    "blackground.c"
    "idle0.c"
    "qrcode.c"
    "ico0.c"
    "ico1.c"
    "ico2.c"
    "ico3.c"
    "ico4.c"
    "ico5.c"
    "noise0.c"
    "noise1.c"
    "noise2.c"
    "noise3.c"
    "noise4.c"
    "noise5.c"
    
)

idf_component_register(
    SRCS ${EMO_GIF_SRCS}
    INCLUDE_DIRS "."
    REQUIRES "lvgl"
)

target_compile_definitions(${COMPONENT_LIB}
    PRIVATE EMOJI_GIF_VERSION="2.0.5"
)

message(STATUS "Emoji GIF Component: explicit ${EMO_GIF_SRCS}")
