#include <os/os.h>
#include <stdio.h>
#include <string.h>
#include "lcd_act.h"
#include "media_app.h"
#include "lv_vendor.h"
#include "lvgl.h"
#include "driver/drv_tp.h"
#include "yuv_encode.h"
#include "media_evt.h"
#include "bk_avi_play.h"
#include "lvgl_ui.h"
#include "weather_icons.h"

#define TAG "lvgl_ui"

#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGW(...) BK_LOGW(TAG, ##__VA_ARGS__)
#define LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)
#define LOGD(...) BK_LOGD(TAG, ##__VA_ARGS__)

static lv_vnd_config_t lv_vnd_config = {0};
static lv_obj_t *label1 = NULL;
static lv_obj_t *label2 = NULL;
static lv_obj_t *label_text_top = NULL;
static lv_obj_t *label_text_bottom = NULL;
static lv_obj_t *w_city = NULL;
static lv_obj_t *w_row = NULL;
static lv_obj_t *w_temp_now = NULL;
static lv_obj_t *w_icon = NULL;
static lv_obj_t *w_text = NULL;
static lv_obj_t *w_temp = NULL;
static lv_obj_t *w_humi = NULL;
static lv_obj_t *w_clock_hour = NULL;
static lv_obj_t *w_clock_colon = NULL;
static lv_obj_t *w_clock_min = NULL;
static lv_obj_t *w_date = NULL;
static lv_obj_t *w_week = NULL;
static lv_obj_t *w_lunar = NULL;
static lv_timer_t *clock_blink_timer = NULL;
static uint8_t weather_visible = 0;
static uint8_t avi_playing = 0;
static uint8_t lvgl_ui_index = LVGL_UI_DISP_IN_INIT;

LV_FONT_DECLARE(lv_font);
LV_FONT_DECLARE(lv_font_hello);
LV_FONT_DECLARE(lv_font_weather_20);
LV_FONT_DECLARE(lv_font_weather_24);
LV_FONT_DECLARE(lv_font_weather_48);
LV_FONT_DECLARE(lv_font_lunar_22);

static void lvgl_ui_clear_text(void)
{
    if (label_text_top) {
        lv_obj_del(label_text_top);
        label_text_top = NULL;
    }

    if (label_text_bottom) {
        lv_obj_del(label_text_bottom);
        label_text_bottom = NULL;
    }
}

static void lvgl_ui_clear_weather(void)
{
    if (clock_blink_timer) {
        lv_timer_del(clock_blink_timer);
        clock_blink_timer = NULL;
    }

    if (w_city) { lv_obj_del(w_city); w_city = NULL; }
    if (w_temp_now) { lv_obj_del(w_temp_now); w_temp_now = NULL; }
    if (w_icon) { lv_obj_del(w_icon); w_icon = NULL; }
    if (w_text) { lv_obj_del(w_text); w_text = NULL; }
    if (w_row) { lv_obj_del(w_row); w_row = NULL; }
    if (w_temp) { lv_obj_del(w_temp); w_temp = NULL; }
    if (w_humi) { lv_obj_del(w_humi); w_humi = NULL; }
    if (w_clock_hour) { lv_obj_del(w_clock_hour); w_clock_hour = NULL; }
    if (w_clock_colon) { lv_obj_del(w_clock_colon); w_clock_colon = NULL; }
    if (w_clock_min) { lv_obj_del(w_clock_min); w_clock_min = NULL; }
    if (w_date) { lv_obj_del(w_date); w_date = NULL; }
    if (w_week) { lv_obj_del(w_week); w_week = NULL; }
    if (w_lunar) { lv_obj_del(w_lunar); w_lunar = NULL; }

    weather_visible = 0;
}

/* Remove every overlay we created on the active screen. */
static void lvgl_ui_clear_all_labels(void)
{
    lvgl_ui_clear_text();
    lvgl_ui_clear_weather();
}

static lv_obj_t *lvgl_ui_make_label_at(lv_obj_t *scr, const char *text,
                                       const lv_font_t *font, lv_color_t color,
                                       lv_align_t align, int x, int y)
{
    lv_obj_t *label = lv_label_create(scr);

    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, color, 0);
    lv_obj_align(label, align, x, y);

    return label;
}

static lv_obj_t *lvgl_ui_make_label(lv_obj_t *scr, const char *text,
                                    const lv_font_t *font, lv_color_t color,
                                    lv_align_t align, int y)
{
    return lvgl_ui_make_label_at(scr, text, font, color, align, 0, y);
}

/* Change a label's text only when it actually differs, so the periodic
 * clock refresh does not re-render the whole panel every minute. */
static void lvgl_ui_set_label_text(lv_obj_t *label, const char *text)
{
    if (label == NULL || text == NULL) {
        return;
    }

    if (strcmp(lv_label_get_text(label), text) == 0) {
        return;
    }

    lv_label_set_text(label, text);
}

/* Split "HH:MM" into the two clock labels (the colon is a separate label
 * so it can blink every second). */
static void lvgl_ui_set_clock_text(const char *clock)
{
    const char *clk = (clock && clock[0]) ? clock : "--:--";
    const char *sep = strchr(clk, ':');
    char hh[4] = "--";
    char mm[4] = "--";

    if (sep && sep > clk && (sep - clk) <= 3 && strlen(sep + 1) <= 3) {
        int n = (int)(sep - clk);

        memcpy(hh, clk, n);
        hh[n] = 0;
        snprintf(mm, sizeof(mm), "%s", sep + 1);
    }

    lvgl_ui_set_label_text(w_clock_hour, hh);
    lvgl_ui_set_label_text(w_clock_min, mm);
}

static void lvgl_ui_clock_blink_cb(lv_timer_t *timer)
{
    (void)timer;

    if (!weather_visible || w_clock_colon == NULL) {
        return;
    }

    if (lv_obj_has_flag(w_clock_colon, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_clear_flag(w_clock_colon, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(w_clock_colon, LV_OBJ_FLAG_HIDDEN);
    }
}

static const lv_img_dsc_t *lvgl_ui_weather_icon(uint16_t code)
{
    if (code == 100) {
        return &weather_icon_sunny;
    }
    if (code == 150) {
        return &weather_icon_moon;
    }
    if ((code >= 101 && code <= 103) || code == 151) {
        return &weather_icon_partly;
    }
    if (code == 152 || code == 153) {
        return &weather_icon_night_cloudy;
    }
    if (code == 104 || code == 154) {
        return &weather_icon_overcast;
    }
    if (code == 302 || code == 303 || code == 304) {
        return &weather_icon_thunder;
    }
    if (code >= 300 && code <= 399) {
        return &weather_icon_rain;
    }
    if (code >= 400 && code <= 499) {
        return &weather_icon_snow;
    }
    if (code >= 500 && code <= 515) {
        return &weather_icon_fog;
    }
    if (code >= 200 && code <= 213) {
        return &weather_icon_wind;
    }

    return &weather_icon_unknown;
}

/* Only touch labels while the weather page is the visible content. */
static void lvgl_ui_update_weather(const lv_weather_info_t *w)
{
    const lv_img_dsc_t *icon;

    if (!weather_visible) {
        return;
    }

    lvgl_ui_set_label_text(w_city, w->city);
    lvgl_ui_set_label_text(w_temp_now, w->temp);
    lvgl_ui_set_label_text(w_text, w->text);
    lvgl_ui_set_label_text(w_temp, w->temp_range);
    lvgl_ui_set_label_text(w_humi, w->humidity);
    lvgl_ui_set_clock_text(w->clock);
    lvgl_ui_set_label_text(w_date, w->date);
    lvgl_ui_set_label_text(w_week, w->week);
    lvgl_ui_set_label_text(w_lunar, w->lunar);

    icon = lvgl_ui_weather_icon(w->icon_code);
    if (w_icon && lv_img_get_src(w_icon) != icon) {
        lv_img_set_src(w_icon, icon);
    }
}

static void lvgl_ui_update_clock(const lv_weather_info_t *w)
{
    if (!weather_visible) {
        return;
    }

    lvgl_ui_set_clock_text(w->clock);
    lvgl_ui_set_label_text(w_date, w->date);
    lvgl_ui_set_label_text(w_week, w->week);
    lvgl_ui_set_label_text(w_lunar, w->lunar);
}

/* Left panel (top 160 px): city / centered current temp + icon + weather text /
 * temp range / humidity.  Right panel: blinking clock / date / weekday / lunar. */
static void lvgl_ui_show_weather(const lv_weather_info_t *w)
{
    lv_obj_t *scr = lv_scr_act();

    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);

    w_city = lvgl_ui_make_label(scr, w->city, &lv_font_weather_24,
                                lv_color_hex(0x9FB3C8), LV_ALIGN_TOP_MID, 8);

    /* Current temp + icon + weather text in one centered row.  The flex
     * layout uses the actual text widths, so short texts like "阴" stay
     * centered too.  Temp uses 24 px, the longer weather words 20 px so the
     * three parts still fit inside 160 px. */
    w_row = lv_obj_create(scr);
    lv_obj_remove_style_all(w_row);
    lv_obj_set_size(w_row, 160, 56);
    lv_obj_align(w_row, LV_ALIGN_TOP_MID, 0, 36);
    lv_obj_set_flex_flow(w_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(w_row, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(w_row, 4, 0);
    lv_obj_clear_flag(w_row, LV_OBJ_FLAG_SCROLLABLE);

    w_temp_now = lv_label_create(w_row);
    lv_label_set_text(w_temp_now, w->temp);
    lv_obj_set_style_text_font(w_temp_now, &lv_font_weather_24, 0);
    lv_obj_set_style_text_color(w_temp_now, lv_color_hex(0xFFD166), 0);

    w_icon = lv_img_create(w_row);
    lv_img_set_src(w_icon, lvgl_ui_weather_icon(w->icon_code));

    w_text = lv_label_create(w_row);
    lv_label_set_text(w_text, w->text);
    lv_obj_set_style_text_font(w_text, &lv_font_weather_20, 0);
    lv_obj_set_style_text_color(w_text, lv_color_hex(0xF5F7FA), 0);

    w_temp = lvgl_ui_make_label(scr, w->temp_range, &lv_font_weather_24,
                                lv_color_hex(0xFFD166), LV_ALIGN_TOP_MID, 96);
    w_humi = lvgl_ui_make_label(scr, w->humidity, &lv_font_weather_24,
                                lv_color_hex(0x7E8CA0), LV_ALIGN_TOP_MID, 124);

    /* Hour/colon/minute are three labels so the colon can blink.  The font's
     * ':' advance is 24 px while its ink is only 5 px wide, so the offsets are
     * tighter than half the label width to keep ~5 px visual gaps. */
    w_clock_hour = lvgl_ui_make_label_at(scr, "--", &lv_font_weather_48,
                                         lv_color_hex(0xF5F7FA),
                                         LV_ALIGN_TOP_MID, -30, 178);
    w_clock_colon = lvgl_ui_make_label_at(scr, ":", &lv_font_weather_48,
                                          lv_color_hex(0xF5F7FA),
                                          LV_ALIGN_TOP_MID, 0, 178);
    w_clock_min = lvgl_ui_make_label_at(scr, "--", &lv_font_weather_48,
                                        lv_color_hex(0xF5F7FA),
                                        LV_ALIGN_TOP_MID, 30, 178);
    lvgl_ui_set_clock_text(w->clock);

    w_date = lvgl_ui_make_label(scr, w->date, &lv_font_weather_24,
                                lv_color_hex(0xF5F7FA), LV_ALIGN_TOP_MID, 226);
    w_week = lvgl_ui_make_label(scr, w->week, &lv_font_weather_24,
                                lv_color_hex(0x7DD3FC), LV_ALIGN_TOP_MID, 252);
    w_lunar = lvgl_ui_make_label(scr, w->lunar, &lv_font_lunar_22,
                                 lv_color_hex(0x9FB3C8), LV_ALIGN_TOP_MID, 280);

    clock_blink_timer = lv_timer_create(lvgl_ui_clock_blink_cb, 500, NULL);

    weather_visible = 1;
}

/* Draw one copy of the text on each 160x160 panel (the LVGL canvas is
 * 160x320 when both SPI LCDs are driven). */
static void lvgl_ui_show_text(const char *text)
{
    lv_obj_t *scr = lv_scr_act();

    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);

    label_text_top = lv_label_create(scr);
    lv_label_set_text(label_text_top, text);
    lv_obj_set_style_text_font(label_text_top, &lv_font_hello, 0);
    lv_obj_set_style_text_color(label_text_top, lv_color_white(), 0);
    lv_obj_align(label_text_top, LV_ALIGN_TOP_MID, 0, 56);

    label_text_bottom = lv_label_create(scr);
    lv_label_set_text(label_text_bottom, text);
    lv_obj_set_style_text_font(label_text_bottom, &lv_font_hello, 0);
    lv_obj_set_style_text_color(label_text_bottom, lv_color_white(), 0);
    lv_obj_align(label_text_bottom, LV_ALIGN_BOTTOM_MID, 0, -56);
}

bk_err_t lvgl_event_close_handle(media_mailbox_msg_t *msg)
{
    LOGI("%s \r\n", __func__);

    lv_vendor_disp_lock();

    lvgl_ui_clear_all_labels();

    if (lvgl_ui_index == LVGL_UI_DISP_IN_TEXT) {
        if (avi_playing) {
            bk_avi_play_stop();
            avi_playing = 0;
        }
    } else {
        if (label1) {
            lv_obj_del(label1);
            label1 = NULL;
        }

        if (label2) {
            lv_obj_del(label2);
            label2 = NULL;
        }
    }

    lv_vendor_disp_unlock();

    lv_vendor_stop();

    lcd_display_close();

    if (lvgl_ui_index == LVGL_UI_DISP_IN_TEXT) {
        bk_avi_play_close();
    }

    return BK_OK;
}

bk_err_t lvgl_event_open_handle(media_mailbox_msg_t *msg)
{
    bk_err_t ret = BK_FAIL;

    LOGI("%s \n", __func__);

    lcd_open_t *lcd_open = (lcd_open_t *)msg->param;

    if (lv_vnd_config.draw_pixel_size == 0) {
#ifdef CONFIG_LVGL_USE_PSRAM
#define PSRAM_DRAW_BUFFER ((0x60000000UL) + 5 * 1024 * 1024)
        lv_vnd_config.draw_pixel_size = ppi_to_pixel_x(lcd_open->device_ppi) * ppi_to_pixel_y(lcd_open->device_ppi);
        lv_vnd_config.draw_buf_2_1 = (lv_color_t *)PSRAM_DRAW_BUFFER;
        lv_vnd_config.draw_buf_2_2 = (lv_color_t *)(PSRAM_DRAW_BUFFER + lv_vnd_config.draw_pixel_size * sizeof(lv_color_t));
#else
#define PSRAM_FRAME_BUFFER ((0x60000000UL) + 5 * 1024 * 1024)
        lv_vnd_config.draw_pixel_size = ppi_to_pixel_x(lcd_open->device_ppi) * ppi_to_pixel_y(lcd_open->device_ppi) / 10;
        lv_vnd_config.draw_buf_2_1 = LV_MEM_CUSTOM_ALLOC(lv_vnd_config.draw_pixel_size * sizeof(lv_color_t));
        lv_vnd_config.draw_buf_2_2 = NULL;
        lv_vnd_config.frame_buf_1 = (lv_color_t *)PSRAM_FRAME_BUFFER;
        lv_vnd_config.frame_buf_2 = NULL;//(lv_color_t *)(PSRAM_FRAME_BUFFER + ppi_to_pixel_x(lcd_open->device_ppi) * ppi_to_pixel_y(lcd_open->device_ppi) * sizeof(lv_color_t));
#endif
#if (CONFIG_LCD_SPI_DEVICE_NUM > 1 || CONFIG_LCD_QSPI_DEVICE_NUM > 1)
        lv_vnd_config.lcd_hor_res = ppi_to_pixel_x(lcd_open->device_ppi);
        lv_vnd_config.lcd_ver_res = ppi_to_pixel_y(lcd_open->device_ppi) * 2;
#else
        lv_vnd_config.lcd_hor_res = ppi_to_pixel_x(lcd_open->device_ppi);
        lv_vnd_config.lcd_ver_res = ppi_to_pixel_y(lcd_open->device_ppi);
#endif
        lv_vnd_config.rotation = ROTATE_NONE;

        lv_vendor_init(&lv_vnd_config);
    }

    lcd_display_open(lcd_open);

#if (CONFIG_TP)
    drv_tp_open(ppi_to_pixel_x(lcd_open->device_ppi), ppi_to_pixel_y(lcd_open->device_ppi), TP_MIRROR_NONE);
#endif

    if (lvgl_ui_index == LVGL_UI_DISP_IN_TEXT_AND_IMAGE) {
        lv_vendor_disp_lock();

        label1 = lv_label_create(lv_scr_act());
        lv_label_set_text(label1, "Image");
        lv_obj_set_style_text_font(label1, &lv_font, 0);
        lv_obj_align(label1, LV_ALIGN_TOP_MID, 0, 60);

        label2 = lv_label_create(lv_scr_act());
        lv_label_set_text(label2, "Recognition");
        lv_obj_set_style_text_font(label2, &lv_font, 0);
        lv_obj_align(label2, LV_ALIGN_BOTTOM_MID, 0, -60);

        lv_vendor_disp_unlock();
    } else {
        lv_vendor_disp_lock();
        lvgl_ui_clear_all_labels();
        lv_vendor_disp_unlock();

        ret = bk_avi_play_open("/genie_eye.avi", true, true);
        if (ret != BK_OK) {
            LOGE("%s bk_avi_play_open failed\r\n", __func__);
            lcd_display_close();
            return ret;
        }

        lv_vendor_disp_lock();

        bk_avi_play_start();
        avi_playing = 1;

        lvgl_ui_index = LVGL_UI_DISP_IN_TEXT;

        lv_vendor_disp_unlock();
    }

    lv_vendor_start();

    return BK_OK;
}

bk_err_t lvgl_event_switch_ui_handle(media_mailbox_msg_t *msg)
{
    LOGI("%s \r\n", __func__);

    lvgl_ui_index_t ui_index = msg->param;

    if (ui_index == LVGL_UI_DISP_IN_TEXT) {
        if (lvgl_ui_index == LVGL_UI_DISP_IN_TEXT_AND_IMAGE) {
            lv_vendor_disp_lock();
            if (label1) {
                lv_obj_del(label1);
                label1 = NULL;
            }

            if (label2) {
                lv_obj_del(label2);
                label2 = NULL;
            }

            lvgl_ui_clear_all_labels();
            bk_avi_play_start();
            avi_playing = 1;
            lvgl_ui_index = LVGL_UI_DISP_IN_TEXT;
            lv_vendor_disp_unlock();
        }
    } else if (ui_index == LVGL_UI_DISP_IN_TEXT_AND_IMAGE) {
        if (lvgl_ui_index == LVGL_UI_DISP_IN_TEXT) {
            lv_vendor_disp_lock();
            if (avi_playing) {
                bk_avi_play_stop();
                avi_playing = 0;
            }
            lvgl_ui_clear_all_labels();

            label1 = lv_label_create(lv_scr_act());
            lv_label_set_text(label1, "Image");
            lv_obj_set_style_text_font(label1, &lv_font, 0);
            lv_obj_align(label1, LV_ALIGN_TOP_MID, 0, 60);

            label2 = lv_label_create(lv_scr_act());
            lv_label_set_text(label2, "Recognition");
            lv_obj_set_style_text_font(label2, &lv_font, 0);
            lv_obj_align(label2, LV_ALIGN_BOTTOM_MID, 0, -60);

            lvgl_ui_index = LVGL_UI_DISP_IN_TEXT_AND_IMAGE;
            lv_vendor_disp_unlock();
        }
    } else if (ui_index == LVGL_UI_DISP_IN_INIT) {
        lvgl_ui_index = LVGL_UI_DISP_IN_INIT;
    } else {
        LOGE("%s index is invalid\r\n", __func__);
    }

    return BK_OK;
}

bk_err_t lvgl_event_send_data_handle(media_mailbox_msg_t *msg)
{
    bk_err_t ret = BK_OK;
    LOGI("%s \r\n", __func__);

    lv_avi_command_t *cmd_info = (lv_avi_command_t *)msg->param;

    switch (cmd_info->cmd_type)
    {
    case LV_CMD_PLAY:
        LOGW("%s%d: avi name=%s\n", __FUNCTION__, __LINE__, (const char *)cmd_info->cmd_data);

        // close old resource
        lv_vendor_disp_lock();
        if (avi_playing) {
            bk_avi_play_stop();
            avi_playing = 0;
        }
        lvgl_ui_clear_all_labels();
        lv_vendor_disp_unlock();
        bk_avi_play_close();

        // open new resource
        ret = bk_avi_play_open((const char *)cmd_info->cmd_data, true, true);
        if (ret != BK_OK) {
            LOGE("%s bk_avi_play_open failed\r\n", __func__);
            break;;
        }

        lv_vendor_disp_lock();

        bk_avi_play_start();
        avi_playing = 1;

        lvgl_ui_index = LVGL_UI_DISP_IN_TEXT;

        lv_vendor_disp_unlock();
        break;

    case LV_CMD_TEXT:
        LOGW("%s%d: text=%s\n", __FUNCTION__, __LINE__, (const char *)cmd_info->cmd_data);

        lv_vendor_disp_lock();
        if (avi_playing) {
            bk_avi_play_stop();
            avi_playing = 0;
        }
        if (label1) {
            lv_obj_del(label1);
            label1 = NULL;
        }
        if (label2) {
            lv_obj_del(label2);
            label2 = NULL;
        }
        lvgl_ui_clear_all_labels();
        lvgl_ui_show_text((const char *)cmd_info->cmd_data);
        lvgl_ui_index = LVGL_UI_DISP_IN_TEXT;
        lv_vendor_disp_unlock();
        break;

    case LV_CMD_WEATHER:
        LOGW("%s%d: weather\n", __FUNCTION__, __LINE__);

        lv_vendor_disp_lock();
        if (avi_playing) {
            bk_avi_play_stop();
            avi_playing = 0;
        }
        if (label1) {
            lv_obj_del(label1);
            label1 = NULL;
        }
        if (label2) {
            lv_obj_del(label2);
            label2 = NULL;
        }
        lvgl_ui_clear_all_labels();
        if (cmd_info->cmd_data) {
            lvgl_ui_show_weather((const lv_weather_info_t *)cmd_info->cmd_data);
        }
        lvgl_ui_index = LVGL_UI_DISP_IN_TEXT;
        lv_vendor_disp_unlock();
        break;

    case LV_CMD_WEATHER_UPDATE:
        lv_vendor_disp_lock();
        if (cmd_info->cmd_data) {
            lvgl_ui_update_weather((const lv_weather_info_t *)cmd_info->cmd_data);
        }
        lv_vendor_disp_unlock();
        break;

    case LV_CMD_CLOCK:
        lv_vendor_disp_lock();
        if (cmd_info->cmd_data) {
            lvgl_ui_update_clock((const lv_weather_info_t *)cmd_info->cmd_data);
        }
        lv_vendor_disp_unlock();
        break;

    default:
        LOGW("%s%d: unknow command %d\n", __FUNCTION__, __LINE__, cmd_info->cmd_type);
        break;
    }
    return ret;
}

void lvgl_event_handle(media_mailbox_msg_t *msg)
{
    bk_err_t ret = BK_FAIL;

    switch (msg->event)
    {
        case EVENT_LVGL_OPEN_IND:
            ret = lvgl_event_open_handle(msg);
            break;

        case EVENT_LVGL_CLOSE_IND:
            ret = lvgl_event_close_handle(msg);
            break;

        case EVENT_LVGL_SWITCH_UI_IND:
            ret = lvgl_event_switch_ui_handle(msg);
            break;

        case EVENT_LVGL_SEND_DATA_IND:
            ret = lvgl_event_send_data_handle(msg);
            break;

        default:
            break;
    }

    msg_send_rsp_to_media_major_mailbox(msg, ret, APP_MODULE);
}

