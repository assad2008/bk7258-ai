#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Start the local HTTP configuration server.
 *
 * The server listens on CONFIG_HTTP_CONFIG_SERVER_PORT (default 80) on all
 * interfaces and is only compiled for CPU0.
 */
int http_config_server_start(void);

/*
 * Validate the optional access token supplied as ?token=... on a camera
 * request.  Returns true when no token is configured or when it matches.
 */
bool http_config_query_auth(const char *query);

#ifdef __cplusplus
}
#endif
