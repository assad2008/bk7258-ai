/*
 * Weather + date display for beken_genie.
 *
 * Data source: QWeather (和风天气) v7 "weather/now", using the same account
 * and city as the esp32-yee-clock reference project.  Authentication is an
 * Ed25519 signed JWT (RFC 8032), generated on-device with the vendored
 * TweetNaCl code.  HTTPS is provided by the Armino webclient/TLS component.
 *
 * The HTTP server task never blocks on the network: it starts this worker
 * thread and polls weather_app_get_status().
 */

#include <common/sys_config.h>

#if defined(CONFIG_SYS_CPU0) && CONFIG_SYS_CPU0

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <netdb.h>
#include <lwip/sockets.h>

#include <common/bk_include.h>
#include <components/system.h>
#include <components/log.h>
#include <os/os.h>
#include <os/mem.h>
#include <modules/wifi.h>
#include <components/webclient.h>

#include "wifi_v2.h"
#include "cJSON.h"
#include "bk_ef.h"
#include "weather_app.h"
#include "app_event.h"
#include "lvgl_ui.h"
#include "tweetnacl.h"
#include "miniz_tinfl.h"

#define TAG "weather"

#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGW(...) BK_LOGW(TAG, ##__VA_ARGS__)
#define LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)

/* ------------------------------------------------------------------ */
/* QWeather configuration (same account as esp32-yee-clock)            */
/* ------------------------------------------------------------------ */

#define QW_HOST          "nn2pfwt5dn.re.qweatherapi.com"
#define QW_CITY_ID       "101110101"    /* 西安，默认值 */
#define QW_CITY_NAME     "西安"

#define WEATHER_CITY_ID_KEY    "w_city_id"
#define WEATHER_CITY_NAME_KEY  "w_city_name"
#define QW_KEY_ID        "CFB4PC45EX"
#define QW_PROJECT_ID    "2B2F53PB94"

/* Ed25519 PKCS#8 private key, base64 (the last 32 decoded bytes are the
 * RFC 8032 seed). */
static const char qw_private_key_b64[] =
    "MC4CAQAwBQYDK2VwBCIEIGaT8rhzgyb0dYFe2+iau8pVy61aj/Y3hpWZL6kRupFE";

#define WEATHER_THREAD_STACK     12288
#define WEATHER_JSON_MAX         6144
#define WEATHER_JWT_MAX          640

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

static int b64_decode(const char *in, uint8_t *out, int out_size)
{
    int val = 0, bits = 0, o = 0;

    for (; *in; in++) {
        char c = *in;
        int d;

        if (c >= 'A' && c <= 'Z') d = c - 'A';
        else if (c >= 'a' && c <= 'z') d = c - 'a' + 26;
        else if (c >= '0' && c <= '9') d = c - '0' + 52;
        else if (c == '+' || c == '-') d = 62;
        else if (c == '/' || c == '_') d = 63;
        else if (c == '=') break;
        else continue;

        val = (val << 6) | d;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (o >= out_size) return -1;
            out[o++] = (uint8_t)((val >> bits) & 0xff);
        }
    }
    return o;
}

static int b64url_encode(const uint8_t *src, int len, char *out, int out_size)
{
    static const char tab[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    int i, o = 0;

    for (i = 0; i < len; i += 3) {
        uint32_t v = (uint32_t)src[i] << 16;

        if (i + 1 < len) v |= (uint32_t)src[i + 1] << 8;
        if (i + 2 < len) v |= (uint32_t)src[i + 2];

        if (o + 4 >= out_size) return -1;
        out[o++] = tab[(v >> 18) & 63];
        out[o++] = tab[(v >> 12) & 63];
        if (i + 1 < len) out[o++] = tab[(v >> 6) & 63];
        if (i + 2 < len) out[o++] = tab[v & 63];
    }

    if (o >= out_size) return -1;
    out[o] = 0;
    return o;
}

static int url_encode(const char *src, char *out, int out_size)
{
    static const char hex[] = "0123456789ABCDEF";
    int o = 0;

    while (*src) {
        unsigned char c = (unsigned char)*src++;

        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            if (o + 1 >= out_size) return -1;
            out[o++] = (char)c;
        } else {
            if (o + 3 >= out_size) return -1;
            out[o++] = '%';
            out[o++] = hex[c >> 4];
            out[o++] = hex[c & 0x0f];
        }
    }

    if (o >= out_size) return -1;
    out[o] = 0;
    return o;
}

/* ------------------------------------------------------------------ */
/* City configuration (easyflash)                                      */
/* ------------------------------------------------------------------ */

static char s_city_id[24];
static char s_city_name[32];

static void city_load(void)
{
    int n;

    if (s_city_id[0]) {
        return;
    }

    n = bk_get_env_enhance(WEATHER_CITY_ID_KEY, s_city_id, sizeof(s_city_id) - 1);
    if (n <= 0 || s_city_id[0] == 0) {
        snprintf(s_city_id, sizeof(s_city_id), "%s", QW_CITY_ID);
    }
    s_city_id[sizeof(s_city_id) - 1] = 0;

    n = bk_get_env_enhance(WEATHER_CITY_NAME_KEY, s_city_name, sizeof(s_city_name) - 1);
    if (n <= 0 || s_city_name[0] == 0) {
        snprintf(s_city_name, sizeof(s_city_name), "%s", QW_CITY_NAME);
    }
    s_city_name[sizeof(s_city_name) - 1] = 0;
}

static void city_store(const char *id, const char *name)
{
    if (id == NULL || name == NULL || id[0] == 0 || name[0] == 0) {
        return;
    }

    snprintf(s_city_id, sizeof(s_city_id), "%s", id);
    snprintf(s_city_name, sizeof(s_city_name), "%s", name);

    bk_set_env_enhance(WEATHER_CITY_ID_KEY, s_city_id, strlen(s_city_id) + 1);
    bk_set_env_enhance(WEATHER_CITY_NAME_KEY, s_city_name, strlen(s_city_name) + 1);
}

void weather_app_get_city(char *name, int name_size, char *id, int id_size)
{
    city_load();

    if (name && name_size > 0) {
        snprintf(name, name_size, "%s", s_city_name);
    }
    if (id && id_size > 0) {
        snprintf(id, id_size, "%s", s_city_id);
    }
}

/* 0 = Sunday. */
static int weekday_from_ymd(int y, int m, int d)
{
    static const int t[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};

    if (m < 3) y -= 1;
    return (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;
}

/* ------------------------------------------------------------------ */
/* Chinese lunar calendar (1900-2100)                                  */
/* ------------------------------------------------------------------ */

static const uint32_t lunar_info[201] = {
    0x04bd8,0x04ae0,0x0a570,0x054d5,0x0d260,0x0d950,0x16554,0x056a0,0x09ad0,0x055d2,
    0x04ae0,0x0a5b6,0x0a4d0,0x0d250,0x1d255,0x0b540,0x0d6a0,0x0ada2,0x095b0,0x14977,
    0x04970,0x0a4b0,0x0b4b5,0x06a50,0x06d40,0x1ab54,0x02b60,0x09570,0x052f2,0x04970,
    0x06566,0x0d4a0,0x0ea50,0x06e95,0x05ad0,0x02b60,0x186e3,0x092e0,0x1c8d7,0x0c950,
    0x0d4a0,0x1d8a6,0x0b550,0x056a0,0x1a5b4,0x025d0,0x092d0,0x0d2b2,0x0a950,0x0b557,
    0x06ca0,0x0b550,0x15355,0x04da0,0x0a5d0,0x14573,0x052d0,0x0a9a8,0x0e950,0x06aa0,
    0x0aea6,0x0ab50,0x04b60,0x0aae4,0x0a570,0x05260,0x0f263,0x0d950,0x05b57,0x056a0,
    0x096d0,0x04dd5,0x04ad0,0x0a4d0,0x0d4d4,0x0d250,0x0d558,0x0b540,0x0b5a0,0x195a6,
    0x095b0,0x049b0,0x0a974,0x0a4b0,0x0b27a,0x06a50,0x06d40,0x0af46,0x0ab60,0x09570,
    0x04af5,0x04970,0x064b0,0x074a3,0x0ea50,0x06b58,0x055c0,0x0ab60,0x096d5,0x092e0,
    0x0c960,0x0d954,0x0d4a0,0x0da50,0x07552,0x056a0,0x0abb7,0x025d0,0x092d0,0x0cab5,
    0x0a950,0x0b4a0,0x0baa4,0x0ad50,0x055d9,0x04ba0,0x0a5b0,0x15176,0x052b0,0x0a930,
    0x07954,0x06aa0,0x0ad50,0x05b52,0x04b60,0x0a6e6,0x0a4e0,0x0d260,0x0ea65,0x0d530,
    0x05aa0,0x076a3,0x096d0,0x04bd7,0x04ad0,0x0a4d0,0x1d0b6,0x0d250,0x0d520,0x0dd45,
    0x0b5a0,0x056d0,0x055b2,0x049b0,0x0a577,0x0a4b0,0x0aa50,0x1b255,0x06d20,0x0ada0,
    0x04b63,0x0937f,0x049f8,0x04970,0x064b0,0x068a6,0x0ea5f,0x06b20,0x0a6c4,0x0aaef,
    0x092e0,0x0d2e3,0x0c960,0x0d557,0x0d4a0,0x0da50,0x05d55,0x056a0,0x0a6d0,0x055d4,
    0x052d0,0x0a9b8,0x0a950,0x0b4a0,0x0b6a6,0x0ad50,0x055a0,0x0aba4,0x0a5b0,0x052b0,
    0x0b273,0x06930,0x07337,0x06aa0,0x0ad50,0x14b55,0x04b60,0x0a570,0x054e4,0x0d160,
    0x0e968,0x0d520,0x0daa0,0x16aa6,0x056d0,0x04ae0,0x0a9d4,0x0a2d0,0x0d150,0x0f252,0x0d520
};

static int lunar_leap_month(int year)
{
    return (int)(lunar_info[year - 1900] & 0x0f);
}

static int lunar_leap_days(int year)
{
    return (lunar_info[year - 1900] & 0x10000) ? 30 : 29;
}

static int lunar_month_days(int year, int month)
{
    return (lunar_info[year - 1900] & (0x10000 >> month)) ? 30 : 29;
}

static int lunar_year_days(int year)
{
    int sum = 348;
    uint32_t info = lunar_info[year - 1900];
    int i;

    for (i = 0x8000; i > 0x8; i >>= 1) {
        if (info & i) {
            sum++;
        }
    }
    if (lunar_leap_month(year)) {
        sum += lunar_leap_days(year);
    }
    return sum;
}

static int64_t days_from_civil(int y, int m, int d)
{
    int64_t era;
    unsigned yoe, doy, doe;

    y -= m <= 2;
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = (unsigned)(y - era * 400);
    doy = (unsigned)((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1);
    doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;

    return era * 146097 + (int64_t)doe - 719468;
}

static void lunar_from_solar(int y, int m, int d,
                             int *ly, int *lm, int *ld, int *is_leap)
{
    int64_t offset = days_from_civil(y, m, d) - days_from_civil(1900, 1, 31);
    int year = 1900;
    int month = 1;
    int leap = 0;
    int leap_month;

    while (year < 2100 && offset >= lunar_year_days(year)) {
        offset -= lunar_year_days(year);
        year++;
    }

    leap_month = lunar_leap_month(year);
    for (;;) {
        int days = leap ? lunar_leap_days(year) : lunar_month_days(year, month);

        if (offset < days) {
            break;
        }
        offset -= days;

        if (leap) {
            leap = 0;
            month++;
        } else if (leap_month != 0 && month == leap_month) {
            leap = 1;
        } else {
            month++;
        }

        if (month > 12) {
            month = 12;
            break;
        }
    }

    *ly = year;
    *lm = month;
    *ld = (int)offset + 1;
    *is_leap = leap;
}

static void lunar_format(int y, int m, int d, char *out, int out_size)
{
    static const char *month_names[] = {
        "", "正月", "二月", "三月", "四月", "五月", "六月",
        "七月", "八月", "九月", "十月", "冬月", "腊月"
    };
    static const char *digits[] = {
        "", "一", "二", "三", "四", "五", "六", "七", "八", "九"
    };
    char day[12];
    int ly, lm, ld, is_leap;

    lunar_from_solar(y, m, d, &ly, &lm, &ld, &is_leap);

    if (ld <= 10) {
        snprintf(day, sizeof(day), "初%s", (ld == 10) ? "十" : digits[ld]);
    } else if (ld < 20) {
        snprintf(day, sizeof(day), "十%s", digits[ld - 10]);
    } else if (ld == 20) {
        snprintf(day, sizeof(day), "二十");
    } else if (ld < 30) {
        snprintf(day, sizeof(day), "廿%s", digits[ld - 20]);
    } else {
        snprintf(day, sizeof(day), "三十");
    }

    /* 显示为“十月三十”这种纯中文月日，不再带“农历”前缀。 */
    snprintf(out, out_size, "%s%s%s", is_leap ? "闰" : "",
             month_names[lm], day);
}

/* Civil date from days since 1970-01-01 (Howard Hinnant's algorithm). */
static void civil_from_days(int64_t z, int *year, int *month, int *day, int *wday)
{
    z += 719468;
    {
        int64_t era = (z >= 0 ? z : z - 146096) / 146097;
        unsigned doe = (unsigned)(z - era * 146097);
        unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
        int y = (int)yoe + (int)era * 400;
        unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
        unsigned mp = (5 * doy + 2) / 153;
        unsigned d = doy - (153 * mp + 2) / 5 + 1;
        unsigned m = mp + (mp < 10 ? 3 : -9);

        *year = y + (m <= 2);
        *month = (int)m;
        *day = (int)d;
    }

    /* 1970-01-01 was a Thursday; return 0 = Sunday. */
    *wday = (int)((z - 719468 + 4) % 7);
}

/* Fill clock/date/week/lunar from a UTC timestamp (China Standard Time,
 * UTC+8).  Used by both the weather fetch and the one-minute ticker so the
 * date stays correct even when the network fetch fails. */
static void weather_fill_date_time(lv_weather_info_t *info, int64_t utc)
{
    static const char *week_names[] = {
        "星期日", "星期一", "星期二", "星期三", "星期四", "星期五", "星期六"
    };
    int64_t local = utc + 8 * 3600;
    int y, m, d, wd;
    int hh, mm;

    civil_from_days(local / 86400, &y, &m, &d, &wd);
    hh = (int)((local % 86400) / 3600);
    mm = (int)(((local % 86400) % 3600) / 60);

    snprintf(info->clock, sizeof(info->clock), "%02d:%02d", hh, mm);
    snprintf(info->date, sizeof(info->date), "%d月%d日", m, d);
    snprintf(info->week, sizeof(info->week), "%s", week_names[wd]);
    lunar_format(y, m, d, info->lunar, sizeof(info->lunar));
}

/* ------------------------------------------------------------------ */
/* SNTP (no RTC / app-time component in this firmware)                 */
/* ------------------------------------------------------------------ */

static int64_t s_utc_base;
static uint32_t s_utc_ms;

static int64_t ntp_query(const char *host)
{
    int fd, n;
    struct sockaddr_in addr;
    struct hostent *server;
    uint8_t pkt[48];
    struct timeval tv;
    fd_set readset;
    int64_t result = 0;

    fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) {
        return 0;
    }

    server = gethostbyname(host);
    if (server == NULL) {
        close(fd);
        return 0;
    }

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(123);
    memcpy(&addr.sin_addr.s_addr, server->h_addr, sizeof(addr.sin_addr.s_addr));

    memset(pkt, 0, sizeof(pkt));
    pkt[0] = 0x1b;

    if (sendto(fd, pkt, sizeof(pkt), 0, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return 0;
    }

    FD_ZERO(&readset);
    FD_SET(fd, &readset);
    tv.tv_sec = 2;
    tv.tv_usec = 0;

    if (select(fd + 1, &readset, NULL, NULL, &tv) > 0) {
        n = recv(fd, pkt, sizeof(pkt), 0);
        if (n >= 48) {
            uint32_t secs = ((uint32_t)pkt[40] << 24) | ((uint32_t)pkt[41] << 16) |
                            ((uint32_t)pkt[42] << 8) | pkt[43];
            if (secs > 2208988800UL) {
                result = (int64_t)secs - 2208988800LL;
            }
        }
    }

    close(fd);
    return result;
}

static int64_t utc_now(void)
{
    static const char *hosts[] = {
        "ntp.aliyun.com", "ntp.tencent.com", "cn.pool.ntp.org"
    };
    uint32_t now_ms = rtos_get_time();
    int i;

    if (s_utc_base != 0 && (uint32_t)(now_ms - s_utc_ms) < 30 * 60 * 1000) {
        return s_utc_base + (int64_t)(now_ms - s_utc_ms) / 1000;
    }

    for (i = 0; i < (int)(sizeof(hosts) / sizeof(hosts[0])); i++) {
        int64_t t = ntp_query(hosts[i]);

        if (t > 1700000000LL) {
            s_utc_base = t;
            s_utc_ms = now_ms;
            LOGW("SNTP ok via %s, utc=%lld\n", hosts[i], (long long)t);
            return t;
        }
    }

    if (s_utc_base != 0) {
        return s_utc_base + (int64_t)(now_ms - s_utc_ms) / 1000;
    }
    return 0;
}

/* Cached time only (no network).  Returns 0 until the first NTP sync. */
static int64_t utc_now_cached(void)
{
    if (s_utc_base == 0) {
        return 0;
    }

    return s_utc_base + (int64_t)(rtos_get_time() - s_utc_ms) / 1000;
}

/* ------------------------------------------------------------------ */
/* JWT (EdDSA / Ed25519)                                               */
/* ------------------------------------------------------------------ */

static int make_jwt(char *out, int out_size, int64_t utc)
{
    uint8_t der[96];
    uint8_t pk[32], sk[64];
    uint8_t signed_msg[768];
    unsigned long long signed_len = 0;
    const uint8_t *seed;
    int der_len;
    int hn, pn;
    char header_json[128];
    char payload_json[192];
    char header_b64[256];
    char payload_b64[256];
    char sig_b64[128];
    char signing_input[560];

    der_len = b64_decode(qw_private_key_b64, der, sizeof(der));
    if (der_len < 48) {
        LOGE("private key decode failed: %d\n", der_len);
        return -1;
    }
    seed = der + der_len - 32;

    crypto_sign_seed_keypair_tweet(pk, sk, seed);

    hn = snprintf(header_json, sizeof(header_json),
                  "{\"alg\":\"EdDSA\",\"kid\":\"%s\"}", QW_KEY_ID);
    pn = snprintf(payload_json, sizeof(payload_json),
                  "{\"sub\":\"%s\",\"iat\":%lld,\"exp\":%lld}",
                  QW_PROJECT_ID, (long long)(utc - 30), (long long)(utc + 3600));

    if (b64url_encode((const uint8_t *)header_json, hn, header_b64, sizeof(header_b64)) < 0 ||
        b64url_encode((const uint8_t *)payload_json, pn, payload_b64, sizeof(payload_b64)) < 0) {
        return -1;
    }

    snprintf(signing_input, sizeof(signing_input), "%s.%s", header_b64, payload_b64);

    crypto_sign(signed_msg, &signed_len, (const uint8_t *)signing_input,
                strlen(signing_input), sk);
    if (signed_len < 64) {
        return -1;
    }

    if (b64url_encode(signed_msg, 64, sig_b64, sizeof(sig_b64)) < 0) {
        return -1;
    }

    snprintf(out, out_size, "%s.%s.%s", header_b64, payload_b64, sig_b64);
    return 0;
}

/* ------------------------------------------------------------------ */
/* gzip (QWeather always answers with Content-Encoding: gzip)          */
/* ------------------------------------------------------------------ */

static int gzip_inflate(const uint8_t *in, size_t in_len,
                        uint8_t *out, size_t out_cap, size_t *out_len)
{
    size_t pos = 10;
    uint8_t flg;
    size_t src_len;
    tinfl_decompressor *decomp;
    tinfl_status status;
    size_t written;

    if (in_len < 18 || in[0] != 0x1f || in[1] != 0x8b || in[2] != 8) {
        return -1;
    }

    flg = in[3];
    if (flg & 4) {              /* FEXTRA */
        unsigned xlen;
        if (pos + 2 > in_len) return -1;
        xlen = in[pos] | (in[pos + 1] << 8);
        pos += 2 + xlen;
    }
    if (flg & 8) {              /* FNAME */
        while (pos < in_len && in[pos]) pos++;
        pos++;
    }
    if (flg & 16) {             /* FCOMMENT */
        while (pos < in_len && in[pos]) pos++;
        pos++;
    }
    if (flg & 2) {              /* FHCRC */
        pos += 2;
    }

    if (pos + 8 >= in_len) {
        return -1;
    }

    src_len = in_len - pos - 8; /* strip CRC32 + ISIZE trailer */

    decomp = tinfl_decompressor_alloc();
    if (decomp == NULL) {
        return -1;
    }

    tinfl_init(decomp);
    written = out_cap;
    status = tinfl_decompress(decomp, in + pos, &src_len,
                              out, out, &written,
                              TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
    tinfl_decompressor_free(decomp);

    if (status != TINFL_STATUS_DONE) {
        LOGE("tinfl status=%d\n", status);
        return -1;
    }

    *out_len = written;
    return 0;
}

/* ------------------------------------------------------------------ */
/* QWeather fetch                                                      */
/* ------------------------------------------------------------------ */

static int weather_http_get(const char *url, const char *jwt, char **json_out)
{
    struct webclient_session *session;
    void *response = NULL;
    size_t response_len = 0;
    uint8_t *plain = NULL;
    char *json = NULL;
    size_t json_len;
    int status;

    LOGW("heap before fetch: %u\n", rtos_get_free_heap_size());

    session = webclient_session_create(1536);
    if (session == NULL) {
        return -1;
    }

    webclient_header_fields_add(session, "Authorization: Bearer %s\r\n", jwt);
    webclient_header_fields_add(session, "Accept: application/json\r\n");
    webclient_header_fields_add(session, "Accept-Encoding: identity\r\n");
    webclient_header_fields_add(session, "User-Agent: BK7258-YeeClock/1.0\r\n");

    status = webclient_get(session, url);
    if (status != 200) {
        LOGE("webclient_get status=%d\n", status);
        webclient_close(session);
        return -1;
    }

    if (webclient_response(session, &response, &response_len) < 0 ||
        response == NULL || response_len == 0) {
        LOGE("webclient_response failed\n");
        webclient_close(session);
        return -1;
    }

    webclient_close(session);

    {
        const uint8_t *data = (const uint8_t *)response;

        if (response_len > 2 && data[0] == 0x1f && data[1] == 0x8b) {
            size_t plain_len = 0;

            plain = (uint8_t *)os_malloc(WEATHER_JSON_MAX);
            if (plain == NULL ||
                gzip_inflate(data, response_len, plain, WEATHER_JSON_MAX, &plain_len) < 0) {
                if (plain) os_free(plain);
                web_free(response);
                LOGE("gzip inflate failed\n");
                return -1;
            }
            json_len = plain_len;
            data = plain;
        } else {
            json_len = response_len;
        }

        json = (char *)os_malloc(json_len + 1);
        if (json) {
            memcpy(json, data, json_len);
            json[json_len] = 0;
        }

        if (plain) os_free(plain);
        web_free(response);
    }

    if (json == NULL) {
        return -1;
    }

    *json_out = json;
    return 0;
}

static int weather_lookup_city(const char *name, char *id, int id_size,
                               char *out_name, int name_size,
                               weather_app_status_t *st)
{
    char encoded[128];
    char url[384];
    char jwt[WEATHER_JWT_MAX];
    char *json = NULL;
    cJSON *root = NULL;
    cJSON *code, *arr, *first, *item;
    int64_t utc = utc_now();
    int ret = -1;

    if (utc == 0) {
        snprintf(st->error, sizeof(st->error), "NTP 对时失败");
        return -1;
    }
    if (make_jwt(jwt, sizeof(jwt), utc) < 0) {
        snprintf(st->error, sizeof(st->error), "JWT 生成失败");
        return -1;
    }
    if (url_encode(name, encoded, sizeof(encoded)) < 0) {
        snprintf(st->error, sizeof(st->error), "城市名过长");
        return -1;
    }

    snprintf(url, sizeof(url),
             "https://%s/geo/v2/city/lookup?location=%s&lang=zh&range=cn&number=1",
             QW_HOST, encoded);

    if (weather_http_get(url, jwt, &json) < 0) {
        snprintf(st->error, sizeof(st->error), "城市查询失败");
        return -1;
    }

    root = cJSON_Parse(json);
    if (root == NULL) {
        snprintf(st->error, sizeof(st->error), "JSON 解析失败");
        goto out;
    }

    code = cJSON_GetObjectItemCaseSensitive(root, "code");
    if (!cJSON_IsString(code) || strcmp(code->valuestring, "200") != 0) {
        snprintf(st->error, sizeof(st->error), "城市查询 code=%s",
                 (cJSON_IsString(code) && code->valuestring) ? code->valuestring : "?");
        goto out;
    }

    arr = cJSON_GetObjectItemCaseSensitive(root, "location");
    first = cJSON_GetArrayItem(arr, 0);
    if (!cJSON_IsObject(first)) {
        snprintf(st->error, sizeof(st->error), "未找到该城市");
        goto out;
    }

    item = cJSON_GetObjectItemCaseSensitive(first, "id");
    if (!cJSON_IsString(item) || item->valuestring[0] == 0) {
        snprintf(st->error, sizeof(st->error), "城市缺少 Location ID");
        goto out;
    }
    snprintf(id, id_size, "%s", item->valuestring);

    item = cJSON_GetObjectItemCaseSensitive(first, "name");
    snprintf(out_name, name_size, "%s",
             (cJSON_IsString(item) && item->valuestring[0]) ? item->valuestring : name);

    snprintf(st->error, sizeof(st->error), "OK");
    ret = 0;

out:
    if (root) {
        cJSON_Delete(root);
    }
    if (json) {
        os_free(json);
    }
    return ret;
}

static int weather_fetch(weather_app_status_t *st, lv_weather_info_t *info)
{
    static const char *week_names[] = {
        "星期日", "星期一", "星期二", "星期三", "星期四", "星期五", "星期六"
    };
    char url[256];
    char jwt[WEATHER_JWT_MAX];
    char *json = NULL;
    char *daily_json = NULL;
    cJSON *root = NULL;
    cJSON *daily_root = NULL;
    cJSON *code, *now, *item;
    int64_t utc = utc_now();
    int ret = -1;

    if (utc == 0) {
        snprintf(st->error, sizeof(st->error), "NTP 对时失败");
        return -1;
    }

    city_load();

    if (make_jwt(jwt, sizeof(jwt), utc) < 0) {
        snprintf(st->error, sizeof(st->error), "JWT 生成失败");
        return -1;
    }

    snprintf(url, sizeof(url),
             "https://%s/v7/weather/now?location=%s&lang=zh&unit=m",
             QW_HOST, s_city_id);

    if (weather_http_get(url, jwt, &json) < 0) {
        snprintf(st->error, sizeof(st->error), "HTTPS 请求失败");
        return -1;
    }

    root = cJSON_Parse(json);
    if (root == NULL) {
        snprintf(st->error, sizeof(st->error), "JSON 解析失败");
        goto out;
    }

    code = cJSON_GetObjectItemCaseSensitive(root, "code");
    if (!cJSON_IsString(code) || strcmp(code->valuestring, "200") != 0) {
        snprintf(st->error, sizeof(st->error), "天气接口 code=%s",
                 (cJSON_IsString(code) && code->valuestring) ? code->valuestring : "?");
        goto out;
    }

    now = cJSON_GetObjectItemCaseSensitive(root, "now");
    if (!cJSON_IsObject(now)) {
        snprintf(st->error, sizeof(st->error), "天气数据为空");
        goto out;
    }

    memset(info, 0, sizeof(*info));
    snprintf(info->city, sizeof(info->city), "%s", s_city_name);

    item = cJSON_GetObjectItemCaseSensitive(now, "text");
    snprintf(info->text, sizeof(info->text), "%s",
             (cJSON_IsString(item) && item->valuestring[0]) ? item->valuestring : "--");

    item = cJSON_GetObjectItemCaseSensitive(now, "temp");
    snprintf(info->temp, sizeof(info->temp), "%s℃",
             (cJSON_IsString(item) && item->valuestring[0]) ? item->valuestring : "--");

    item = cJSON_GetObjectItemCaseSensitive(now, "humidity");
    snprintf(info->humidity, sizeof(info->humidity), "湿度%s%%",
             (cJSON_IsString(item) && item->valuestring[0]) ? item->valuestring : "--");

    item = cJSON_GetObjectItemCaseSensitive(now, "icon");
    if (cJSON_IsString(item) && item->valuestring[0]) {
        info->icon_code = (uint16_t)atoi(item->valuestring);
    }

    /* Fallback when the 3-day forecast is unavailable. */
    snprintf(info->temp_range, sizeof(info->temp_range), "%s", info->temp);

    /* Today's min/max temperature and daytime icon. */
    snprintf(url, sizeof(url),
             "https://%s/v7/weather/3d?location=%s&lang=zh&unit=m",
             QW_HOST, s_city_id);
    if (weather_http_get(url, jwt, &daily_json) == 0) {
        daily_root = cJSON_Parse(daily_json);
        if (daily_root) {
            cJSON *dcode = cJSON_GetObjectItemCaseSensitive(daily_root, "code");

            if (cJSON_IsString(dcode) && strcmp(dcode->valuestring, "200") == 0) {
                cJSON *daily = cJSON_GetObjectItemCaseSensitive(daily_root, "daily");
                cJSON *day0 = cJSON_GetArrayItem(daily, 0);
                cJSON *tmin = cJSON_GetObjectItemCaseSensitive(day0, "tempMin");
                cJSON *tmax = cJSON_GetObjectItemCaseSensitive(day0, "tempMax");
                cJSON *dicon = cJSON_GetObjectItemCaseSensitive(day0, "iconDay");

                if (cJSON_IsString(tmin) && cJSON_IsString(tmax) &&
                    tmin->valuestring[0] && tmax->valuestring[0]) {
                    snprintf(info->temp_range, sizeof(info->temp_range),
                             "%s℃至%s℃", tmin->valuestring, tmax->valuestring);
                }
                if (cJSON_IsString(dicon) && dicon->valuestring[0]) {
                    info->icon_code = (uint16_t)atoi(dicon->valuestring);
                }
            } else {
                LOGW("3d weather code=%s\n",
                     (cJSON_IsString(dcode) && dcode->valuestring) ? dcode->valuestring : "?");
            }
        }
    } else {
        LOGW("3d weather request failed\n");
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "updateTime");
    if (cJSON_IsString(item) && item->valuestring[0]) {
        snprintf(st->update_time, sizeof(st->update_time), "%s", item->valuestring);
    }

    /* Clock/date from the SNTP clock; QWeather's updateTime date is
     * authoritative when present. */
    weather_fill_date_time(info, utc);
    {
        int y = 0, m = 0, d = 0;

        if (st->update_time[0] &&
            sscanf(st->update_time, "%d-%d-%d", &y, &m, &d) == 3 &&
            m >= 1 && m <= 12 && d >= 1 && d <= 31) {
            snprintf(info->date, sizeof(info->date), "%d月%d日", m, d);
            snprintf(info->week, sizeof(info->week), "%s",
                     week_names[weekday_from_ymd(y, m, d)]);
            lunar_format(y, m, d, info->lunar, sizeof(info->lunar));
        }
    }

    st->updated_ms = rtos_get_time();
    snprintf(st->error, sizeof(st->error), "OK");
    ret = 0;

out:
    if (daily_root) {
        cJSON_Delete(daily_root);
    }
    if (daily_json) {
        os_free(daily_json);
    }
    if (root) {
        cJSON_Delete(root);
    }
    if (json) {
        os_free(json);
    }
    return ret;
}

/* ------------------------------------------------------------------ */
/* Worker thread + status                                              */
/* ------------------------------------------------------------------ */

#define WEATHER_REFRESH_INTERVAL_MS (30 * 60 * 1000)
#define WEATHER_TICK_INTERVAL_MS    (10 * 1000)

static volatile bool s_busy;
static weather_app_status_t s_status;
static char s_pending_city[32];
static volatile bool s_city_pending;

/* Last rendered weather page.  Conversation end / display commands paint it
 * immediately instead of waiting for the next HTTPS fetch. */
static lv_weather_info_t s_last_info;
static volatile bool s_last_info_valid;
static beken_mutex_t s_info_lock;
static volatile bool s_info_lock_ready;

static beken_mutex_t s_request_lock;
static volatile bool s_lock_ready;
static volatile bool s_tick_ready;
static volatile bool s_display_requested;   /* weather page shown at least once */
static volatile bool s_show_result = true;  /* this fetch should open the page */
static volatile bool s_boot_display_pending;/* paint the page before fetching */
static volatile bool s_boot_shown;          /* boot page already requested */

static bool weather_start_job(bool show, const char *city_name, bool boot);

/* Keep a copy of the last complete page so it can be repainted without a
 * network round trip.  Called from the weather worker, read from the app
 * event thread. */
static void weather_cache_info(const lv_weather_info_t *info)
{
    if (s_info_lock_ready) {
        rtos_lock_mutex(&s_info_lock);
    }
    s_last_info = *info;
    s_last_info_valid = true;
    if (s_info_lock_ready) {
        rtos_unlock_mutex(&s_info_lock);
    }
}

/* Paint the two panels before the first fetch completes: left panel shows the
 * configured city with "--" until the weather arrives, right panel "--:--"
 * until SNTP sets the clock.  Runs in the weather worker thread. */
static void weather_show_boot_page(void)
{
    lv_weather_info_t info;
    int64_t utc;

    memset(&info, 0, sizeof(info));

    city_load();
    snprintf(info.city, sizeof(info.city), "%s", s_city_name);
    snprintf(info.temp, sizeof(info.temp), "--");
    snprintf(info.temp_range, sizeof(info.temp_range), "--");
    snprintf(info.text, sizeof(info.text), "获取中");
    info.icon_code = 999;   /* unknown icon until the fetch returns */

    utc = utc_now_cached();
    if (utc != 0) {
        weather_fill_date_time(&info, utc);
    } else {
        snprintf(info.clock, sizeof(info.clock), "--:--");
    }

    lvgl_app_show_weather(&info);
}

static void weather_thread(beken_thread_arg_t arg)
{
    weather_app_status_t st;
    lv_weather_info_t info;
    bool show = s_show_result;
    bool boot = s_boot_display_pending;
    bool can_fetch = true;
    int fetch_ret = -1;

    (void)arg;
    memset(&st, 0, sizeof(st));
    memset(&info, 0, sizeof(info));

    st.busy = true;
    snprintf(st.error, sizeof(st.error), "更新中");

    city_load();

    if (boot) {
        s_boot_display_pending = false;
        weather_show_boot_page();
    }

    if (s_city_pending) {
        char id[24];
        char name[32];

        s_city_pending = false;
        if (weather_lookup_city(s_pending_city, id, sizeof(id),
                                name, sizeof(name), &st) == 0) {
            city_store(id, name);
            LOGW("city set: %s (%s)\n", name, id);
        } else {
            LOGE("city lookup failed: %s\n", st.error);
            can_fetch = false;
        }
    }

    if (can_fetch) {
        fetch_ret = weather_fetch(&st, &info);
    }

    weather_cache_info(&info);

    if (fetch_ret == 0) {
        st.ok = true;
        LOGW("weather ok: %s %s %s %s %s icon=%u\n",
             info.city, info.temp_range, info.text, info.humidity,
             info.clock, info.icon_code);
        if (show) {
            lvgl_app_show_weather(&info);
        } else {
            lvgl_app_update_weather(&info);
        }
    } else {
        st.ok = false;
        /* Still refresh the clock/date so the right panel stays useful. */
        if (info.date[0] == 0) {
            int64_t utc = utc_now();
            if (utc != 0) {
                weather_fill_date_time(&info, utc);
            }
        }
        if (info.city[0] == 0) {
            snprintf(info.city, sizeof(info.city), "%s", s_city_name);
        }
        if (info.temp[0] == 0) {
            snprintf(info.temp, sizeof(info.temp), "--");
        }
        if (info.temp_range[0] == 0) {
            snprintf(info.temp_range, sizeof(info.temp_range), "%s", info.temp);
        }
        if (info.text[0] == 0) {
            snprintf(info.text, sizeof(info.text), "获取失败");
        }
        if (info.humidity[0] == 0) {
            snprintf(info.humidity, sizeof(info.humidity), " ");
        }
        if (show) {
            lvgl_app_show_weather(&info);
        } else {
            lvgl_app_update_weather(&info);
        }
    }

    st.busy = false;
    snprintf(st.city, sizeof(st.city), "%s", info.city);
    snprintf(st.city_id, sizeof(st.city_id), "%s", s_city_id);
    snprintf(st.text, sizeof(st.text), "%s", info.text);
    snprintf(st.temp, sizeof(st.temp), "%s", info.temp);
    snprintf(st.humidity, sizeof(st.humidity), "%s", info.humidity);
    snprintf(st.date, sizeof(st.date), "%s", info.date);
    snprintf(st.week, sizeof(st.week), "%s", info.week);
    snprintf(st.lunar, sizeof(st.lunar), "%s", info.lunar);
    st.updated_ms = rtos_get_time();
    s_status = st;
    s_busy = false;

    LOGW("heap after fetch: %u\n", rtos_get_free_heap_size());
    rtos_delete_thread(NULL);
}

static bool weather_start_worker(void)
{
    if (rtos_create_thread(NULL, BEKEN_APPLICATION_PRIORITY, "weather",
                           weather_thread, WEATHER_THREAD_STACK, NULL) != kNoErr) {
        s_busy = false;
        s_status.busy = false;
        return false;
    }
    return true;
}

static bool weather_start_job(bool show, const char *city_name, bool boot)
{
    if (!s_lock_ready) {
        return false;
    }

    if (rtos_trylock_mutex(&s_request_lock) != kNoErr) {
        return false;
    }

    if (s_busy) {
        rtos_unlock_mutex(&s_request_lock);
        return false;
    }

    if (city_name && city_name[0]) {
        snprintf(s_pending_city, sizeof(s_pending_city), "%s", city_name);
        s_city_pending = true;
    } else {
        s_city_pending = false;
    }

    if (boot) {
        s_boot_display_pending = true;
        s_boot_shown = true;
    }

    s_show_result = show;
    if (show || boot) {
        s_display_requested = true;
    }

    s_busy = true;
    s_status.busy = true;

    rtos_unlock_mutex(&s_request_lock);

    if (!weather_start_worker()) {
        s_boot_display_pending = false;
        return false;
    }
    return true;
}

static bool weather_request(bool show)
{
    return weather_start_job(show, NULL, false);
}

/* One-minute ticker:
 *  - refresh the clock (and date/lunar at midnight) without touching the
 *    weather labels or re-opening the display;
 *  - trigger a silent weather fetch every 30 minutes while the weather page
 *    has been requested at least once. */
static void weather_tick_thread(beken_thread_arg_t arg)
{
    lv_weather_info_t info;
    uint32_t last_minute = 0xFFFFFFFFu;
    uint32_t last_ntp_try = 0;
    bool ntp_tried = false;

    (void)arg;
    memset(&info, 0, sizeof(info));

    for (;;) {
        uint32_t now = rtos_get_time();
        int64_t utc = utc_now_cached();

        /* Before the first successful NTP sync, retry at most every 5 min so
         * the clock can appear even if the first weather fetch failed. */
        if (utc == 0 && s_display_requested && !s_busy &&
            (!ntp_tried || (uint32_t)(now - last_ntp_try) >= 5 * 60 * 1000)) {
            ntp_tried = true;
            last_ntp_try = now;
            utc = utc_now();
        }

        if (utc != 0) {
            int64_t local = utc + 8 * 3600;
            uint32_t minute = (uint32_t)((local % 86400) / 60);

            if (minute != last_minute) {
                memset(&info, 0, sizeof(info));
                weather_fill_date_time(&info, utc);
                lvgl_app_update_clock(&info);
                last_minute = minute;
            }
        }

        if (s_display_requested && !s_busy && s_status.updated_ms != 0 &&
            (uint32_t)(now - s_status.updated_ms) >= WEATHER_REFRESH_INTERVAL_MS) {
            weather_request(false);
        }

        rtos_delay_milliseconds(WEATHER_TICK_INTERVAL_MS);
    }
}

static bool weather_tick_start(void)
{
    if (s_tick_ready) {
        return true;
    }

    if (!s_lock_ready) {
        if (rtos_init_mutex(&s_request_lock) != kNoErr) {
            return false;
        }
        s_lock_ready = true;
    }

    if (!s_info_lock_ready) {
        if (rtos_init_mutex(&s_info_lock) == kNoErr) {
            s_info_lock_ready = true;
        }
    }

    /* Set the flag before creating the thread: the new thread could run and
     * call weather_start_job() before rtos_create_thread() returns. */
    s_tick_ready = true;
    if (rtos_create_thread(NULL, BEKEN_APPLICATION_PRIORITY, "wx_tick",
                           weather_tick_thread, 4096, NULL) != kNoErr) {
        s_tick_ready = false;
        return false;
    }
    return true;
}

bool weather_app_request_refresh(void)
{
    if (!weather_tick_start()) {
        return false;
    }

    return weather_request(true);
}

bool weather_app_request_city(const char *city_name)
{
    if (city_name == NULL || city_name[0] == 0) {
        return false;
    }

    if (!weather_tick_start()) {
        return false;
    }

    return weather_start_job(true, city_name, false);
}

/* Paint the weather/clock page right now from the cached copy (placeholders
 * when nothing has been fetched yet).  Used when a conversation ends or the
 * server sends a "show_weather" command; a stale cache is refreshed in the
 * background without waiting for the network. */
void weather_app_show_now(void)
{
    lv_weather_info_t info;
    int64_t utc;
    uint32_t now;

    weather_tick_start();

    memset(&info, 0, sizeof(info));
    if (s_info_lock_ready) {
        rtos_lock_mutex(&s_info_lock);
    }
    if (s_last_info_valid) {
        info = s_last_info;
    }
    if (s_info_lock_ready) {
        rtos_unlock_mutex(&s_info_lock);
    }

    city_load();
    if (info.city[0] == 0) {
        snprintf(info.city, sizeof(info.city), "%s", s_city_name);
    }
    if (info.temp[0] == 0) {
        snprintf(info.temp, sizeof(info.temp), "--");
    }
    if (info.temp_range[0] == 0) {
        snprintf(info.temp_range, sizeof(info.temp_range), "--");
    }
    if (info.text[0] == 0) {
        snprintf(info.text, sizeof(info.text), "获取中");
    }
    if (info.humidity[0] == 0) {
        snprintf(info.humidity, sizeof(info.humidity), " ");
    }

    utc = utc_now_cached();
    if (utc != 0) {
        weather_fill_date_time(&info, utc);
    } else if (info.clock[0] == 0) {
        snprintf(info.clock, sizeof(info.clock), "--:--");
    }

    lvgl_app_show_weather(&info);
    s_display_requested = true;

    now = rtos_get_time();
    if (!s_busy &&
        (s_status.updated_ms == 0 ||
         (uint32_t)(now - s_status.updated_ms) >= WEATHER_REFRESH_INTERVAL_MS)) {
        weather_request(false);
    }
}

/* Called when the station gets an IP: paint the weather page right away
 * (placeholders until SNTP/HTTPS return) and fetch in the background.
 * Later reconnects only refresh the data silently. */
void weather_app_show_on_boot(void)
{
    if (s_boot_shown) {
        weather_request(false);
        return;
    }

    if (!weather_tick_start()) {
        return;
    }

    weather_start_job(false, NULL, true);
}

static void weather_app_event_cb(app_evt_msg_t *msg, void *user_data)
{
    (void)user_data;

    if (msg == NULL) {
        return;
    }

    if (msg->event == APP_EVT_RECONNECT_NETWORK_SUCCESS ||
        msg->event == APP_EVT_NETWORK_PROVISIONING_SUCCESS) {
        LOGW("netif up, show weather page\n");
        weather_app_show_on_boot();
    }
}

/* Register for the network-up events; call after app_event_init(). */
void weather_app_event_register(void)
{
    app_event_register_handler(APP_EVT_RECONNECT_NETWORK_SUCCESS,
                               weather_app_event_cb, NULL);
    app_event_register_handler(APP_EVT_NETWORK_PROVISIONING_SUCCESS,
                               weather_app_event_cb, NULL);
}

void weather_app_get_status(weather_app_status_t *out)
{
    if (out) {
        *out = s_status;
    }
}

#endif /* CONFIG_SYS_CPU0 */
