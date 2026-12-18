/*
 * ws_drive: GET /drive (phone control page) and the /ws WebSocket.
 *
 * Protocol (JSON text frames, see docs/ARCHITECTURE.md):
 *   in:  {"auth":"<base64 admin:password>"}   first, everything else ignored until accepted
 *        {"mode":"drive"|"test"}               switch mode, stops all outputs
 *        {"stop":true}                         stop all outputs
 *        {"t":-1000..1000,"s":-1000..1000}     joystick (drive mode), feeds the failsafe
 *        {"test":{"ch":"LA"|"LB"|"RA"|"RB","duty":0..1000}}   test mode, feeds the failsafe
 *   out: {"auth":true,"pins":{"LA":11,..}}     login accepted, with the motor GPIOs
 *        {"auth":false}                        login refused
 *        {"mode":..,"out":{..},"failsafe":bool,"control":bool}   about 5 Hz
 *
 * Client state is only touched in the HTTP server task (handlers, close_fn
 * and httpd_queue_work callbacks all run there), so it needs no lock.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_http_server.h"
#include "cJSON.h"

#include "drive.h"
#include "failsafe.h"
#include "ota_update.h"
#include "web_ui_priv.h"

static const char *TAG = "ws_drive";

#define WS_MAX_CLIENTS    4
#define WS_MAX_MSG        256
#define STATUS_PERIOD_MS  200

extern const char drive_html_start[] asm("_binary_drive_html_start");
extern const char drive_html_end[]   asm("_binary_drive_html_end");

typedef struct {
    int fd;          /* -1 = free slot */
    bool authed;
} ws_client_t;

static httpd_handle_t s_hd;
static ws_client_t s_clients[WS_MAX_CLIENTS];
static int s_ctrl_fd = -1;                 /* the one client whose commands count */
static volatile int s_authed_count;        /* read by the status task */
static volatile bool s_status_pending;

/* ---------- clients (HTTP server task only) ---------- */

static ws_client_t *client_find(int fd)
{
    for (int i = 0; i < WS_MAX_CLIENTS; i++) {
        if (s_clients[i].fd == fd) {
            return &s_clients[i];
        }
    }
    return NULL;
}

static void send_text(int fd, const char *text)
{
    httpd_ws_frame_t f = {
        .final = true,
        .type = HTTPD_WS_TYPE_TEXT,
        .payload = (uint8_t *)text,
        .len = strlen(text),
    };
    esp_err_t err = httpd_ws_send_frame_async(s_hd, fd, &f);
    if (err != ESP_OK) {
        ESP_LOGD(TAG, "send to %d: %s", fd, esp_err_to_name(err));
        httpd_sess_trigger_close(s_hd, fd);
    }
}

void ws_drive_on_close(httpd_handle_t hd, int sockfd)
{
    ws_client_t *c = client_find(sockfd);
    if (c) {
        if (c->authed) {
            s_authed_count--;
        }
        c->fd = -1;
        c->authed = false;
        ESP_LOGI(TAG, "WebSocket client %d closed", sockfd);
    }
    if (sockfd == s_ctrl_fd) {
        s_ctrl_fd = -1;
        failsafe_trip("controlling WebSocket closed");
    }
    close(sockfd);
}

/* ---------- commands ---------- */

static bool get_int(const cJSON *obj, const char *key, int min, int max, int *out)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!cJSON_IsNumber(v)) {
        return false;
    }
    double d = v->valuedouble;
    if (d < min || d > max || d != (double)(int)d) {
        return false;
    }
    *out = (int)d;
    return true;
}

/* Returns false for a malformed or out-of-range command. */
static bool apply_command(const cJSON *root)
{
    esp_err_t err = ESP_OK;
    const cJSON *v;
    int t, s;

    if ((v = cJSON_GetObjectItemCaseSensitive(root, "mode")) != NULL) {
        if (!cJSON_IsString(v)) {
            return false;
        }
        if (strcmp(v->valuestring, "drive") == 0) {
            err = drive_set_mode(DRIVE_MODE_DRIVE);
        } else if (strcmp(v->valuestring, "test") == 0) {
            err = drive_set_mode(DRIVE_MODE_TEST);
        } else {
            return false;
        }
    } else if ((v = cJSON_GetObjectItemCaseSensitive(root, "stop")) != NULL) {
        if (!cJSON_IsTrue(v)) {
            return false;
        }
        err = drive_stop();
    } else if ((v = cJSON_GetObjectItemCaseSensitive(root, "test")) != NULL) {
        const cJSON *ch = cJSON_GetObjectItemCaseSensitive(v, "ch");
        int duty;
        if (!cJSON_IsObject(v) || !cJSON_IsString(ch) || !get_int(v, "duty", 0, DRIVE_CMD_MAX, &duty)) {
            return false;
        }
        drive_ch_t c = DRIVE_CH_COUNT;
        for (int i = 0; i < DRIVE_CH_COUNT; i++) {
            if (strcmp(ch->valuestring, drive_ch_name(i)) == 0) {
                c = i;
            }
        }
        if (c == DRIVE_CH_COUNT) {
            return false;
        }
        err = failsafe_feed();
        if (err == ESP_OK) {
            err = drive_test_set(c, (uint16_t)duty);
        }
    } else if (get_int(root, "t", -DRIVE_CMD_MAX, DRIVE_CMD_MAX, &t) &&
               get_int(root, "s", -DRIVE_CMD_MAX, DRIVE_CMD_MAX, &s)) {
        err = failsafe_feed();
        if (err == ESP_OK) {
            err = drive_set((int16_t)t, (int16_t)s);
        }
    } else {
        return false;
    }

    if (err != ESP_OK) {
        failsafe_trip("drive command not accepted");
    }
    return true;
}

/* Login accepted: also tell the page which GPIO carries which output (pinout picture). */
static void send_auth_ok(int fd)
{
    char msg[96];
    snprintf(msg, sizeof(msg), "{\"auth\":true,\"pins\":{\"LA\":%d,\"LB\":%d,\"RA\":%d,\"RB\":%d}}",
             drive_ch_gpio(DRIVE_CH_LA), drive_ch_gpio(DRIVE_CH_LB),
             drive_ch_gpio(DRIVE_CH_RA), drive_ch_gpio(DRIVE_CH_RB));
    send_text(fd, msg);
}

/*
 * Slot of a client, taken on its first frame. ESP-IDF v6.1 completes the
 * WebSocket handshake itself and does not call the URI handler for it, so the
 * first frame is the first time this code sees the socket.
 */
static ws_client_t *client_get_or_add(int fd)
{
    ws_client_t *c = client_find(fd);
    if (!c && (c = client_find(-1)) != NULL) {
        c->fd = fd;
        c->authed = false;
        ESP_LOGI(TAG, "WebSocket client %d connected", fd);
    }
    return c;
}

static void handle_message(ws_client_t *c, const char *text)
{
    int fd = c->fd;
    cJSON *root = cJSON_Parse(text);
    const cJSON *auth = cJSON_IsObject(root) ? cJSON_GetObjectItemCaseSensitive(root, "auth") : NULL;

    if (!c->authed) {
        /* Before login only the auth message counts; it can never stop or move the car. */
        if (cJSON_IsString(auth) && web_ui_password_b64_ok(auth->valuestring)) {
            c->authed = true;
            s_authed_count++;
            if (s_ctrl_fd < 0) {
                s_ctrl_fd = fd;
            }
            ESP_LOGI(TAG, "WebSocket client %d logged in%s", fd, s_ctrl_fd == fd ? ", in control" : "");
            send_auth_ok(fd);
        } else {
            ESP_LOGW(TAG, "WebSocket client %d: wrong password or no login, ignored", fd);
            send_text(fd, "{\"auth\":false}");
        }
        cJSON_Delete(root);
        return;
    }

    if (auth) {
        send_auth_ok(fd);   /* repeated login after a page reload: harmless */
    } else {
        if (s_ctrl_fd < 0) {
            s_ctrl_fd = fd;                   /* the previous controller left */
            ESP_LOGI(TAG, "WebSocket client %d takes control", fd);
        }
        if (s_ctrl_fd != fd) {
            ESP_LOGD(TAG, "Client %d is not in control, command ignored", fd);
        } else if (ota_update_in_progress()) {
            failsafe_trip("OTA update in progress");
        } else if (!cJSON_IsObject(root) || !apply_command(root)) {
            ESP_LOGW(TAG, "Malformed command from %d: %.64s", fd, text);
            failsafe_trip("malformed command");
        }
    }
    cJSON_Delete(root);
}

/* ---------- handlers ---------- */

static esp_err_t drive_page_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, drive_html_start, drive_html_end - drive_html_start - 1);
}

static esp_err_t ws_handler(httpd_req_t *req)
{
    int fd = httpd_req_to_sockfd(req);

    httpd_ws_frame_t f = { 0 };
    esp_err_t err = httpd_ws_recv_frame(req, &f, 0);
    if (err != ESP_OK) {
        return err;
    }
    if (f.len > WS_MAX_MSG) {
        ESP_LOGW(TAG, "Frame of %u bytes from %d, closing", (unsigned)f.len, fd);
        return ESP_FAIL;      /* closes the socket; close_fn stops the car if needed */
    }
    char buf[WS_MAX_MSG + 1];
    f.payload = (uint8_t *)buf;
    err = httpd_ws_recv_frame(req, &f, WS_MAX_MSG);
    if (err != ESP_OK) {
        return err;
    }
    buf[f.len] = '\0';

    if (f.type == HTTPD_WS_TYPE_PONG) {
        return ESP_OK;        /* read above so the stream stays aligned; we send no pings */
    }
    ws_client_t *c = client_get_or_add(fd);
    if (!c) {
        ESP_LOGW(TAG, "Too many WebSocket clients, closing %d", fd);
        return ESP_FAIL;
    }
    if (f.type == HTTPD_WS_TYPE_TEXT) {
        handle_message(c, buf);
    } else if (fd == s_ctrl_fd) {
        failsafe_trip("unexpected frame type");
    }
    return ESP_OK;
}

/* ---------- status broadcast ---------- */

static void broadcast_status(void *arg)
{
    s_status_pending = false;
    uint16_t out[DRIVE_CH_COUNT];
    drive_get_outputs(out);
    const char *mode = drive_get_mode() == DRIVE_MODE_TEST ? "test" : "drive";
    bool tripped = failsafe_tripped();

    for (int i = 0; i < WS_MAX_CLIENTS; i++) {
        ws_client_t *c = &s_clients[i];
        if (c->fd < 0 || !c->authed) {
            continue;
        }
        if (httpd_ws_get_fd_info(s_hd, c->fd) != HTTPD_WS_CLIENT_WEBSOCKET) {
            continue;
        }
        char msg[160];
        snprintf(msg, sizeof(msg),
                 "{\"mode\":\"%s\",\"out\":{\"LA\":%u,\"LB\":%u,\"RA\":%u,\"RB\":%u},"
                 "\"failsafe\":%s,\"control\":%s}",
                 mode, out[0], out[1], out[2], out[3],
                 tripped ? "true" : "false", c->fd == s_ctrl_fd ? "true" : "false");
        send_text(c->fd, msg);
    }
}

static void status_task(void *arg)
{
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(STATUS_PERIOD_MS));
        /* Skip a round while the previous one has not run yet (e.g. during an OTA upload). */
        if (s_authed_count > 0 && !s_status_pending) {
            s_status_pending = true;
            if (httpd_queue_work(s_hd, broadcast_status, NULL) != ESP_OK) {
                s_status_pending = false;
            }
        }
    }
}

esp_err_t ws_drive_start(httpd_handle_t hd)
{
    s_hd = hd;
    for (int i = 0; i < WS_MAX_CLIENTS; i++) {
        s_clients[i].fd = -1;
        s_clients[i].authed = false;
    }

    const httpd_uri_t page = { .uri = "/drive", .method = HTTP_GET, .handler = drive_page_get };
    const httpd_uri_t ws = {
        .uri = "/ws",
        .method = HTTP_GET,
        .handler = ws_handler,
        .is_websocket = true,
    };
    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(hd, &page), TAG, "register /drive");
    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(hd, &ws), TAG, "register /ws");

    if (xTaskCreate(status_task, "ws_status", 2560, NULL, 4, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
