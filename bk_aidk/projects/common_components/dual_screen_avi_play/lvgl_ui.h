/**
 * @file lvgl_ui.h
 *
 */

#ifndef LVGL_UI_H
#define LVGL_UI_H

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    LV_CMD_PLAY = 0,
    LV_CMD_TEXT = 1,
    LV_CMD_WEATHER = 2,
    LV_CMD_WEATHER_UPDATE = 3,  /* refresh existing weather labels only */
    LV_CMD_CLOCK = 4,           /* refresh existing clock/date labels only */
} lv_avi_cmd_type_e;

typedef struct {
    lv_avi_cmd_type_e cmd_type;
    void *cmd_data;
} lv_avi_command_t;

/* Weather/date data rendered on the two 160x160 panels.  Plain chars so the
 * struct can be passed between CPU0 and CPU1 through the media mailbox. */
typedef struct {
    char city[32];      /* left panel, e.g. "西安" */
    char temp[16];      /* current temperature, e.g. "3℃" (also shown on the left panel) */
    char temp_range[24];/* left panel, e.g. "-6℃~2℃" */
    char text[64];      /* current weather text, e.g. "小雨" (status/API) */
    char humidity[16];  /* left panel, e.g. "湿度90%" */
    uint16_t icon_code; /* QWeather icon code, e.g. 100/104/305 */
    char clock[8];      /* right panel, e.g. "14:35" */
    char date[32];      /* right panel, e.g. "12月7日" */
    char week[32];      /* right panel, e.g. "星期日" */
    char lunar[40];     /* right panel, e.g. "农历十月廿九" */
} lv_weather_info_t;

/* Show a UTF-8 text string on the LCD (both 160x160 panels).  Opens the
 * display first when it is currently closed.  Runs on CPU0. */
void lvgl_app_show_text(const char *text);

/* Show the blinking-eyes animation on both panels, switching the page when
 * the display is already open.  Opens the display if needed. */
void lvgl_app_show_eyes(void);

/* Left panel: city/temperature/weather; right panel: clock/date/weekday.
 * show opens the display if needed; update_* never opens it and only
 * refresh the labels when the weather page is still on screen. */
void lvgl_app_show_weather(const lv_weather_info_t *info);
void lvgl_app_update_weather(const lv_weather_info_t *info);
void lvgl_app_update_clock(const lv_weather_info_t *info);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /*LVGL_UI_H*/