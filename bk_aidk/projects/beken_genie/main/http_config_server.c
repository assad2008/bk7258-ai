/*
 * Local HTTP configuration / status server for beken_genie.
 *
 * Endpoints:
 *   GET  /                 -> embedded control panel
 *   GET  /api/status       -> JSON runtime status
 *   GET  /api/ping         -> JSON auth probe (always public)
 *   POST /api/wifi         -> {"ssid":"...","password":"..."} switch STA
 *   POST /api/volume       -> {"level":0..10}
 *   POST /api/ota          -> {"url":"http://..."} start OTA
 *   POST /api/reboot       -> reboot the device
 *   POST /api/token        -> {"token":"..."} set/clear access token
 *   GET  /api/display/text -> show "你好" on the LCD (default text)
 *   POST /api/display/text -> {"text":"你好"} show text on the LCD
 *   GET  /api/display/weather -> fetch QWeather and draw weather/date
 *   GET  /api/weather      -> last weather fetch status JSON
 *   GET  /api/led          -> on/off state of the red and green LEDs
 *   POST /api/led          -> {"red":true,"green":false} manual LED control
 *   POST /api/fs/fetch     -> {"url":"http://...","path":"/file.wav"} save to SD NAND
 *
 * The server is intentionally small: one connection at a time, HTTP/1.1 with
 * "Connection: close", no TLS.  It is meant for a trusted LAN.  Set a token
 * if the network is not trusted.
 */

#include <common/sys_config.h>

#if defined(CONFIG_HTTP_CONFIG_SERVER) && CONFIG_HTTP_CONFIG_SERVER && CONFIG_SYS_CPU0

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include <common/bk_include.h>
#include <common/bk_err.h>
#include <components/system.h>
#include <components/log.h>
#include <os/os.h>
#include <os/mem.h>
#include <os/str.h>

#include "bk_vfs.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "lwip/netdb.h"

#include <modules/wifi.h>
#include <modules/ota.h>
#include <components/netif.h>
#include "wifi_v2.h"

#include "bk_factory_config.h"
#include "bat_monitor.h"
#include "cJSON.h"
#include "app_main.h"
#include "app_event.h"
#include "http_config_server.h"
#include "agora_convoai_iot.h"
#include "agora_config.h"
#if CONFIG_BK_WSS_TRANS
#include "bk_wss.h"
#endif
#if defined(CONFIG_LED_BLINK) && CONFIG_LED_BLINK
#include "led_blink.h"
#endif
#if defined(CONFIG_HTTP_CAMERA) && CONFIG_HTTP_CAMERA
#include "http_camera.h"
#endif

#define TAG "http_cfg"

#ifndef CONFIG_HTTP_CONFIG_SERVER_PORT
#define CONFIG_HTTP_CONFIG_SERVER_PORT 80
#endif

#ifndef CONFIG_HTTP_CAMERA_PORT
#define CONFIG_HTTP_CAMERA_PORT 8081
#endif

#define HTTP_REQ_MAX        3072
#define HTTP_BODY_MAX       2048
#define HTTP_TOKEN_MAX      32
#define HTTP_TOKEN_KEY      "http_token"
#define HTTP_OTA_URL_MAX    512

/* demo_save_network_auto_restart_info() lives in bk_smart_config_core.c and
 * saves the STA ssid/password into the "d_network_id" factory key, which is
 * what the boot-time auto reconnect uses. */
extern int demo_save_network_auto_restart_info(netif_if_t type, void *val);

/* dual_screen_avi_play/lvgl_app.c (CPU0) */
extern void lvgl_app_show_text(const char *text);

#include "weather_app.h"

typedef struct {
    char ssid[33];
    char password[65];
} wifi_apply_req_t;

static volatile bool s_wifi_busy;
static volatile bool s_ota_running;
static bool s_started;

/* ------------------------------------------------------------------ */
/* HTML control panel                                                  */
/* ------------------------------------------------------------------ */

#include "http_config_server_ui.h"   /* generated from webui/index.html */

/* ------------------------------------------------------------------ */
/* Small HTTP helpers                                                  */
/* ------------------------------------------------------------------ */

static const char *reason_phrase(int code)
{
    switch (code) {
    case 200: return "OK";
    case 202: return "Accepted";
    case 204: return "No Content";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 413: return "Payload Too Large";
    case 500: return "Internal Server Error";
    case 502: return "Bad Gateway";
    case 503: return "Service Unavailable";
    default:  return "Error";
    }
}

static int send_all(int fd, const char *buf, int len)
{
    int sent = 0;

    while (sent < len) {
        int n = send(fd, buf + sent, len - sent, 0);
        if (n <= 0) {
            return -1;
        }
        sent += n;
    }
    return 0;
}

static void send_response(int fd, int code, const char *ctype,
                          const char *body, int len, const char *extra)
{
    char hdr[352];
    int n;

    if (!body) {
        body = "";
        len = 0;
    }

    n = snprintf(hdr, sizeof(hdr),
                 "HTTP/1.1 %d %s\r\n"
                 "Content-Type: %s\r\n"
                 "Content-Length: %d\r\n"
                 "Cache-Control: no-store\r\n"
                 "Connection: close\r\n"
                 "%s"
                 "\r\n",
                 code, reason_phrase(code), ctype, len,
                 extra ? extra : "");
    if (n < 0 || n >= (int)sizeof(hdr)) {
        return;
    }

    if (send_all(fd, hdr, n) != 0) {
        return;
    }
    if (len > 0) {
        send_all(fd, body, len);
    }
}

static void send_empty(int fd, int code)
{
    send_response(fd, code, "text/plain; charset=utf-8", "", 0, NULL);
}

static void send_json_error(int fd, int code, const char *msg)
{
    cJSON *root = cJSON_CreateObject();
    char *out = NULL;

    if (root) {
        cJSON_AddBoolToObject(root, "ok", 0);
        cJSON_AddStringToObject(root, "msg", msg ? msg : "error");
        out = cJSON_PrintUnformatted(root);
        if (out) {
            send_response(fd, code, "application/json; charset=utf-8",
                          out, (int)strlen(out), NULL);
            cJSON_free(out);
            cJSON_Delete(root);
            return;
        }
        cJSON_Delete(root);
    }

    {
        const char *fallback = "{\"ok\":false,\"msg\":\"internal error\"}";
        send_response(fd, code, "application/json; charset=utf-8",
                      fallback, (int)strlen(fallback), NULL);
    }
}

static void send_json_msg(int fd, int code, bool ok, const char *msg)
{
    cJSON *root = cJSON_CreateObject();
    char *out = NULL;

    if (!root) {
        send_json_error(fd, 500, "out of memory");
        return;
    }
    cJSON_AddBoolToObject(root, "ok", ok ? 1 : 0);
    if (msg) {
        cJSON_AddStringToObject(root, "msg", msg);
    }
    out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!out) {
        send_json_error(fd, 500, "out of memory");
        return;
    }
    send_response(fd, code, "application/json; charset=utf-8",
                  out, (int)strlen(out), NULL);
    cJSON_free(out);
}

static void send_json_volume(int fd, int level)
{
    cJSON *root = cJSON_CreateObject();
    char *out = NULL;

    if (!root) {
        send_json_error(fd, 500, "out of memory");
        return;
    }
    cJSON_AddBoolToObject(root, "ok", 1);
    cJSON_AddNumberToObject(root, "level", level);
    cJSON_AddStringToObject(root, "msg", "音量已更新");
    out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!out) {
        send_json_error(fd, 500, "out of memory");
        return;
    }
    send_response(fd, 200, "application/json; charset=utf-8",
                  out, (int)strlen(out), NULL);
    cJSON_free(out);
}

static bool ai_url_valid(const char *url)
{
    size_t len, i;

    if (!url) {
        return false;
    }
    len = strlen(url);
    if (len < 8 || len >= AGORA_CONVOAI_SERVER_URL_SIZE) {
        return false;
    }
    if (strncmp(url, "http://", 7) != 0 &&
        strncmp(url, "https://", 8) != 0 &&
        strncmp(url, "ws://", 5) != 0 &&
        strncmp(url, "wss://", 6) != 0) {
        return false;
    }
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)url[i];
        if (c <= ' ' || c == 0x7f) {
            return false;
        }
    }
    return true;
}

static bool ai_token_valid(const char *token)
{
    size_t len, i;

    if (!token) {
        return false;
    }
    len = strlen(token);
    if (len == 0 || len >= AGORA_CONVOAI_REQUEST_TOKEN_SIZE) {
        return false;
    }
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)token[i];
        if (c < 0x21 || c > 0x7e) {
            return false;
        }
    }
    return true;
}

static bool ai_params_valid(const char *params)
{
    cJSON *root;
    bool ok;

    if (!params || strlen(params) >= AGORA_CONVOAI_AGENT_PARAMS_SIZE) {
        return false;
    }
    if (params[0] == 0) {
        return true;
    }
    root = cJSON_Parse(params);
    if (!root) {
        return false;
    }
    ok = cJSON_IsObject(root) ? true : false;
    cJSON_Delete(root);
    return ok;
}

static void handle_ai_config_get(int fd)
{
    char url[AGORA_CONVOAI_SERVER_URL_SIZE];
    char token[AGORA_CONVOAI_REQUEST_TOKEN_SIZE];
    char params[AGORA_CONVOAI_AGENT_PARAMS_SIZE];
    cJSON *root;
    char *out;
    bool token_set;

    agora_convoai_server_url_read(url);
    agora_convoai_request_token_persistence_read(token);
    agora_convoai_agent_params_read(params);
    token_set = token[0] != 0;
    memset(token, 0, sizeof(token));

    root = cJSON_CreateObject();
    if (!root) {
        send_json_error(fd, 500, "out of memory");
        return;
    }
    cJSON_AddBoolToObject(root, "ok", 1);
    cJSON_AddStringToObject(root, "server_url", url);
    cJSON_AddBoolToObject(root, "token_set", token_set);
    cJSON_AddStringToObject(root, "agent_params", params);
    out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!out) {
        send_json_error(fd, 500, "out of memory");
        return;
    }
    send_response(fd, 200, "application/json; charset=utf-8",
                  out, (int)strlen(out), NULL);
    cJSON_free(out);
}

static void handle_ai_config_post(int fd, const char *body)
{
    cJSON *root, *url, *token, *params, *clear;
    char url_buf[AGORA_CONVOAI_SERVER_URL_SIZE];
    char token_buf[AGORA_CONVOAI_REQUEST_TOKEN_SIZE];
    char params_buf[AGORA_CONVOAI_AGENT_PARAMS_SIZE];
    bool have_params = false;
    bool have_token = false;
    bool clear_token = false;
    size_t len;

    root = cJSON_Parse(body);
    if (!root) {
        send_json_error(fd, 400, "invalid json");
        return;
    }
    url = cJSON_GetObjectItemCaseSensitive(root, "server_url");
    token = cJSON_GetObjectItemCaseSensitive(root, "token");
    params = cJSON_GetObjectItemCaseSensitive(root, "agent_params");
    clear = cJSON_GetObjectItemCaseSensitive(root, "clear_token");

    if (!cJSON_IsString(url) || !url->valuestring) {
        cJSON_Delete(root);
        send_json_error(fd, 400, "server_url is required");
        return;
    }
    memset(url_buf, 0, sizeof(url_buf));
    strncpy(url_buf, url->valuestring, sizeof(url_buf) - 1);
    len = strlen(url_buf);
    while (len > 0 && url_buf[len - 1] == '/') {
        url_buf[--len] = 0;
    }
    if (!ai_url_valid(url_buf)) {
        cJSON_Delete(root);
        send_json_error(fd, 400, "server_url must be http(s):// or ws(s):// with no spaces");
        return;
    }

    if (params) {
        if (!cJSON_IsString(params) || !params->valuestring) {
            cJSON_Delete(root);
            send_json_error(fd, 400, "agent_params must be a JSON string");
            return;
        }
        if (!ai_params_valid(params->valuestring)) {
            cJSON_Delete(root);
            send_json_error(fd, 400, "agent_params must be a JSON object under 1023 bytes");
            return;
        }
        have_params = true;
    }

    if (token) {
        if (!cJSON_IsString(token) || !token->valuestring) {
            cJSON_Delete(root);
            send_json_error(fd, 400, "token must be a string");
            return;
        }
        if (token->valuestring[0] != 0) {
            if (!ai_token_valid(token->valuestring)) {
                cJSON_Delete(root);
                send_json_error(fd, 400, "token contains invalid characters");
                return;
            }
            have_token = true;
        }
    }

    if (clear) {
        if (cJSON_IsBool(clear)) {
            clear_token = cJSON_IsTrue(clear);
        } else if (cJSON_IsNumber(clear)) {
            clear_token = clear->valuedouble != 0;
        } else {
            cJSON_Delete(root);
            send_json_error(fd, 400, "clear_token must be a boolean");
            return;
        }
    }

    agora_convoai_server_url_write(url_buf);
    if (have_params) {
        memset(params_buf, 0, sizeof(params_buf));
        strncpy(params_buf, params->valuestring, sizeof(params_buf) - 1);
        agora_convoai_agent_params_write(params_buf);
    }
    if (clear_token) {
        memset(token_buf, 0, sizeof(token_buf));
        agora_convoai_request_token_persistence_write(token_buf);
    } else if (have_token) {
        memset(token_buf, 0, sizeof(token_buf));
        strncpy(token_buf, token->valuestring, sizeof(token_buf) - 1);
        agora_convoai_request_token_persistence_write(token_buf);
    }

    cJSON_Delete(root);
    send_json_msg(fd, 200, true, "AI 配置已保存，下次唤醒生效");
}

static void handle_ai_test(int fd)
{
    agora_convoai_configs_param_t param;
    agora_convoai_configs_resp_t *resp;
    cJSON *root;
    cJSON *cfg = NULL;
    cJSON *item;
    char *out;
    char params[AGORA_CONVOAI_AGENT_PARAMS_SIZE];
    const char *voice;
    const char *model;
    bool thinking;

    memset(&param, 0, sizeof(param));
    strncpy(param.channel_name, "*", sizeof(param.channel_name) - 1);
    param.local_uid = AGORA_CONVOAI_LOCAL_UID;

    resp = agora_convoai_configs_get(&param);
    if (!resp) {
        send_json_error(fd, 502,
                        "agent server unreachable, token invalid, or agent not configured");
        return;
    }

    /* Prefer the settings saved on the board, because agent.config is only
     * sent on the next wake-up; the server runtime may still be one step
     * behind when the user clicks the test button. */
    voice = resp->voice;
    model = resp->model;
    thinking = resp->thinking;
    agora_convoai_agent_params_read(params);
    cfg = cJSON_Parse(params);
    if (cfg) {
        item = cJSON_GetObjectItem(cfg, "voice");
        if (cJSON_IsString(item) && item->valuestring[0]) {
            voice = item->valuestring;
        }
        item = cJSON_GetObjectItem(cfg, "llm_model");
        if (cJSON_IsString(item) && item->valuestring[0]) {
            model = item->valuestring;
        }
        item = cJSON_GetObjectItem(cfg, "thinking");
        if (cJSON_IsBool(item)) {
            thinking = cJSON_IsTrue(item);
        }
    }

    root = cJSON_CreateObject();
    if (!root) {
        if (cfg) {
            cJSON_Delete(cfg);
        }
        psram_free(resp);
        send_json_error(fd, 500, "out of memory");
        return;
    }
    cJSON_AddBoolToObject(root, "ok", 1);
    cJSON_AddStringToObject(root, "app_id", resp->app_id);
    cJSON_AddBoolToObject(root, "token_enable", resp->token_enable);
    cJSON_AddBoolToObject(root, "configured", resp->configured);
    cJSON_AddBoolToObject(root, "nls_configured", resp->nls_configured);
    cJSON_AddBoolToObject(root, "llm_configured", resp->llm_configured);
    cJSON_AddBoolToObject(root, "thinking", thinking);
    cJSON_AddStringToObject(root, "voice", voice);
    cJSON_AddStringToObject(root, "model", model);
    out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (cfg) {
        cJSON_Delete(cfg);
    }
    psram_free(resp);
    if (!out) {
        send_json_error(fd, 500, "out of memory");
        return;
    }
    send_response(fd, 200, "application/json; charset=utf-8",
                  out, (int)strlen(out), NULL);
    cJSON_free(out);
}

static void handle_ai_start(int fd)
{
#if CONFIG_BK_WSS_TRANS
    /* Let the app event thread own the WSS state machine; calling
     * beken_auto_run() from the HTTP thread races with wake/standby. */
    app_event_send_msg(APP_EVT_ASR_WAKEUP, 0);
    send_json_msg(fd, 200, true, "AI 会话启动中");
#else
    send_json_error(fd, 400, "AI start is only supported in WSS mode");
#endif
}

static void handle_ai_stop(int fd)
{
#if CONFIG_BK_WSS_TRANS
    /* Stop through the app event thread, same path as the close word. */
    app_event_send_msg(APP_EVT_ASR_STANDBY, 0);
#else
    agora_convoai_engine_stop();
#endif
    send_json_msg(fd, 200, true, "AI 会话已停止");
}

static int wait_readable(int fd, int seconds)
{
    fd_set rfds;
    struct timeval tv;

    FD_ZERO(&rfds);
    FD_SET(fd, &rfds);
    tv.tv_sec = seconds;
    tv.tv_usec = 0;
    return select(fd + 1, &rfds, NULL, NULL, &tv);
}

/* Case-insensitive prefix check (the header names are ASCII). */
static int ci_prefix(const char *s, const char *prefix)
{
    while (*prefix) {
        unsigned char a = (unsigned char)*s++;
        unsigned char b = (unsigned char)*prefix++;

        if (a >= 'A' && a <= 'Z') a = (unsigned char)(a + 32);
        if (b >= 'A' && b <= 'Z') b = (unsigned char)(b + 32);
        if (a != b) {
            return 0;
        }
    }
    return 1;
}

static int get_content_length(const char *req)
{
    const char *p = strstr(req, "\r\n");

    while (p) {
        p += 2;
        if (p[0] == '\r' && p[1] == '\n') {
            break;
        }
        if (ci_prefix(p, "Content-Length:")) {
            return atoi(p + 15);
        }
        p = strstr(p, "\r\n");
    }
    return 0;
}

static int get_header_value(const char *req, const char *name,
                            char *out, int out_len)
{
    const char *p = strstr(req, "\r\n");
    int name_len = (int)strlen(name);

    out[0] = 0;
    while (p) {
        p += 2;
        if (p[0] == '\r' && p[1] == '\n') {
            break;
        }
        if (ci_prefix(p, name)) {
            const char *v = p + name_len;
            const char *e = strstr(p, "\r\n");
            int n;

            while (*v == ' ' || *v == '\t') {
                v++;
            }
            n = e ? (int)(e - v) : (int)strlen(v);
            if (n >= out_len) {
                n = out_len - 1;
            }
            memcpy(out, v, n);
            out[n] = 0;
            return n;
        }
        p = strstr(p, "\r\n");
    }
    return 0;
}

static void get_query_value(const char *query, const char *key,
                            char *out, int out_len)
{
    int key_len = (int)strlen(key);
    const char *p;

    out[0] = 0;
    if (!query) {
        return;
    }
    p = query;
    while (p && *p) {
        if (strncmp(p, key, key_len) == 0 && p[key_len] == '=') {
            const char *v = p + key_len + 1;
            const char *e = strchr(v, '&');
            int n = e ? (int)(e - v) : (int)strlen(v);

            if (n >= out_len) {
                n = out_len - 1;
            }
            memcpy(out, v, n);
            out[n] = 0;
            return;
        }
        p = strchr(p, '&');
        if (p) {
            p++;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Access token                                                        */
/* ------------------------------------------------------------------ */

static int read_token(char *out, int out_len)
{
    int n;

    out[0] = 0;
    n = bk_config_read(HTTP_TOKEN_KEY, out, out_len);
    if (n <= 0) {
        out[0] = 0;
        return 0;
    }
    if (n >= out_len) {
        n = out_len - 1;
    }
    out[n] = 0;
    return n;
}

static bool token_is_set(void)
{
    char token[HTTP_TOKEN_MAX + 1];

    return read_token(token, sizeof(token)) > 0 && token[0] != 0;
}

static bool token_valid(const char *token)
{
    size_t i;
    size_t len = strlen(token);

    if (len > HTTP_TOKEN_MAX) {
        return false;
    }
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)token[i];
        if (!(isalnum(c) || c == '_' || c == '-' || c == '.')) {
            return false;
        }
    }
    return true;
}

static int write_token(const char *token)
{
    int len = (int)strlen(token);

    if (bk_config_write(HTTP_TOKEN_KEY, token, len + 1) != 0) {
        return -1;
    }
    bk_config_sync_flash();
    return 0;
}

static bool http_auth_ok(const char *req, const char *query)
{
    char saved[HTTP_TOKEN_MAX + 1];
    char got[HTTP_TOKEN_MAX + 1];

    if (!token_is_set()) {
        return true;
    }
    read_token(saved, sizeof(saved));
    get_header_value(req, "X-Auth-Token:", got, sizeof(got));
    if (got[0] == 0 && query) {
        get_query_value(query, "token", got, sizeof(got));
    }
    return strcmp(saved, got) == 0;
}

bool http_config_query_auth(const char *query)
{
    char saved[HTTP_TOKEN_MAX + 1];
    char got[HTTP_TOKEN_MAX + 1];

    if (!token_is_set()) {
        return true;
    }
    read_token(saved, sizeof(saved));
    get_query_value(query, "token", got, sizeof(got));
    return strcmp(saved, got) == 0;
}

/* ------------------------------------------------------------------ */
/* Status JSON                                                         */
/* ------------------------------------------------------------------ */

static cJSON *build_status_json(void)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *wifi, *bat, *audio, *mem, *ota;
    wifi_link_status_t link;
    netif_ip4_config_t ip4;
    bk_err_t ret;
    bool connected;
    uint16_t mv = 0;
    uint8_t pct = 0;
    uint32_t vol, vmax;

    if (!root) {
        return NULL;
    }

    cJSON_AddBoolToObject(root, "ok", 1);
    cJSON_AddStringToObject(root, "chip", "bk7258");
    cJSON_AddStringToObject(root, "fw_build", __DATE__ " " __TIME__);
    cJSON_AddNumberToObject(root, "uptime_ms", (double)rtos_get_time());

    memset(&link, 0, sizeof(link));
    ret = bk_wifi_sta_get_link_status(&link);
    connected = (ret == BK_OK) &&
                (link.state == WIFI_LINKSTATE_STA_CONNECTED ||
                 link.state == WIFI_LINKSTATE_STA_GOT_IP);

    wifi = cJSON_AddObjectToObject(root, "wifi");
    if (wifi) {
        cJSON_AddBoolToObject(wifi, "connected", connected);
        cJSON_AddStringToObject(wifi, "state",
                                connected ? "connected" :
                                (ret == BK_OK && link.state == WIFI_LINKSTATE_STA_CONNECTING
                                 ? "connecting" : "disconnected"));
        if (connected) {
            cJSON_AddStringToObject(wifi, "ssid", link.ssid);
            cJSON_AddNumberToObject(wifi, "rssi", link.rssi);
            cJSON_AddNumberToObject(wifi, "channel", link.channel);
        }

        memset(&ip4, 0, sizeof(ip4));
        if (bk_netif_get_ip4_config(NETIF_IF_STA, &ip4) == BK_OK) {
            cJSON_AddStringToObject(wifi, "ip", ip4.ip);
            cJSON_AddStringToObject(wifi, "mask", ip4.mask);
            cJSON_AddStringToObject(wifi, "gateway", ip4.gateway);
            cJSON_AddStringToObject(wifi, "dns", ip4.dns);
        }
    }

    bat = cJSON_AddObjectToObject(root, "battery");
    if (bat) {
        if (battery_get_voltage(&mv) == IOT_BATTERY_SUCCESS) {
            cJSON_AddNumberToObject(bat, "mv", mv);
        } else {
            cJSON_AddNullToObject(bat, "mv");
        }
        if (battery_get_charge_level(&pct) == IOT_BATTERY_SUCCESS) {
            cJSON_AddNumberToObject(bat, "percent", pct);
        } else {
            cJSON_AddNullToObject(bat, "percent");
        }
        cJSON_AddBoolToObject(bat, "charging", battery_if_is_charging());
    }

    audio = cJSON_AddObjectToObject(root, "audio");
    if (audio) {
        vol = volume_get_current();
        vmax = volume_get_level_count();
        if (vmax > 0) {
            vmax--;
        }
        cJSON_AddNumberToObject(audio, "volume", vol);
        cJSON_AddNumberToObject(audio, "volume_max", vmax);
    }

    mem = cJSON_AddObjectToObject(root, "mem");
    if (mem) {
        cJSON_AddNumberToObject(mem, "heap_free", (double)rtos_get_free_heap_size());
        cJSON_AddNumberToObject(mem, "heap_total", (double)rtos_get_total_heap_size());
        cJSON_AddNumberToObject(mem, "psram_free", (double)rtos_get_psram_free_heap_size());
        cJSON_AddNumberToObject(mem, "psram_total", (double)rtos_get_psram_total_heap_size());
    }

    ota = cJSON_AddObjectToObject(root, "ota");
    if (ota) {
        cJSON_AddBoolToObject(ota, "running", s_ota_running);
    }

#if defined(CONFIG_LED_BLINK) && CONFIG_LED_BLINK
    {
        cJSON *led = cJSON_AddObjectToObject(root, "led");

        if (led) {
            cJSON_AddBoolToObject(led, "red", led_app_get_red());
            cJSON_AddBoolToObject(led, "green", led_app_get_green());
            cJSON_AddBoolToObject(led, "manual", led_app_manual_enabled());
        }
    }
#endif

    return root;
}

#if defined(CONFIG_LED_BLINK) && CONFIG_LED_BLINK
/* ------------------------------------------------------------------ */
/* On-board LEDs (red = GPIO40, green = GPIO41)                        */
/* ------------------------------------------------------------------ */

static void send_led_json(int fd, const char *msg)
{
    cJSON *root = cJSON_CreateObject();
    char *out;

    if (!root) {
        send_json_error(fd, 500, "out of memory");
        return;
    }
    cJSON_AddBoolToObject(root, "ok", 1);
    cJSON_AddBoolToObject(root, "red", led_app_get_red());
    cJSON_AddBoolToObject(root, "green", led_app_get_green());
    cJSON_AddBoolToObject(root, "manual", led_app_manual_enabled());
    if (msg) {
        cJSON_AddStringToObject(root, "msg", msg);
    }
    out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!out) {
        send_json_error(fd, 500, "out of memory");
        return;
    }
    send_response(fd, 200, "application/json; charset=utf-8",
                  out, (int)strlen(out), NULL);
    cJSON_free(out);
}

static void handle_led_post(int fd, const char *body)
{
    cJSON *root, *red, *green, *manual;
    bool red_on = led_app_get_red();
    bool green_on = led_app_get_green();

    root = cJSON_Parse(body);
    if (!root) {
        send_json_error(fd, 400, "invalid json");
        return;
    }
    red = cJSON_GetObjectItemCaseSensitive(root, "red");
    green = cJSON_GetObjectItemCaseSensitive(root, "green");
    manual = cJSON_GetObjectItemCaseSensitive(root, "manual");

    if ((red && !cJSON_IsBool(red)) ||
        (green && !cJSON_IsBool(green)) ||
        (manual && !cJSON_IsBool(manual))) {
        cJSON_Delete(root);
        send_json_error(fd, 400, "red/green/manual must be boolean");
        return;
    }

    if (red) {
        red_on = cJSON_IsTrue(red) ? true : false;
    }
    if (green) {
        green_on = cJSON_IsTrue(green) ? true : false;
    }

    if (manual && !cJSON_IsTrue(manual) && !red && !green) {
        /* Release manual mode and let app_event redraw the status LEDs. */
        led_app_manual_enable(false);
#if CONFIG_APP_EVT
        app_event_send_msg(APP_EVT_POWER_ON, 0);
#endif
        cJSON_Delete(root);
        send_led_json(fd, "已恢复自动状态指示");
        return;
    }

    if (red || green || (manual && cJSON_IsTrue(manual))) {
        led_app_manual_set(red_on, green_on);
        cJSON_Delete(root);
        send_led_json(fd, "指示灯已更新（手动保持）");
        return;
    }

    cJSON_Delete(root);
    send_json_error(fd, 400, "nothing to do");
}
#endif

/* ------------------------------------------------------------------ */
/* Worker threads                                                      */
/* ------------------------------------------------------------------ */

static void wifi_apply_thread(beken_thread_arg_t arg)
{
    wifi_apply_req_t *req = (wifi_apply_req_t *)arg;
    wifi_sta_config_t cfg;
    bk_err_t ret;

    /* Give the HTTP response time to leave the socket before the STA
     * disconnects/reconnects. */
    rtos_delay_milliseconds(800);

    memset(&cfg, 0, sizeof(cfg));
    strncpy((char *)cfg.ssid, req->ssid, sizeof(cfg.ssid) - 1);
    strncpy((char *)cfg.password, req->password, sizeof(cfg.password) - 1);
#if CONFIG_STA_AUTO_RECONNECT
    cfg.auto_reconnect_count = 5;
    cfg.disable_auto_reconnect_after_disconnect = true;
#endif

    ret = bk_wifi_sta_set_config(&cfg);
    if (ret == BK_OK) {
        if (wifi_sta_is_started()) {
            ret = bk_wifi_sta_connect();
        } else {
            ret = bk_wifi_sta_start();
        }
    }
    if (ret == BK_OK) {
        ret = demo_save_network_auto_restart_info(NETIF_IF_STA, &cfg);
    }

    BK_LOGI(TAG, "wifi apply ssid=%s ret=%d", req->ssid, ret);

    os_free(req);
    s_wifi_busy = false;
    rtos_delete_thread(NULL);
}

static void ota_apply_thread(beken_thread_arg_t arg)
{
    char *url = (char *)arg;

    rtos_delay_milliseconds(600);
    BK_LOGI(TAG, "OTA start: %s", url);

    /* On success this function reboots the device and does not return. */
    bk_http_ota_download(url);

    BK_LOGE(TAG, "OTA download returned without reboot");
    os_free(url);
    s_ota_running = false;
    rtos_delete_thread(NULL);
}

static void reboot_thread(beken_thread_arg_t arg)
{
    (void)arg;
    rtos_delay_milliseconds(600);
    bk_reboot();
}

/* ------------------------------------------------------------------ */
/* Display text                                                        */
/* ------------------------------------------------------------------ */

static void handle_display_text_post(int fd, const char *body)
{
    const char *value = "你好";
    cJSON *root = NULL;
    cJSON *text;

    if (body && body[0]) {
        root = cJSON_Parse(body);
        if (!root) {
            send_json_error(fd, 400, "invalid json");
            return;
        }
        text = cJSON_GetObjectItemCaseSensitive(root, "text");
        if (text && !cJSON_IsString(text)) {
            cJSON_Delete(root);
            send_json_error(fd, 400, "text must be a string");
            return;
        }
        if (cJSON_IsString(text) && text->valuestring && text->valuestring[0]) {
            value = text->valuestring;
        }
    }

    /* Synchronous: returns after the media core has drawn the label.  LVGL
     * keeps its own copy of the string, so the JSON buffer can be freed. */
    lvgl_app_show_text(value);

    if (root) {
        cJSON_Delete(root);
    }
    send_json_msg(fd, 200, true, "文字已显示");
}

/* ------------------------------------------------------------------ */
/* Weather status                                                      */
/* ------------------------------------------------------------------ */

static void send_weather_json(int fd)
{
    weather_app_status_t st;
    cJSON *root;
    char *out;

    weather_app_get_status(&st);
    if (st.city[0] == 0) {
        weather_app_get_city(st.city, sizeof(st.city), NULL, 0);
    }

    root = cJSON_CreateObject();
    if (!root) {
        send_json_error(fd, 500, "out of memory");
        return;
    }

    cJSON_AddBoolToObject(root, "ok", st.ok);
    cJSON_AddBoolToObject(root, "busy", st.busy);
    cJSON_AddStringToObject(root, "error", st.error);
    cJSON_AddStringToObject(root, "city", st.city);
    cJSON_AddStringToObject(root, "city_id", st.city_id);
    cJSON_AddStringToObject(root, "text", st.text);
    cJSON_AddStringToObject(root, "temp", st.temp);
    cJSON_AddStringToObject(root, "humidity", st.humidity);
    cJSON_AddStringToObject(root, "date", st.date);
    cJSON_AddStringToObject(root, "week", st.week);
    cJSON_AddStringToObject(root, "lunar", st.lunar);
    cJSON_AddStringToObject(root, "update_time", st.update_time);
    cJSON_AddNumberToObject(root, "updated_ms", (double)st.updated_ms);

    out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!out) {
        send_json_error(fd, 500, "out of memory");
        return;
    }

    send_response(fd, 200, "application/json; charset=utf-8",
                  out, (int)strlen(out), NULL);
    cJSON_free(out);
}

static void send_city_json(int fd)
{
    char name[32];
    char id[24];
    cJSON *root;
    char *out;

    weather_app_get_city(name, sizeof(name), id, sizeof(id));

    root = cJSON_CreateObject();
    if (!root) {
        send_json_error(fd, 500, "out of memory");
        return;
    }

    cJSON_AddBoolToObject(root, "ok", 1);
    cJSON_AddStringToObject(root, "city", name);
    cJSON_AddStringToObject(root, "city_id", id);

    out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!out) {
        send_json_error(fd, 500, "out of memory");
        return;
    }

    send_response(fd, 200, "application/json; charset=utf-8",
                  out, (int)strlen(out), NULL);
    cJSON_free(out);
}

static void handle_city_post(int fd, const char *body)
{
    cJSON *root;
    cJSON *city;
    size_t len;

    if (!body || !body[0]) {
        send_json_error(fd, 400, "city is required");
        return;
    }

    root = cJSON_Parse(body);
    if (!root) {
        send_json_error(fd, 400, "invalid json");
        return;
    }

    city = cJSON_GetObjectItemCaseSensitive(root, "city");
    if (!cJSON_IsString(city) || !city->valuestring || city->valuestring[0] == 0) {
        cJSON_Delete(root);
        send_json_error(fd, 400, "city is required");
        return;
    }

    len = strlen(city->valuestring);
    if (len > 31) {
        cJSON_Delete(root);
        send_json_error(fd, 400, "city name too long");
        return;
    }

    if (!weather_app_request_city(city->valuestring)) {
        cJSON_Delete(root);
        send_json_error(fd, 503, "weather task is busy");
        return;
    }

    cJSON_Delete(root);
    send_json_msg(fd, 202, true, "城市查询中，稍后自动刷新天气");
}

/* ------------------------------------------------------------------ */
/* POST handlers                                                       */
/* ------------------------------------------------------------------ */

static void handle_wifi_post(int fd, const char *body)
{
    cJSON *root, *ssid, *pwd;
    wifi_apply_req_t *req;
    const char *password;
    size_t ssid_len, pwd_len;

    root = cJSON_Parse(body);
    if (!root) {
        send_json_error(fd, 400, "invalid json");
        return;
    }
    ssid = cJSON_GetObjectItemCaseSensitive(root, "ssid");
    pwd = cJSON_GetObjectItemCaseSensitive(root, "password");

    if (!cJSON_IsString(ssid) || !ssid->valuestring || ssid->valuestring[0] == 0) {
        cJSON_Delete(root);
        send_json_error(fd, 400, "ssid is required");
        return;
    }
    ssid_len = strlen(ssid->valuestring);
    if (ssid_len > 32) {
        cJSON_Delete(root);
        send_json_error(fd, 400, "ssid too long");
        return;
    }
    if (pwd && !cJSON_IsString(pwd)) {
        cJSON_Delete(root);
        send_json_error(fd, 400, "password must be a string");
        return;
    }
    password = (pwd && cJSON_IsString(pwd) && pwd->valuestring) ? pwd->valuestring : "";
    pwd_len = strlen(password);    if (pwd_len > 64) {
        cJSON_Delete(root);
        send_json_error(fd, 400, "password too long");
        return;
    }
    if (s_wifi_busy) {
        cJSON_Delete(root);
        send_json_error(fd, 503, "another wifi update is in progress");
        return;
    }

    req = (wifi_apply_req_t *)os_malloc(sizeof(*req));
    if (!req) {
        cJSON_Delete(root);
        send_json_error(fd, 500, "out of memory");
        return;
    }
    memset(req, 0, sizeof(*req));
    strncpy(req->ssid, ssid->valuestring, sizeof(req->ssid) - 1);
    strncpy(req->password, password, sizeof(req->password) - 1);
    cJSON_Delete(root);

    s_wifi_busy = true;
    if (rtos_create_thread(NULL, BEKEN_APPLICATION_PRIORITY, "http_wifi",
                           wifi_apply_thread, 4096, req) != kNoErr) {
        s_wifi_busy = false;
        os_free(req);
        send_json_error(fd, 500, "create wifi task failed");
        return;
    }
    send_json_msg(fd, 200, true, "正在连接，设备可能短暂离线");
}

static void handle_volume_post(int fd, const char *body)
{
    cJSON *root, *level;
    uint32_t vmax;
    double value;

    root = cJSON_Parse(body);
    if (!root) {
        send_json_error(fd, 400, "invalid json");
        return;
    }
    level = cJSON_GetObjectItemCaseSensitive(root, "level");
    vmax = volume_get_level_count();
    if (vmax > 0) {
        vmax--;
    }
    if (!cJSON_IsNumber(level) || level->valuedouble < 0 ||
        level->valuedouble > (double)vmax ||
        level->valuedouble != (double)(int)level->valuedouble) {
        cJSON_Delete(root);
        send_json_error(fd, 400, "level out of range");
        return;
    }
    value = level->valuedouble;
    cJSON_Delete(root);

    volume_set_abs((uint8_t)value, 1);
    bk_config_sync_flash();
    send_json_volume(fd, (int)value);
}

static void handle_ota_post(int fd, const char *body)
{
    cJSON *root, *url;
    char *copy;
    size_t len;

    if (s_ota_running) {
        send_json_error(fd, 503, "OTA already running");
        return;
    }
    root = cJSON_Parse(body);
    if (!root) {
        send_json_error(fd, 400, "invalid json");
        return;
    }
    url = cJSON_GetObjectItemCaseSensitive(root, "url");
    if (!cJSON_IsString(url) || !url->valuestring) {
        cJSON_Delete(root);
        send_json_error(fd, 400, "url is required");
        return;
    }
    len = strlen(url->valuestring);
    if (len < 7 || len > HTTP_OTA_URL_MAX ||
        strncmp(url->valuestring, "http://", 7) != 0) {
        cJSON_Delete(root);
        send_json_error(fd, 400, "only http:// urls are supported");
        return;
    }
    {
        size_t i;
        for (i = 0; i < len; i++) {
            unsigned char c = (unsigned char)url->valuestring[i];
            if (c <= ' ' || c == 0x7f) {
                cJSON_Delete(root);
                send_json_error(fd, 400, "url contains invalid characters");
                return;
            }
        }
    }

    copy = (char *)os_malloc(len + 1);
    if (!copy) {
        cJSON_Delete(root);
        send_json_error(fd, 500, "out of memory");
        return;
    }
    memcpy(copy, url->valuestring, len + 1);
    cJSON_Delete(root);

    s_ota_running = true;
    if (rtos_create_thread(NULL, BEKEN_APPLICATION_PRIORITY, "http_ota",
                           ota_apply_thread, 6144, copy) != kNoErr) {
        s_ota_running = false;
        os_free(copy);
        send_json_error(fd, 500, "create ota task failed");
        return;
    }
    send_json_msg(fd, 202, true, "OTA 已启动，完成后设备将重启");
}

static void handle_reboot_post(int fd)
{
    if (rtos_create_thread(NULL, BEKEN_APPLICATION_PRIORITY, "http_reboot",
                           reboot_thread, 2048, NULL) != kNoErr) {
        send_json_error(fd, 500, "create reboot task failed");
        return;
    }
    send_json_msg(fd, 200, true, "设备正在重启");
}

static void handle_token_post(int fd, const char *body)
{
    cJSON *root, *token;
    bool enabled;

    root = cJSON_Parse(body);
    if (!root) {
        send_json_error(fd, 400, "invalid json");
        return;
    }
    token = cJSON_GetObjectItemCaseSensitive(root, "token");
    if (!cJSON_IsString(token) || !token->valuestring) {
        cJSON_Delete(root);
        send_json_error(fd, 400, "token is required");
        return;
    }
    if (!token_valid(token->valuestring)) {
        cJSON_Delete(root);
        send_json_error(fd, 400, "token must be 0-32 chars of [A-Za-z0-9._-]");
        return;
    }
    enabled = token->valuestring[0] != 0;
    if (write_token(token->valuestring) != 0) {
        cJSON_Delete(root);
        send_json_error(fd, 500, "save token failed");
        return;
    }
    cJSON_Delete(root);
    send_json_msg(fd, 200, true, enabled ? "令牌已设置" : "令牌已清除");
}

/* ------------------------------------------------------------------ */
/* One-shot file fetch to the SD NAND VFS                              */
/* ------------------------------------------------------------------ */

static int parse_http_url(const char *url, char *host, int host_size,
                          int *port, const char **path)
{
    const char *p, *slash, *colon;
    int n;

    if (strncmp(url, "http://", 7) != 0) {
        return -1;
    }

    p = url + 7;
    slash = strchr(p, '/');
    if (slash == NULL) {
        return -1;
    }

    colon = memchr(p, ':', (size_t)(slash - p));
    n = colon ? (int)(colon - p) : (int)(slash - p);
    if (n <= 0 || n >= host_size) {
        return -1;
    }

    memcpy(host, p, n);
    host[n] = 0;
    *port = colon ? atoi(colon + 1) : 80;
    *path = slash;
    return 0;
}

static int http_fetch_to_vfs_ex(const char *method, const char *url,
                                const char *token,
                                const char *body, int body_len,
                                const char *vfs_path,
                                char *err, int err_size)
{
    char host[64];
    const char *path;
    int port = 80;
    struct hostent *he;
    struct sockaddr_in addr;
    struct timeval tv;
    int fd = -1;
    int vfd = -1;
    char req[1024];
    static char buf[1024];
    static char header[1024];
    int header_len = 0;
    int body_off = -1;
    int total = 0;
    int ret = -1;

    if (parse_http_url(url, host, sizeof(host), &port, &path) != 0 ||
        port <= 0 || port > 65535) {
        snprintf(err, err_size, "only http://host/path is supported");
        return -1;
    }

    he = gethostbyname(host);
    if (he == NULL) {
        snprintf(err, err_size, "resolve host failed");
        return -1;
    }

    fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        snprintf(err, err_size, "socket failed");
        return -1;
    }

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    memcpy(&addr.sin_addr, he->h_addr, he->h_length);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        snprintf(err, err_size, "connect failed");
        goto out;
    }

    tv.tv_sec = 10;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    if (body && body_len > 0) {
        snprintf(req, sizeof(req),
                 "%s %s HTTP/1.0\r\n"
                 "Host: %s\r\n"
                 "Authorization: Bearer %s\r\n"
                 "Content-Type: application/json\r\n"
                 "Content-Length: %d\r\n"
                 "Connection: close\r\n\r\n",
                 method, path, host, token ? token : "", body_len);
        if (send(fd, req, (int)strlen(req), 0) != (int)strlen(req)) {
            snprintf(err, err_size, "send request failed");
            goto out;
        }
        if (send(fd, body, body_len, 0) != body_len) {
            snprintf(err, err_size, "send body failed");
            goto out;
        }
    } else {
        snprintf(req, sizeof(req),
                 "%s %s HTTP/1.0\r\nHost: %s\r\nConnection: close\r\n\r\n",
                 method, path, host);
        if (send(fd, req, (int)strlen(req), 0) != (int)strlen(req)) {
            snprintf(err, err_size, "send request failed");
            goto out;
        }
    }

    while (header_len < (int)sizeof(header) - 1) {
        int n = recv(fd, header + header_len,
                     sizeof(header) - 1 - header_len, 0);
        char *end;

        if (n <= 0) {
            break;
        }
        header_len += n;
        header[header_len] = 0;
        end = strstr(header, "\r\n\r\n");
        if (end) {
            body_off = (int)(end + 4 - header);
            break;
        }
    }

    if (body_off < 0) {
        snprintf(err, err_size, "incomplete HTTP header");
        goto out;
    }
    if (strncmp(header, "HTTP/1.", 7) != 0 || atoi(header + 9) != 200) {
        snprintf(err, err_size, "HTTP status %d", atoi(header + 9));
        goto out;
    }

    vfd = bk_vfs_open(vfs_path, O_WRONLY | O_CREAT | O_TRUNC);
    if (vfd < 0) {
        snprintf(err, err_size, "open vfs failed");
        goto out;
    }

    if (header_len > body_off) {
        int n = header_len - body_off;

        if (bk_vfs_write(vfd, header + body_off, n) != n) {
            snprintf(err, err_size, "write vfs failed");
            goto out;
        }
        total += n;
    }

    for (;;) {
        int n = recv(fd, buf, sizeof(buf), 0);

        if (n < 0) {
            snprintf(err, err_size, "receive failed");
            goto out;
        }
        if (n == 0) {
            break;
        }
        if (bk_vfs_write(vfd, buf, n) != n) {
            snprintf(err, err_size, "write vfs failed");
            goto out;
        }
        total += n;
        if (total > 2 * 1024 * 1024) {
            snprintf(err, err_size, "file too large");
            goto out;
        }
    }

    if (total == 0) {
        snprintf(err, err_size, "empty file");
        goto out;
    }

    snprintf(err, err_size, "OK");
    ret = 0;

out:
    if (vfd >= 0) {
        bk_vfs_close(vfd);
        if (ret != 0) {
            bk_vfs_unlink(vfs_path);
        }
    }
    if (fd >= 0) {
        close(fd);
    }
    return ret;
}

static void handle_fs_fetch_post(int fd, const char *body)
{
    cJSON *root, *url, *path;
    char err[96];

    root = cJSON_Parse(body);
    if (!root) {
        send_json_error(fd, 400, "invalid json");
        return;
    }

    url = cJSON_GetObjectItemCaseSensitive(root, "url");
    path = cJSON_GetObjectItemCaseSensitive(root, "path");
    if (!cJSON_IsString(url) || !cJSON_IsString(path) ||
        url->valuestring[0] == 0 || path->valuestring[0] != '/') {
        cJSON_Delete(root);
        send_json_error(fd, 400, "url and absolute path are required");
        return;
    }

    if (http_fetch_to_vfs_ex("GET", url->valuestring, NULL, NULL, 0,
                             path->valuestring, err, sizeof(err)) != 0) {
        cJSON_Delete(root);
        send_json_error(fd, 502, err);
        return;
    }

    cJSON_Delete(root);
    send_json_msg(fd, 200, true, "文件已写入 SD NAND");
}

static void handle_ai_voice_test(int fd)
{
    char server[AGORA_CONVOAI_SERVER_URL_SIZE];
    char token[AGORA_CONVOAI_REQUEST_TOKEN_SIZE];
    char url[AGORA_CONVOAI_SERVER_URL_SIZE + 64];
    char params[AGORA_CONVOAI_AGENT_PARAMS_SIZE];
    const char *body;
    char err[96];
    size_t len;

    agora_convoai_server_url_read(server);
    agora_convoai_request_token_persistence_read(token);
    if (server[0] == 0) {
        send_json_error(fd, 400, "agent server not configured");
        return;
    }
    if (strncmp(server, "ws://", 5) == 0) {
        char http_server[AGORA_CONVOAI_SERVER_URL_SIZE];
        snprintf(http_server, sizeof(http_server), "http://%s", server + 5);
        snprintf(server, sizeof(server), "%s", http_server);
    } else if (strncmp(server, "wss://", 6) == 0) {
        char https_server[AGORA_CONVOAI_SERVER_URL_SIZE];
        snprintf(https_server, sizeof(https_server), "https://%s", server + 6);
        snprintf(server, sizeof(server), "%s", https_server);
    }
    if (strncmp(server, "http://", 7) != 0) {
        send_json_error(fd, 400, "voice test requires http:// agent server");
        return;
    }
    len = strlen(server);
    while (len > 0 && server[len - 1] == '/') {
        server[--len] = 0;
    }
    snprintf(url, sizeof(url), "%s/device/voice-test", server);

    agora_convoai_agent_params_read(params);
    body = (params[0] == '{') ? params : "{}";

    if (http_fetch_to_vfs_ex("POST", url, token, body, (int)strlen(body),
                             "/voice_test.wav", err, sizeof(err)) != 0) {
        send_json_error(fd, 502, err);
        return;
    }
    if (app_play_prompt_tone_file("/voice_test.wav") != BK_OK) {
        send_json_error(fd, 500, "play test voice failed");
        return;
    }
    send_json_msg(fd, 200, true, "测试语音已开始播放，请确认扬声器有声音");
}

/* ------------------------------------------------------------------ */
/* Request dispatcher                                                  */
/* ------------------------------------------------------------------ */

static void http_handle_client(int fd, const struct sockaddr_in *peer)
{
    char req[HTTP_REQ_MAX];
    char method[8];
    char raw_path[192];
    char *path, *query;
    char *body;
    char *header_end;
    int total = 0;
    int content_length = 0;
    int have;
    const char *peer_ip = inet_ntoa(peer->sin_addr);

    for (;;) {
        int n;

        if (total >= (int)sizeof(req) - 1) {
            send_json_error(fd, 413, "request too large");
            return;
        }
        if (wait_readable(fd, 3) <= 0) {
            break;
        }
        n = recv(fd, req + total, sizeof(req) - 1 - total, 0);
        if (n <= 0) {
            break;
        }
        total += n;
        req[total] = 0;

        header_end = strstr(req, "\r\n\r\n");
        if (header_end) {
            content_length = get_content_length(req);
            if (content_length < 0 || content_length > HTTP_BODY_MAX) {
                send_json_error(fd, 413, "body too large");
                return;
            }
            have = total - (int)((header_end + 4) - req);
            if (have >= content_length) {
                break;
            }
        }
    }

    if (total <= 0) {
        return;
    }
    header_end = strstr(req, "\r\n\r\n");
    if (!header_end) {
        send_json_error(fd, 400, "incomplete request");
        return;
    }
    content_length = get_content_length(req);
    if (content_length < 0 || content_length > HTTP_BODY_MAX) {
        send_json_error(fd, 413, "body too large");
        return;
    }
    body = header_end + 4;
    have = total - (int)(body - req);
    if (have < content_length) {
        send_json_error(fd, 400, "incomplete body");
        return;
    }
    body[content_length] = 0;

    if (sscanf(req, "%7s %191s %*s", method, raw_path) != 2) {
        send_json_error(fd, 400, "bad request line");
        return;
    }

    path = raw_path;
    query = strchr(path, '?');
    if (query) {
        *query++ = 0;
    }

    /* The panel and the auth probe are public; all other API calls honour
     * the optional access token. */
    if (strncmp(path, "/api/", 5) == 0 && strcmp(path, "/api/ping") != 0) {
        if (!http_auth_ok(req, query)) {
            send_json_error(fd, 401, "unauthorized");
            return;
        }
    }

    if (strcmp(method, "GET") == 0) {
        if (strcmp(path, "/") == 0 || strcmp(path, "/index.html") == 0) {
            send_response(fd, 200, "text/html; charset=utf-8",
                          s_index_html, (int)sizeof(s_index_html) - 1, NULL);
            return;
        }
        if (strcmp(path, "/favicon.ico") == 0) {
            send_empty(fd, 204);
            return;
        }
#if defined(CONFIG_HTTP_CAMERA) && CONFIG_HTTP_CAMERA
        if (strcmp(path, "/api/camera/status") == 0) {
            cJSON *root = cJSON_CreateObject();
            http_camera_status_t st;
            char *out;

            if (!root) {
                send_json_error(fd, 500, "out of memory");
                return;
            }
            http_camera_get_status(&st);
            cJSON_AddBoolToObject(root, "ok", 1);
            cJSON_AddBoolToObject(root, "available", st.available);
            cJSON_AddBoolToObject(root, "preview_active", st.preview_active);
            cJSON_AddBoolToObject(root, "agora_video", st.agora_video);
            cJSON_AddNumberToObject(root, "stream_port", CONFIG_HTTP_CAMERA_PORT);
            out = cJSON_PrintUnformatted(root);
            cJSON_Delete(root);
            if (!out) {
                send_json_error(fd, 500, "out of memory");
                return;
            }
            send_response(fd, 200, "application/json; charset=utf-8",
                          out, (int)strlen(out), NULL);
            cJSON_free(out);
            return;
        }
#endif
        if (strcmp(path, "/api/ai/config") == 0) {
            handle_ai_config_get(fd);
            return;
        }
        if (strcmp(path, "/api/display/text") == 0) {
            handle_display_text_post(fd, NULL);
            return;
        }
        if (strcmp(path, "/api/display/weather") == 0) {
            bool started = weather_app_request_refresh();
            send_json_msg(fd, started ? 202 : 200, true,
                          started ? "天气更新中" : "天气更新已在进行中");
            return;
        }
        if (strcmp(path, "/api/weather") == 0) {
            send_weather_json(fd);
            return;
        }
        if (strcmp(path, "/api/weather/city") == 0) {
            send_city_json(fd);
            return;
        }
#if defined(CONFIG_LED_BLINK) && CONFIG_LED_BLINK
        if (strcmp(path, "/api/led") == 0) {
            send_led_json(fd, NULL);
            return;
        }
#endif
        if (strcmp(path, "/api/status") == 0) {
            cJSON *root = build_status_json();
            char *out;

            if (!root) {
                send_json_error(fd, 500, "out of memory");
                return;
            }
            out = cJSON_PrintUnformatted(root);
            cJSON_Delete(root);
            if (!out) {
                send_json_error(fd, 500, "out of memory");
                return;
            }
            send_response(fd, 200, "application/json; charset=utf-8",
                          out, (int)strlen(out), NULL);
            cJSON_free(out);
            return;
        }
        if (strcmp(path, "/api/ping") == 0) {
            cJSON *root = cJSON_CreateObject();
            char *out;

            if (!root) {
                send_json_error(fd, 500, "out of memory");
                return;
            }
            cJSON_AddBoolToObject(root, "ok", 1);
            cJSON_AddBoolToObject(root, "auth_required", token_is_set());
            cJSON_AddNumberToObject(root, "port", CONFIG_HTTP_CONFIG_SERVER_PORT);
            out = cJSON_PrintUnformatted(root);
            cJSON_Delete(root);
            if (!out) {
                send_json_error(fd, 500, "out of memory");
                return;
            }
            send_response(fd, 200, "application/json; charset=utf-8",
                          out, (int)strlen(out), NULL);
            cJSON_free(out);
            return;
        }
        send_json_error(fd, 404, "not found");
        return;
    }

    if (strcmp(method, "POST") == 0) {
        BK_LOGI(TAG, "POST %s from %s", path, peer_ip);
        if (strcmp(path, "/api/wifi") == 0) {
            handle_wifi_post(fd, body);
            return;
        }
        if (strcmp(path, "/api/volume") == 0) {
            handle_volume_post(fd, body);
            return;
        }
#if defined(CONFIG_LED_BLINK) && CONFIG_LED_BLINK
        if (strcmp(path, "/api/led") == 0) {
            handle_led_post(fd, body);
            return;
        }
#endif
        if (strcmp(path, "/api/ota") == 0) {
            handle_ota_post(fd, body);
            return;
        }
        if (strcmp(path, "/api/reboot") == 0) {
            handle_reboot_post(fd);
            return;
        }
        if (strcmp(path, "/api/token") == 0) {
            handle_token_post(fd, body);
            return;
        }
        if (strcmp(path, "/api/ai/config") == 0) {
            handle_ai_config_post(fd, body);
            return;
        }
        if (strcmp(path, "/api/ai/test") == 0) {
            handle_ai_test(fd);
            return;
        }
        if (strcmp(path, "/api/ai/voice-test") == 0) {
            handle_ai_voice_test(fd);
            return;
        }
        if (strcmp(path, "/api/ai/start") == 0) {
            handle_ai_start(fd);
            return;
        }
        if (strcmp(path, "/api/ai/stop") == 0) {
            handle_ai_stop(fd);
            return;
        }
        if (strcmp(path, "/api/weather/city") == 0) {
            handle_city_post(fd, body);
            return;
        }
        if (strcmp(path, "/api/display/text") == 0) {
            handle_display_text_post(fd, body);
            return;
        }
        if (strcmp(path, "/api/fs/fetch") == 0) {
            handle_fs_fetch_post(fd, body);
            return;
        }
#if defined(CONFIG_HTTP_CAMERA) && CONFIG_HTTP_CAMERA
        if (strcmp(path, "/api/camera/stop") == 0) {
            http_camera_request_stop();
            send_json_msg(fd, 200, true, "摄像头已停止");
            return;
        }
#endif
        send_json_error(fd, 404, "not found");
        return;
    }

    send_response(fd, 405, "application/json; charset=utf-8",
                  "{\"ok\":false,\"msg\":\"method not allowed\"}",
                  (int)strlen("{\"ok\":false,\"msg\":\"method not allowed\"}"),
                  "Allow: GET, POST\r\n");
}

/* ------------------------------------------------------------------ */
/* Server task                                                         */
/* ------------------------------------------------------------------ */

static void http_server_thread(beken_thread_arg_t arg)
{
    int listen_fd = -1;
    int opt = 1;
    int attempt;
    bool listening = false;
    struct sockaddr_in addr;

    (void)arg;

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(CONFIG_HTTP_CONFIG_SERVER_PORT);

    /* lwIP should already be up when user_app_main() runs, but retry a few
     * times so a transient socket/bind failure does not disable the panel
     * until the next reboot. */
    for (attempt = 0; attempt < 10; attempt++) {
        if (listen_fd >= 0) {
            close(listen_fd);
            listen_fd = -1;
        }
        listen_fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listen_fd < 0) {
            BK_LOGW(TAG, "socket() failed, retry %d", attempt + 1);
            rtos_delay_milliseconds(1000);
            continue;
        }

        setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

        if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
            BK_LOGW(TAG, "bind() port %d failed, retry %d",
                    CONFIG_HTTP_CONFIG_SERVER_PORT, attempt + 1);
            rtos_delay_milliseconds(1000);
            continue;
        }
        if (listen(listen_fd, 2) < 0) {
            BK_LOGW(TAG, "listen() failed, retry %d", attempt + 1);
            rtos_delay_milliseconds(1000);
            continue;
        }
        listening = true;
        break;
    }

    if (!listening) {
        BK_LOGE(TAG, "HTTP config server could not start");
        goto exit;
    }

    BK_LOGI(TAG, "HTTP config server listening on port %d",
            CONFIG_HTTP_CONFIG_SERVER_PORT);

    for (;;) {
        fd_set rfds;
        struct timeval tv;
        struct sockaddr_in peer;
        socklen_t peer_len = sizeof(peer);
        int fd;
        int ret;

        FD_ZERO(&rfds);
        FD_SET(listen_fd, &rfds);
        tv.tv_sec = 1;
        tv.tv_usec = 0;

        ret = select(listen_fd + 1, &rfds, NULL, NULL, &tv);
        if (ret <= 0) {
            continue;
        }
        if (!FD_ISSET(listen_fd, &rfds)) {
            continue;
        }

        fd = accept(listen_fd, (struct sockaddr *)&peer, &peer_len);
        if (fd < 0) {
            continue;
        }
        http_handle_client(fd, &peer);
        close(fd);
    }

exit:
    if (listen_fd >= 0) {
        close(listen_fd);
    }
    BK_LOGE(TAG, "HTTP config server stopped");
    s_started = false;
    rtos_delete_thread(NULL);
}

int http_config_server_start(void)
{
    if (s_started) {
        return BK_OK;
    }
    s_started = true;
    if (rtos_create_thread(NULL, BEKEN_APPLICATION_PRIORITY, "http_cfg",
                           http_server_thread, 12288, 0) != kNoErr) {
        s_started = false;
        BK_LOGE(TAG, "create http task failed");
        return BK_FAIL;
    }
    return BK_OK;
}

#endif /* CONFIG_HTTP_CONFIG_SERVER && CONFIG_SYS_CPU0 */
