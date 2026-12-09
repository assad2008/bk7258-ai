#include <os/os.h>
#include "lcd_act.h"
#include "media_app.h"
#include "media_evt.h"
#include "lvgl_ui.h"

uint8_t lvgl_app_init_flag = 0;

static lcd_open_t lcd_open =
{
    .device_ppi = PPI_160X160,
    .device_name = "gc9d01"
};

static lv_avi_command_t lv_comand = 
{
    .cmd_type = LV_CMD_PLAY,
    .cmd_data = "/genie_eye.avi"
};

static lv_avi_command_t lv_text_comand =
{
    .cmd_type = LV_CMD_TEXT,
    .cmd_data = (void *)"你好"
};

static lv_avi_command_t lv_weather_comand =
{
    .cmd_type = LV_CMD_WEATHER,
    .cmd_data = NULL
};

static lv_avi_command_t lv_weather_update_comand =
{
    .cmd_type = LV_CMD_WEATHER_UPDATE,
    .cmd_data = NULL
};

static lv_avi_command_t lv_clock_comand =
{
    .cmd_type = LV_CMD_CLOCK,
    .cmd_data = NULL
};

void lvgl_app_init(void)
{
    bk_err_t ret;

    if (lvgl_app_init_flag == 1)
    {
        os_printf("lvgl_app_init has inited\r\n");
        return;
    }

    ret = media_app_lvgl_open((lcd_open_t *)&lcd_open);
    if (ret != BK_OK)
    {
        os_printf("media_app_lvgl_open failed\r\n");
        return;
    }

    lvgl_app_init_flag = 1;
}

void lvgl_app_play(char *avi_name)
{
    bk_err_t ret;

    if (lvgl_app_init_flag == 0)
    {
        lvgl_app_init();

        if (lvgl_app_init_flag == 0) {
        os_printf("lvgl_app_deinit has deinited or init failed\r\n");
        return;
        }
    }

    lv_comand.cmd_data = (void *)avi_name;
    ret = media_app_lvgl_send_data((void *)&lv_comand);
    if (ret != BK_OK)
    {
        os_printf("media_app_lvgl_close failed\r\n");
        return;
    }
}

/* Show the blinking-eyes animation on both panels.  When the display is
 * already open (for example on the weather page after a previous
 * conversation) this switches back to the AVI; when it is closed, the open
 * handler starts /genie_eye.avi by itself. */
void lvgl_app_show_eyes(void)
{
    if (lvgl_app_init_flag == 0)
    {
        lvgl_app_init();
        return;
    }

    lvgl_app_play("/genie_eye.avi");
}

void lvgl_app_show_text(const char *text)
{
    bk_err_t ret;

    if (lvgl_app_init_flag == 0)
    {
        lvgl_app_init();

        if (lvgl_app_init_flag == 0) {
            os_printf("lvgl_app_show_text: init failed\r\n");
            return;
        }
    }

    lv_text_comand.cmd_type = LV_CMD_TEXT;
    lv_text_comand.cmd_data = (void *)((text && text[0]) ? text : "你好");

    ret = media_app_lvgl_send_data((void *)&lv_text_comand);
    if (ret != BK_OK)
    {
        os_printf("media_app_lvgl_send_data(text) failed\r\n");
        return;
    }
}

void lvgl_app_show_weather(const lv_weather_info_t *info)
{
    bk_err_t ret;

    if (info == NULL)
    {
        return;
    }

    if (lvgl_app_init_flag == 0)
    {
        lvgl_app_init();

        if (lvgl_app_init_flag == 0) {
            os_printf("lvgl_app_show_weather: init failed\r\n");
            return;
        }
    }

    lv_weather_comand.cmd_type = LV_CMD_WEATHER;
    lv_weather_comand.cmd_data = (void *)info;

    /* media_app_lvgl_send_data() is synchronous; CPU1 copies the strings
     * into LVGL labels before this call returns. */
    ret = media_app_lvgl_send_data((void *)&lv_weather_comand);
    if (ret != BK_OK)
    {
        os_printf("media_app_lvgl_send_data(weather) failed\r\n");
        return;
    }
}

/* Refresh the weather labels in place.  Does not open the display and does
 * nothing when something else (AVI/text/AI) is currently shown. */
void lvgl_app_update_weather(const lv_weather_info_t *info)
{
    if (info == NULL || lvgl_app_init_flag == 0) {
        return;
    }

    lv_weather_update_comand.cmd_data = (void *)info;
    media_app_lvgl_send_data((void *)&lv_weather_update_comand);
}

/* Refresh only the clock/date labels.  Does not open the display. */
void lvgl_app_update_clock(const lv_weather_info_t *info)
{
    if (info == NULL || lvgl_app_init_flag == 0) {
        return;
    }

    lv_clock_comand.cmd_data = (void *)info;
    media_app_lvgl_send_data((void *)&lv_clock_comand);
}

void lvgl_app_deinit(void)
{
    bk_err_t ret;

    if (lvgl_app_init_flag == 0)
    {
        os_printf("lvgl_app_deinit has deinited or init failed\r\n");
        return;
    }

    ret = media_app_lvgl_close();
    if (ret != BK_OK)
    {
        os_printf("media_app_lvgl_close failed\r\n");
        return;
    }

    lvgl_app_init_flag = 0;
}

