#pragma once

/* Internal to the web_ui component. */

#include <stdbool.h>
#include "esp_err.h"
#include "esp_http_server.h"

/** true if b64 is base64("admin:<web password>"), compared in constant time. */
bool web_ui_password_b64_ok(const char *b64);

/** Register GET /drive and the /ws WebSocket, start the status broadcast. */
esp_err_t ws_drive_start(httpd_handle_t hd);

/** httpd close_fn: forget the client (stop the car if it was in control), close the socket. */
void ws_drive_on_close(httpd_handle_t hd, int sockfd);
