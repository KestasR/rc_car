/*
 * web_ui: HTTP status page, JSON status, OTA upload and re-provisioning, mDNS.
 * The /drive page and its WebSocket live in ws_drive.c.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <inttypes.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_http_server.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_app_desc.h"
#include "esp_ota_ops.h"
#include "mbedtls/base64.h"
#include "mdns.h"

#include "drive.h"
#include "failsafe.h"
#include "ota_update.h"
#include "net_prov.h"
#include "web_ui.h"
#include "web_ui_priv.h"

_Static_assert(sizeof(CONFIG_RC_WEB_PASSWORD) >= 9,
               "Set the web UI password (min 8 characters): "
               "idf.py menuconfig -> RC_CAR -> Web UI -> RC_WEB_PASSWORD");

static const char *TAG = "web_ui";

#define WEB_USER        "admin"
#define OTA_CHUNK_LEN   4096
#define RESTART_DELAY_MS 1000
#define OTA_STOP_WAIT_MS 200

extern const char index_html_start[] asm("_binary_index_html_start");
extern const char index_html_end[]   asm("_binary_index_html_end");

static httpd_handle_t s_server;
/* "Basic " + base64("admin:<password>") */
static char s_expected_auth[8 + 4 * ((sizeof(WEB_USER ":" CONFIG_RC_WEB_PASSWORD) + 2) / 3) + 1];

/* ---------- helpers ---------- */

static esp_err_t build_expected_auth(void)
{
    static const char creds[] = WEB_USER ":" CONFIG_RC_WEB_PASSWORD;
    size_t olen = 0;
    strcpy(s_expected_auth, "Basic ");
    int ret = mbedtls_base64_encode((unsigned char *)s_expected_auth + 6, sizeof(s_expected_auth) - 6,
                                    &olen, (const unsigned char *)creds, strlen(creds));
    return ret == 0 ? ESP_OK : ESP_FAIL;
}

/* Constant-time comparison so the password cannot be guessed byte by byte from timing. */
static bool auth_equal(const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b);
    unsigned char diff = (unsigned char)(la != lb);
    for (size_t i = 0; i < lb; i++) {
        diff |= (unsigned char)(a[i < la ? i : 0] ^ b[i]);
    }
    return diff == 0;
}

bool web_ui_password_b64_ok(const char *b64)
{
    return auth_equal(b64, s_expected_auth + 6);   /* skip "Basic " */
}

static bool check_auth(httpd_req_t *req)
{
    char hdr[sizeof(s_expected_auth) + 16];
    size_t len = httpd_req_get_hdr_value_len(req, "Authorization");
    if (len == 0 || len >= sizeof(hdr) ||
        httpd_req_get_hdr_value_str(req, "Authorization", hdr, sizeof(hdr)) != ESP_OK ||
        !auth_equal(hdr, s_expected_auth)) {
        ESP_LOGW(TAG, "Rejected %s %s: bad or missing credentials",
                 req->method == HTTP_POST ? "POST" : "request", req->uri);
        /* No WWW-Authenticate header: the page asks for the password itself,
         * so the browser should not pop up its own dialog. */
        httpd_resp_set_status(req, "401 Unauthorized");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"error\":\"wrong password\"}");
        return false;
    }
    return true;
}

static esp_err_t send_json_error(httpd_req_t *req, const char *status, const char *msg)
{
    char body[96];
    snprintf(body, sizeof(body), "{\"error\":\"%s\"}", msg);
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, body);
}

/* Copy src into dst as JSON string content (without quotes). */
static void json_escape(char *dst, size_t dst_len, const char *src, size_t src_len)
{
    size_t o = 0;
    for (size_t i = 0; i < src_len && src[i] && o + 7 < dst_len; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == '"' || c == '\\') {
            dst[o++] = '\\';
            dst[o++] = (char)c;
        } else if (c < 0x20) {
            o += snprintf(dst + o, dst_len - o, "\\u%04x", c);
        } else {
            dst[o++] = (char)c;
        }
    }
    dst[o] = '\0';
}

typedef enum { DEFERRED_RESTART, DEFERRED_REPROVISION } deferred_action_t;

static void deferred_task(void *arg)
{
    deferred_action_t action = (deferred_action_t)(uintptr_t)arg;
    vTaskDelay(pdMS_TO_TICKS(RESTART_DELAY_MS)); /* let the HTTP response go out */
    if (action == DEFERRED_REPROVISION) {
        esp_err_t err = net_prov_reprovision();
        ESP_LOGE(TAG, "Re-provision failed: %s", esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "Restarting");
        esp_restart();
    }
    vTaskDelete(NULL);
}

static esp_err_t schedule(deferred_action_t action)
{
    BaseType_t ok = xTaskCreate(deferred_task, "web_deferred", 3072, (void *)(uintptr_t)action, 5, NULL);
    return ok == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

static const char *ota_state_str(const esp_partition_t *p)
{
    esp_ota_img_states_t st;
    if (!p || esp_ota_get_state_partition(p, &st) != ESP_OK) {
        return "unknown";
    }
    switch (st) {
    case ESP_OTA_IMG_NEW:            return "new";
    case ESP_OTA_IMG_PENDING_VERIFY: return "pending_verify";
    case ESP_OTA_IMG_VALID:          return "valid";
    case ESP_OTA_IMG_INVALID:        return "invalid";
    case ESP_OTA_IMG_ABORTED:        return "aborted";
    default:                         return "undefined";
    }
}

static const char *reset_reason_str(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON:   return "power-on";
    case ESP_RST_EXT:       return "external";
    case ESP_RST_SW:        return "software";
    case ESP_RST_PANIC:     return "panic";
    case ESP_RST_INT_WDT:   return "interrupt watchdog";
    case ESP_RST_TASK_WDT:  return "task watchdog";
    case ESP_RST_WDT:       return "other watchdog";
    case ESP_RST_DEEPSLEEP: return "deep sleep";
    case ESP_RST_BROWNOUT:  return "brownout";
    case ESP_RST_SDIO:      return "sdio";
    case ESP_RST_USB:       return "usb";
    case ESP_RST_JTAG:      return "jtag";
    default:                return "unknown";
    }
}

/* ---------- handlers ---------- */

static esp_err_t index_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, index_html_start, index_html_end - index_html_start - 1);
}

static esp_err_t status_get(httpd_req_t *req)
{
    const esp_app_desc_t *app = esp_app_get_description();
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);

    char ssid[2 * 33 * 6 + 1] = "";
    int rssi = 0;
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        json_escape(ssid, sizeof(ssid), (const char *)ap.ssid, sizeof(ap.ssid));
        rssi = ap.rssi;
    }

    char ip[16] = "";
    esp_netif_ip_info_t ipi;
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (netif && esp_netif_get_ip_info(netif, &ipi) == ESP_OK) {
        snprintf(ip, sizeof(ip), IPSTR, IP2STR(&ipi.ip));
    }

    char version[sizeof(app->version) * 6 + 1];
    json_escape(version, sizeof(version), app->version, sizeof(app->version));

    char *body = malloc(1024);
    if (!body) {
        return send_json_error(req, "500 Internal Server Error", "out of memory");
    }
    snprintf(body, 1024,
             "{\"project\":\"%s\",\"version\":\"%s\",\"idf\":\"%s\",\"built\":\"%s %s\","
             "\"uptime_s\":%" PRId64 ",\"reset_reason\":\"%s\","
             "\"running_partition\":\"%s\",\"next_partition\":\"%s\",\"ota_state\":\"%s\","
             "\"ota_in_progress\":%s,"
             "\"heap_internal_free\":%u,\"heap_internal_min\":%u,\"heap_psram_free\":%u,"
             "\"ssid\":\"%s\",\"rssi\":%d,\"ip\":\"%s\",\"hostname\":\"%s\"}",
             app->project_name, version, esp_get_idf_version(), app->date, app->time,
             esp_timer_get_time() / 1000000, reset_reason_str(esp_reset_reason()),
             running ? running->label : "?", next ? next->label : "?", ota_state_str(running),
             ota_update_in_progress() ? "true" : "false",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             ssid, rssi, ip, CONFIG_RC_HOSTNAME);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_sendstr(req, body);
    free(body);
    return err;
}

static esp_err_t ota_post(httpd_req_t *req)
{
    if (!check_auth(req)) {
        return ESP_OK;
    }
    if (req->content_len == 0) {
        return send_json_error(req, "400 Bad Request", "empty body");
    }
    /* The motors must be off before flash writes start: the drive task and
     * the WebSocket are starved while the HTTP task streams the image. */
    failsafe_trip("OTA upload");
    esp_err_t err = drive_stop_wait(pdMS_TO_TICKS(OTA_STOP_WAIT_MS));
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {   /* INVALID_STATE: drive never started */
        ESP_LOGE(TAG, "Outputs not confirmed off (%s), upload refused", esp_err_to_name(err));
        return send_json_error(req, "503 Service Unavailable", "could not stop the motors");
    }
    err = ota_update_begin();
    if (err == ESP_ERR_INVALID_STATE) {
        return send_json_error(req, "409 Conflict", "update already in progress");
    } else if (err != ESP_OK) {
        return send_json_error(req, "500 Internal Server Error", esp_err_to_name(err));
    }

    ESP_LOGI(TAG, "OTA upload started, %u bytes", (unsigned)req->content_len);
    char *buf = malloc(OTA_CHUNK_LEN);
    if (!buf) {
        ota_update_abort();
        return send_json_error(req, "500 Internal Server Error", "out of memory");
    }

    size_t remaining = req->content_len;
    int timeouts = 0;
    while (remaining > 0) {
        int n = httpd_req_recv(req, buf, remaining < OTA_CHUNK_LEN ? remaining : OTA_CHUNK_LEN);
        if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts <= 3) {
            continue;
        }
        if (n <= 0) {
            ESP_LOGE(TAG, "OTA upload interrupted (%d), %u bytes missing", n, (unsigned)remaining);
            free(buf);
            ota_update_abort();
            return ESP_FAIL; /* closes the connection */
        }
        timeouts = 0;
        err = ota_update_write(buf, n);
        if (err != ESP_OK) {
            free(buf);
            ota_update_abort();
            return send_json_error(req, "400 Bad Request",
                                   err == ESP_ERR_INVALID_VERSION ? "not an RC_CAR image for this chip"
                                                                  : "flash write failed");
        }
        remaining -= n;
    }
    free(buf);

    err = ota_update_finish();
    if (err != ESP_OK) {
        return send_json_error(req, "400 Bad Request", "image verification failed");
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"result\":\"ok\",\"restarting\":true}");
    return schedule(DEFERRED_RESTART);
}

static esp_err_t reprovision_post(httpd_req_t *req)
{
    if (!check_auth(req)) {
        return ESP_OK;
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"result\":\"ok\",\"restarting\":true}");
    return schedule(DEFERRED_REPROVISION);
}

/* ---------- start ---------- */

static esp_err_t mdns_start(void)
{
    ESP_RETURN_ON_ERROR(mdns_init(), TAG, "mdns_init");
    ESP_RETURN_ON_ERROR(mdns_hostname_set(CONFIG_RC_HOSTNAME), TAG, "mdns hostname");
    ESP_RETURN_ON_ERROR(mdns_instance_name_set("RC_CAR"), TAG, "mdns instance");
    ESP_RETURN_ON_ERROR(mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0), TAG, "mdns service");
    return ESP_OK;
}

esp_err_t web_ui_start(void)
{
    ESP_RETURN_ON_FALSE(s_server == NULL, ESP_ERR_INVALID_STATE, TAG, "already started");
    ESP_RETURN_ON_ERROR(build_expected_auth(), TAG, "auth setup");

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 6144;
    cfg.max_uri_handlers = 8;
    cfg.lru_purge_enable = true;
    cfg.recv_wait_timeout = 10;
    cfg.close_fn = ws_drive_on_close;
    ESP_RETURN_ON_ERROR(httpd_start(&s_server, &cfg), TAG, "httpd_start");

    const httpd_uri_t uris[] = {
        { .uri = "/",                .method = HTTP_GET,  .handler = index_get },
        { .uri = "/api/status",      .method = HTTP_GET,  .handler = status_get },
        { .uri = "/api/ota",         .method = HTTP_POST, .handler = ota_post },
        { .uri = "/api/reprovision", .method = HTTP_POST, .handler = reprovision_post },
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        esp_err_t err = httpd_register_uri_handler(s_server, &uris[i]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "register %s: %s", uris[i].uri, esp_err_to_name(err));
            httpd_stop(s_server);
            s_server = NULL;
            return err;
        }
    }

    esp_err_t err = ws_drive_start(s_server);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "drive page / WebSocket: %s", esp_err_to_name(err));
        httpd_stop(s_server);
        s_server = NULL;
        return err;
    }

    err = mdns_start();
    if (err != ESP_OK) {
        /* Not fatal: the page is still reachable by IP address. */
        ESP_LOGW(TAG, "mDNS unavailable (%s), use the IP address", esp_err_to_name(err));
    }
    ESP_LOGI(TAG, "Web UI at http://%s.local/", CONFIG_RC_HOSTNAME);
    return ESP_OK;
}
