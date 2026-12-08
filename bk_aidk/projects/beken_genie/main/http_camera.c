/*
 * Camera preview over HTTP for beken_genie.
 *
 *   GET /snapshot  -> one JPEG
 *   GET /stream    -> multipart/x-mixed-replace MJPEG stream (~5 fps)
 *
 * The camera is shared with the Agora video path.  A preview only starts
 * while Agora video is idle; if Agora asks for the camera, video_turn_on()
 * requests this module to stop and waits briefly.
 */

#include <common/sys_config.h>

#if defined(CONFIG_HTTP_CAMERA) && CONFIG_HTTP_CAMERA && \
    defined(CONFIG_HTTP_CONFIG_SERVER) && CONFIG_HTTP_CONFIG_SERVER && CONFIG_SYS_CPU0

#include <stdio.h>
#include <string.h>

#include <common/bk_include.h>
#include <common/bk_err.h>
#include <components/log.h>
#include <os/os.h>
#include <os/mem.h>

#include "lwip/sockets.h"
#include "lwip/inet.h"

#include <driver/media_types.h>
#include "media_app.h"
#include "video_engine.h"
#include "http_config_server.h"
#include "http_camera.h"

#define TAG "http_cam"

#ifndef CONFIG_HTTP_CAMERA_PORT
#define CONFIG_HTTP_CAMERA_PORT 8081
#endif

#define CAM_WIDTH           640
#define CAM_HEIGHT          480
#define CAM_JPEG_MAX        (160 * 1024)
#define CAM_STREAM_DELAY_MS 180
#define CAM_WAIT_TIMEOUT_MS 3000

static beken_mutex_t s_mutex;
static uint8_t *s_buf[2];
static uint8_t *s_send_buf;
static size_t s_len[2];
static volatile int s_latest;
static volatile uint32_t s_seq;
static volatile bool s_busy;
static volatile bool s_stop_req;
static bool s_preview_started;
static bool s_server_started;

/* ------------------------------------------------------------------ */
/* Frame buffers                                                       */
/* ------------------------------------------------------------------ */

static void camera_buffers_free(void)
{
    if (s_mutex) {
        rtos_deinit_mutex(&s_mutex);
        s_mutex = NULL;
    }
    if (s_buf[0]) {
        os_free(s_buf[0]);
        s_buf[0] = NULL;
    }
    if (s_buf[1]) {
        os_free(s_buf[1]);
        s_buf[1] = NULL;
    }
    if (s_send_buf) {
        os_free(s_send_buf);
        s_send_buf = NULL;
    }
    s_len[0] = 0;
    s_len[1] = 0;
    s_latest = -1;
    s_seq = 0;
}

static bool camera_buffers_alloc(void)
{
    if (s_buf[0] && s_buf[1] && s_send_buf && s_mutex) {
        s_latest = -1;
        s_seq = 0;
        return true;
    }

    camera_buffers_free();

    s_buf[0] = (uint8_t *)psram_malloc(CAM_JPEG_MAX);
    s_buf[1] = (uint8_t *)psram_malloc(CAM_JPEG_MAX);
    s_send_buf = (uint8_t *)psram_malloc(CAM_JPEG_MAX);
    if (!s_buf[0] || !s_buf[1] || !s_send_buf) {
        BK_LOGE(TAG, "psram alloc %d x 3 failed", CAM_JPEG_MAX);
        camera_buffers_free();
        return false;
    }
    if (rtos_init_mutex(&s_mutex) != kNoErr) {
        BK_LOGE(TAG, "mutex init failed");
        camera_buffers_free();
        return false;
    }
    s_latest = -1;
    s_seq = 0;
    s_len[0] = 0;
    s_len[1] = 0;
    return true;
}

static void camera_frame_cb(frame_buffer_t *frame)
{
    int next;

    if (!frame || frame->fmt != PIXEL_FMT_JPEG || !frame->frame ||
        frame->length < 4 || frame->length > CAM_JPEG_MAX) {
        return;
    }
    if (frame->frame[0] != 0xFF || frame->frame[1] != 0xD8) {
        return;
    }
    if (!s_mutex || !s_buf[0]) {
        return;
    }
    if (rtos_lock_mutex(&s_mutex) != kNoErr) {
        return;
    }

    next = (s_latest == 0) ? 1 : 0;
    memcpy(s_buf[next], frame->frame, frame->length);
    s_len[next] = frame->length;
    s_latest = next;
    s_seq++;

    rtos_unlock_mutex(&s_mutex);
}

static int camera_copy_latest(uint8_t *dst, int dst_len)
{
    int n = 0;

    if (!s_mutex) {
        return 0;
    }
    if (rtos_lock_mutex(&s_mutex) != kNoErr) {
        return 0;
    }
    if (s_latest >= 0 && s_buf[s_latest]) {
        n = (int)s_len[s_latest];
        if (n > dst_len) {
            n = dst_len;
        }
        memcpy(dst, s_buf[s_latest], n);
    }
    rtos_unlock_mutex(&s_mutex);
    return n;
}

/* ------------------------------------------------------------------ */
/* Preview lifecycle                                                   */
/* ------------------------------------------------------------------ */

static bool camera_preview_start(void)
{
    media_camera_device_t device;
    bool opened = false;
    bool registered = false;
    bk_err_t ret;

    if (s_preview_started) {
        return true;
    }
    if (!video_preview_begin()) {
        BK_LOGW(TAG, "Agora video is active");
        return false;
    }
    if (!camera_buffers_alloc()) {
        video_preview_end();
        return false;
    }

    memset(&device, 0, sizeof(device));
    device.type = DVP_CAMERA;
    device.mode = JPEG_MODE;
    device.fmt = PIXEL_FMT_JPEG;
    device.info.resolution.width = CAM_WIDTH;
    device.info.resolution.height = CAM_HEIGHT;
    device.info.fps = FPS15;

    ret = media_app_camera_open(&device);
    if (ret != BK_OK) {
        BK_LOGE(TAG, "camera open failed: %d", ret);
        goto fail;
    }
    opened = true;

    if (video_preview_stop_requested()) {
        goto fail;
    }

    ret = media_app_register_read_frame_callback(PIXEL_FMT_JPEG, camera_frame_cb);
    if (ret != BK_OK) {
        BK_LOGE(TAG, "register frame callback failed: %d", ret);
        goto fail;
    }
    registered = true;

    s_preview_started = true;
    BK_LOGI(TAG, "preview started (%dx%d)", CAM_WIDTH, CAM_HEIGHT);
    return true;

fail:
    if (registered) {
        media_app_unregister_read_frame_callback();
    }
    if (opened) {
        media_app_camera_close(DVP_CAMERA);
    }
    camera_buffers_free();
    video_preview_end();
    return false;
}

static void camera_preview_stop(void)
{
    if (s_preview_started) {
        media_app_unregister_read_frame_callback();
        media_app_camera_close(DVP_CAMERA);
        s_preview_started = false;
        BK_LOGI(TAG, "preview stopped");
    }
    camera_buffers_free();
    video_preview_end();
}

static bool camera_wait_frame(uint32_t start_seq, uint32_t timeout_ms)
{
    uint32_t waited = 0;

    while (waited < timeout_ms) {
        if (video_preview_stop_requested() || s_stop_req) {
            return false;
        }
        if (s_seq != start_seq) {
            return true;
        }
        rtos_delay_milliseconds(20);
        waited += 20;
    }
    return s_seq != start_seq;
}

/* ------------------------------------------------------------------ */
/* HTTP helpers                                                        */
/* ------------------------------------------------------------------ */

static int wait_fd(int fd, bool write, int seconds)
{
    fd_set fds;
    struct timeval tv;

    FD_ZERO(&fds);
    FD_SET(fd, &fds);
    tv.tv_sec = seconds;
    tv.tv_usec = 0;
    return write ? select(fd + 1, NULL, &fds, NULL, &tv)
                 : select(fd + 1, &fds, NULL, NULL, &tv);
}

static int send_all_timeout(int fd, const void *data, int len)
{
    const uint8_t *p = (const uint8_t *)data;

    while (len > 0) {
        int n;

        if (wait_fd(fd, true, 2) <= 0) {
            return -1;
        }
        n = send(fd, p, len, 0);
        if (n <= 0) {
            return -1;
        }
        p += n;
        len -= n;
    }
    return 0;
}

static void send_text(int fd, int code, const char *reason,
                      const char *body, const char *extra)
{
    char hdr[256];
    int n;
    int len = (int)strlen(body);

    n = snprintf(hdr, sizeof(hdr),
                 "HTTP/1.1 %d %s\r\n"
                 "Content-Type: text/plain; charset=utf-8\r\n"
                 "Content-Length: %d\r\n"
                 "Cache-Control: no-store\r\n"
                 "Connection: close\r\n"
                 "%s"
                 "\r\n",
                 code, reason, len, extra ? extra : "");
    if (n > 0 && n < (int)sizeof(hdr)) {
        if (send_all_timeout(fd, hdr, n) == 0) {
            send_all_timeout(fd, body, len);
        }
    }
}

static void send_jpeg(int fd, const uint8_t *data, int len)
{
    char hdr[256];
    int n = snprintf(hdr, sizeof(hdr),
                     "HTTP/1.1 200 OK\r\n"
                     "Content-Type: image/jpeg\r\n"
                     "Content-Length: %d\r\n"
                     "Cache-Control: no-store\r\n"
                     "Connection: close\r\n"
                     "\r\n", len);
    if (n <= 0 || n >= (int)sizeof(hdr)) {
        return;
    }
    if (send_all_timeout(fd, hdr, n) == 0) {
        send_all_timeout(fd, data, len);
    }
}

static void camera_snapshot(int fd)
{
    uint8_t *snap = NULL;
    uint32_t start_seq;
    bool got;
    int n = 0;

    if (s_busy) {
        send_text(fd, 503, "Service Unavailable", "camera busy", NULL);
        return;
    }
    s_busy = true;
    s_stop_req = false;

    if (!camera_preview_start()) {
        s_busy = false;
        send_text(fd, 503, "Service Unavailable", "camera unavailable", NULL);
        return;
    }

    start_seq = s_seq;
    got = camera_wait_frame(start_seq, CAM_WAIT_TIMEOUT_MS);
    if (got) {
        snap = (uint8_t *)psram_malloc(CAM_JPEG_MAX);
        if (snap) {
            n = camera_copy_latest(snap, CAM_JPEG_MAX);
        }
    }

    camera_preview_stop();
    s_busy = false;

    if (n <= 0) {
        if (snap) {
            os_free(snap);
        }
        send_text(fd, 503, "Service Unavailable", "camera capture failed", NULL);
        return;
    }
    send_jpeg(fd, snap, n);
    os_free(snap);
}

static void camera_stream(int fd)
{
    static const char stream_hdr[] =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: multipart/x-mixed-replace; boundary=frame\r\n"
        "Cache-Control: no-store\r\n"
        "Connection: close\r\n"
        "\r\n";
    uint32_t last_seq;
    char frame_hdr[128];
    int hdr_len;

    if (s_busy) {
        send_text(fd, 503, "Service Unavailable", "camera busy", NULL);
        return;
    }
    s_busy = true;
    s_stop_req = false;

    if (!camera_preview_start()) {
        s_busy = false;
        send_text(fd, 503, "Service Unavailable", "camera unavailable", NULL);
        return;
    }

    if (send_all_timeout(fd, stream_hdr, (int)sizeof(stream_hdr) - 1) != 0) {
        camera_preview_stop();
        s_busy = false;
        return;
    }

    last_seq = s_seq;
    while (!s_stop_req && !video_preview_stop_requested()) {
        int n;

        if (s_seq == last_seq) {
            rtos_delay_milliseconds(50);
            continue;
        }
        n = camera_copy_latest(s_send_buf, CAM_JPEG_MAX);
        last_seq = s_seq;
        if (n <= 0) {
            continue;
        }

        hdr_len = snprintf(frame_hdr, sizeof(frame_hdr),
                           "--frame\r\n"
                           "Content-Type: image/jpeg\r\n"
                           "Content-Length: %d\r\n"
                           "\r\n", n);
        if (hdr_len <= 0 || hdr_len >= (int)sizeof(frame_hdr)) {
            break;
        }
        if (send_all_timeout(fd, frame_hdr, hdr_len) != 0) {
            break;
        }
        if (send_all_timeout(fd, s_send_buf, n) != 0) {
            break;
        }
        if (send_all_timeout(fd, "\r\n", 2) != 0) {
            break;
        }
        rtos_delay_milliseconds(CAM_STREAM_DELAY_MS);
    }

    camera_preview_stop();
    s_busy = false;
}

static void camera_handle_client(int fd)
{
    char req[1024];
    char method[8];
    char raw_path[256];
    char *path;
    char *query;
    int total = 0;

    for (;;) {
        int n;

        if (total >= (int)sizeof(req) - 1) {
            break;
        }
        if (wait_fd(fd, false, 3) <= 0) {
            break;
        }
        n = recv(fd, req + total, sizeof(req) - 1 - total, 0);
        if (n <= 0) {
            break;
        }
        total += n;
        req[total] = 0;
        if (strstr(req, "\r\n\r\n")) {
            break;
        }
    }
    if (total <= 0) {
        return;
    }

    if (sscanf(req, "%7s %255s", method, raw_path) != 2) {
        send_text(fd, 400, "Bad Request", "bad request", NULL);
        return;
    }
    if (strcmp(method, "GET") != 0) {
        send_text(fd, 405, "Method Not Allowed", "method not allowed",
                  "Allow: GET\r\n");
        return;
    }

    path = raw_path;
    query = strchr(path, '?');
    if (query) {
        *query++ = 0;
    }

    if (!http_config_query_auth(query)) {
        send_text(fd, 401, "Unauthorized", "unauthorized", NULL);
        return;
    }

    if (strcmp(path, "/snapshot") == 0) {
        camera_snapshot(fd);
    } else if (strcmp(path, "/stream") == 0) {
        camera_stream(fd);
    } else if (strcmp(path, "/") == 0) {
        send_text(fd, 200, "OK",
                  "camera endpoints: /snapshot /stream\n", NULL);
    } else {
        send_text(fd, 404, "Not Found", "not found", NULL);
    }
}

/* ------------------------------------------------------------------ */
/* Server task                                                         */
/* ------------------------------------------------------------------ */

static void camera_http_thread(beken_thread_arg_t arg)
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
    addr.sin_port = htons(CONFIG_HTTP_CAMERA_PORT);

    for (attempt = 0; attempt < 10; attempt++) {
        if (listen_fd >= 0) {
            close(listen_fd);
            listen_fd = -1;
        }
        listen_fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listen_fd < 0) {
            BK_LOGW(TAG, "socket failed, retry %d", attempt + 1);
            rtos_delay_milliseconds(1000);
            continue;
        }
        setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
        if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
            BK_LOGW(TAG, "bind %d failed, retry %d",
                    CONFIG_HTTP_CAMERA_PORT, attempt + 1);
            rtos_delay_milliseconds(1000);
            continue;
        }
        if (listen(listen_fd, 2) < 0) {
            BK_LOGW(TAG, "listen failed, retry %d", attempt + 1);
            rtos_delay_milliseconds(1000);
            continue;
        }
        listening = true;
        break;
    }

    if (!listening) {
        BK_LOGE(TAG, "camera server could not start");
        goto exit;
    }

    BK_LOGI(TAG, "camera server listening on port %d", CONFIG_HTTP_CAMERA_PORT);

    for (;;) {
        fd_set rfds;
        struct timeval tv;
        int ret;
        int fd;

        FD_ZERO(&rfds);
        FD_SET(listen_fd, &rfds);
        tv.tv_sec = 1;
        tv.tv_usec = 0;

        ret = select(listen_fd + 1, &rfds, NULL, NULL, &tv);
        if (ret <= 0 || !FD_ISSET(listen_fd, &rfds)) {
            continue;
        }
        fd = accept(listen_fd, NULL, NULL);
        if (fd < 0) {
            continue;
        }
        camera_handle_client(fd);
        close(fd);
    }

exit:
    if (listen_fd >= 0) {
        close(listen_fd);
    }
    BK_LOGE(TAG, "camera server stopped");
    s_server_started = false;
    rtos_delete_thread(NULL);
}

int http_camera_start(void)
{
    if (s_server_started) {
        return BK_OK;
    }
    s_server_started = true;
    if (rtos_create_thread(NULL, BEKEN_APPLICATION_PRIORITY, "http_cam",
                           camera_http_thread, 8192, 0) != kNoErr) {
        s_server_started = false;
        BK_LOGE(TAG, "create camera task failed");
        return BK_FAIL;
    }
    return BK_OK;
}

void http_camera_get_status(http_camera_status_t *status)
{
    if (!status) {
        return;
    }
    status->agora_video = video_is_started();
    status->preview_active = s_busy;
    status->available = !status->agora_video && !status->preview_active;
}

void http_camera_request_stop(void)
{
    s_stop_req = true;
}

#endif /* CONFIG_HTTP_CAMERA && CONFIG_HTTP_CONFIG_SERVER && CONFIG_SYS_CPU0 */
