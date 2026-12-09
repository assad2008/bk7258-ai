#ifndef WEATHER_APP_H
#define WEATHER_APP_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool busy;              /* a fetch is currently running */
    bool ok;                /* last fetch succeeded */
    char error[64];         /* last error, "OK" on success */
    char city[32];
    char city_id[24];
    char text[64];
    char temp[16];
    char humidity[16];
    char date[32];
    char week[32];
    char lunar[40];
    char update_time[32];   /* QWeather updateTime, e.g. 2026-12-07T20:31+08:00 */
    uint32_t updated_ms;    /* rtos_get_time() of the last successful fetch */
} weather_app_status_t;

/* Start an asynchronous refresh.  Returns false when a fetch is already in
 * progress or the worker thread could not be created. */
bool weather_app_request_refresh(void);

/* Paint the weather/clock page immediately from cached data (placeholders if
 * nothing was fetched yet) and refresh it in the background when stale. */
void weather_app_show_now(void);

/* Resolve a city name through QWeather geo lookup, persist it, then fetch
 * and display the weather.  Returns false when busy. */
bool weather_app_request_city(const char *city_name);

/* Copy the configured city (loaded from easyflash, defaults to 西安). */
void weather_app_get_city(char *name, int name_size, char *id, int id_size);

/* Copy the latest status (safe to call from the HTTP server task). */
void weather_app_get_status(weather_app_status_t *out);

/* Show the weather page as soon as the station gets an IP (idempotent).
 * Placeholders are painted first, the data follows when the fetch returns. */
void weather_app_show_on_boot(void);

/* Hook network-up events in app_event; call once after app_event_init(). */
void weather_app_event_register(void);

#ifdef __cplusplus
}
#endif

#endif /* WEATHER_APP_H */
