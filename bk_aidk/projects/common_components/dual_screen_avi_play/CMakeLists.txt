if (CONFIG_DUAL_SCREEN_AVI_PLAY)

set(incs .)
set(srcs "")

list(APPEND srcs
    ota_display.c
)

if (CONFIG_SYS_CPU0)
list(APPEND srcs
    lvgl_app.c
)
endif()

if (CONFIG_LVGL)
list(APPEND srcs
    lvgl_ui.c
    lv_font.c
    lv_font_hello.c
    lv_font_weather_20.c
    lv_font_weather_24.c
    lv_font_weather_48.c
    lv_font_lunar_22.c
    weather_icons.c
)
endif()
endif()

armino_component_register(
    SRCS "${srcs}"
    INCLUDE_DIRS "${incs}"
    PRIV_REQUIRES multimedia lvgl bk_avi_play bk_vfs ota
)