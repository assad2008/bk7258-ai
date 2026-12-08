#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool available;
    bool preview_active;
    bool agora_video;
} http_camera_status_t;

/* Start the camera preview HTTP server (snapshot + MJPEG stream). */
int http_camera_start(void);

/* Report whether the camera can be used right now. */
void http_camera_get_status(http_camera_status_t *status);

/* Ask an active preview to stop (used by the web UI and by video_turn_on). */
void http_camera_request_stop(void);

#ifdef __cplusplus
}
#endif
