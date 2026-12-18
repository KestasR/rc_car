/*
 * net_prov: NVS, Wi-Fi STA and BLE provisioning (network_provisioning, security 2).
 */
#include <stdio.h>
#include <inttypes.h>
#include <string.h>
#include <stdlib.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"

#include "esp_log.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "nvs_flash.h"
#include "driver/gpio.h"

#include "esp_srp.h"
#include "network_provisioning/manager.h"
#include "network_provisioning/scheme_ble.h"
#include "qrcode.h"

#include "net_prov.h"

_Static_assert(sizeof(CONFIG_RC_PROV_PASSWORD) >= 9,
               "Set the BLE provisioning password (min 8 characters): "
               "idf.py menuconfig -> RC_CAR -> Provisioning -> RC_PROV_PASSWORD");

static const char *TAG = "net_prov";

/* The ESP BLE Provisioning app uses "wifiprov" unless a QR code says otherwise. */
#define PROV_USERNAME        "wifiprov"
#define PROV_SALT_LEN        16
#define CONNECTED_BIT        BIT0

#define RECONNECT_MIN_MS     1000
#define RECONNECT_MAX_MS     30000
#define BUTTON_POLL_MS       50

static EventGroupHandle_t s_events;
static esp_timer_handle_t s_reconnect_timer;
static uint32_t s_reconnect_delay_ms = RECONNECT_MIN_MS;
/* true once the station should be kept connected by us (not by the manager) */
static volatile bool s_auto_reconnect;

/* Security 2 parameters must stay valid until NETWORK_PROV_END. */
static network_prov_security2_params_t s_sec2;
static char *s_salt;
static char *s_verifier;

static void reconnect_timer_cb(void *arg)
{
    esp_err_t err = esp_wifi_connect();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "esp_wifi_connect: %s", esp_err_to_name(err));
    }
}

static void schedule_reconnect(void)
{
    ESP_LOGI(TAG, "Reconnecting in %" PRIu32 " ms", s_reconnect_delay_ms);
    esp_timer_stop(s_reconnect_timer); /* ESP_ERR_INVALID_STATE if not running: fine */
    esp_err_t err = esp_timer_start_once(s_reconnect_timer, (uint64_t)s_reconnect_delay_ms * 1000);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "reconnect timer: %s", esp_err_to_name(err));
    }
    s_reconnect_delay_ms *= 2;
    if (s_reconnect_delay_ms > RECONNECT_MAX_MS) {
        s_reconnect_delay_ms = RECONNECT_MAX_MS;
    }
}

static void free_sec2_params(void)
{
    free(s_salt);
    free(s_verifier);
    s_salt = NULL;
    s_verifier = NULL;
    memset(&s_sec2, 0, sizeof(s_sec2));
}

static void event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == NETWORK_PROV_EVENT) {
        switch (id) {
        case NETWORK_PROV_START:
            ESP_LOGI(TAG, "Provisioning started");
            break;
        case NETWORK_PROV_WIFI_CRED_RECV: {
            const wifi_sta_config_t *cfg = (const wifi_sta_config_t *)data;
            ESP_LOGI(TAG, "Received credentials for SSID \"%.*s\"",
                     (int)sizeof(cfg->ssid), (const char *)cfg->ssid);
            break;
        }
        case NETWORK_PROV_WIFI_CRED_FAIL: {
            const network_prov_wifi_sta_fail_reason_t *reason = data;
            ESP_LOGE(TAG, "Provisioning failed: %s. Send the credentials again from the app.",
                     (*reason == NETWORK_PROV_WIFI_STA_AUTH_ERROR) ?
                     "Wi-Fi authentication failed" : "access point not found");
            esp_err_t err = network_prov_mgr_reset_wifi_sm_state_on_failure();
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "reset state machine: %s", esp_err_to_name(err));
            }
            break;
        }
        case NETWORK_PROV_WIFI_CRED_SUCCESS:
            ESP_LOGI(TAG, "Provisioning successful");
            break;
        case NETWORK_PROV_END: {
            s_auto_reconnect = true;
            esp_err_t err = network_prov_mgr_deinit();
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "network_prov_mgr_deinit: %s", esp_err_to_name(err));
            }
            free_sec2_params();
            break;
        }
        default:
            break;
        }
    } else if (base == WIFI_EVENT) {
        switch (id) {
        case WIFI_EVENT_STA_START:
            if (s_auto_reconnect) {
                esp_err_t err = esp_wifi_connect();
                if (err != ESP_OK) {
                    ESP_LOGW(TAG, "esp_wifi_connect: %s", esp_err_to_name(err));
                }
            }
            break;
        case WIFI_EVENT_STA_DISCONNECTED: {
            const wifi_event_sta_disconnected_t *ev = data;
            xEventGroupClearBits(s_events, CONNECTED_BIT);
            ESP_LOGW(TAG, "Disconnected (reason %d)", ev->reason);
            if (s_auto_reconnect) {
                schedule_reconnect();
            }
            break;
        }
        default:
            break;
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *ev = data;
        ESP_LOGI(TAG, "Connected, IP " IPSTR, IP2STR(&ev->ip_info.ip));
        s_reconnect_delay_ms = RECONNECT_MIN_MS;
        xEventGroupSetBits(s_events, CONNECTED_BIT);
    } else if (base == PROTOCOMM_TRANSPORT_BLE_EVENT) {
        if (id == PROTOCOMM_TRANSPORT_BLE_CONNECTED) {
            ESP_LOGI(TAG, "BLE client connected");
        } else if (id == PROTOCOMM_TRANSPORT_BLE_DISCONNECTED) {
            ESP_LOGI(TAG, "BLE client disconnected");
        }
    } else if (base == PROTOCOMM_SECURITY_SESSION_EVENT) {
        switch (id) {
        case PROTOCOMM_SECURITY_SESSION_SETUP_OK:
            ESP_LOGI(TAG, "Secure session established");
            break;
        case PROTOCOMM_SECURITY_SESSION_INVALID_SECURITY_PARAMS:
            ESP_LOGE(TAG, "Invalid security parameters from the app");
            break;
        case PROTOCOMM_SECURITY_SESSION_CREDENTIALS_MISMATCH:
            ESP_LOGE(TAG, "Wrong username or password entered in the app");
            break;
        default:
            break;
        }
    }
}

static esp_err_t nvs_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS needs erasing (%s)", esp_err_to_name(err));
        ESP_RETURN_ON_ERROR(nvs_flash_erase(), TAG, "nvs_flash_erase");
        err = nvs_flash_init();
    }
    return err;
}

static void print_qr(const char *name)
{
    /* The password is deliberately left out of the QR code and the log:
     * the app asks for it after scanning. */
    char payload[150];
    snprintf(payload, sizeof(payload),
             "{\"ver\":\"v1\",\"name\":\"%s\",\"username\":\"%s\",\"transport\":\"ble\"}",
             name, PROV_USERNAME);
    ESP_LOGI(TAG, "Scan this QR code with the ESP BLE Provisioning app:");
    esp_qrcode_config_t cfg = ESP_QRCODE_CONFIG_DEFAULT();
    esp_err_t err = esp_qrcode_generate(&cfg, payload);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "QR code generation failed: %s", esp_err_to_name(err));
    }
    ESP_LOGI(TAG, "Or open: https://espressif.github.io/esp-jumpstart/qrcode.html?data=%s", payload);
}

static esp_err_t start_provisioning(void)
{
    uint8_t mac[6];
    ESP_RETURN_ON_ERROR(esp_wifi_get_mac(WIFI_IF_STA, mac), TAG, "get mac");
    char name[24];
    snprintf(name, sizeof(name), "PROV_RCCAR_%02X%02X%02X", mac[3], mac[4], mac[5]);

    int verifier_len = 0;
    int ret = esp_srp_gen_salt_verifier(PROV_USERNAME, strlen(PROV_USERNAME),
                                        CONFIG_RC_PROV_PASSWORD, strlen(CONFIG_RC_PROV_PASSWORD),
                                        &s_salt, PROV_SALT_LEN, &s_verifier, &verifier_len);
    ESP_RETURN_ON_FALSE(ret == ESP_OK, ESP_FAIL, TAG, "SRP salt/verifier generation failed");
    s_sec2.salt = s_salt;
    s_sec2.salt_len = PROV_SALT_LEN;
    s_sec2.verifier = s_verifier;
    s_sec2.verifier_len = (uint16_t)verifier_len;

    /* Same 128-bit service UUID as the Espressif examples, which the app expects. */
    static uint8_t service_uuid[] = {
        0xb4, 0xdf, 0x5a, 0x1c, 0x3f, 0x6b, 0xf4, 0xbf,
        0xea, 0x4a, 0x82, 0x03, 0x04, 0x90, 0x1a, 0x02,
    };
    ESP_RETURN_ON_ERROR(network_prov_scheme_ble_set_service_uuid(service_uuid), TAG, "set uuid");

    ESP_LOGI(TAG, "Starting BLE provisioning as \"%s\" (username \"%s\")", name, PROV_USERNAME);
    esp_err_t err = network_prov_mgr_start_provisioning(NETWORK_PROV_SECURITY_2, &s_sec2, name, NULL);
    if (err != ESP_OK) {
        free_sec2_params();
        ESP_LOGE(TAG, "start provisioning: %s", esp_err_to_name(err));
        return err;
    }
    print_qr(name);
    return ESP_OK;
}

static void button_task(void *arg)
{
    const gpio_num_t pin = (gpio_num_t)CONFIG_RC_PROV_RESET_GPIO;
    uint32_t held_ms = 0;

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(BUTTON_POLL_MS));
        if (gpio_get_level(pin) == 0) {
            held_ms += BUTTON_POLL_MS;
            if (held_ms >= CONFIG_RC_PROV_RESET_HOLD_MS) {
                ESP_LOGW(TAG, "Re-provision button held for %d ms", CONFIG_RC_PROV_RESET_HOLD_MS);
                esp_err_t err = net_prov_reprovision();
                ESP_LOGE(TAG, "Re-provision failed: %s", esp_err_to_name(err));
                held_ms = 0;
            }
        } else {
            held_ms = 0;
        }
    }
}

static esp_err_t button_start(void)
{
    const gpio_config_t io = {
        .pin_bit_mask = 1ULL << CONFIG_RC_PROV_RESET_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&io), TAG, "button gpio");
    BaseType_t ok = xTaskCreate(button_task, "prov_button", 3072, NULL, 2, NULL);
    return ok == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t net_prov_start(void)
{
    ESP_RETURN_ON_FALSE(s_events == NULL, ESP_ERR_INVALID_STATE, TAG, "already started");
    s_events = xEventGroupCreate();
    ESP_RETURN_ON_FALSE(s_events, ESP_ERR_NO_MEM, TAG, "event group");

    ESP_RETURN_ON_ERROR(nvs_init(), TAG, "nvs init");
    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "netif init");
    ESP_RETURN_ON_ERROR(esp_event_loop_create_default(), TAG, "event loop");

    const esp_timer_create_args_t targs = {
        .callback = reconnect_timer_cb,
        .name = "wifi_reconnect",
    };
    ESP_RETURN_ON_ERROR(esp_timer_create(&targs, &s_reconnect_timer), TAG, "timer");

    ESP_RETURN_ON_ERROR(esp_event_handler_register(NETWORK_PROV_EVENT, ESP_EVENT_ANY_ID, event_handler, NULL), TAG, "reg");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(PROTOCOMM_TRANSPORT_BLE_EVENT, ESP_EVENT_ANY_ID, event_handler, NULL), TAG, "reg");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(PROTOCOMM_SECURITY_SESSION_EVENT, ESP_EVENT_ANY_ID, event_handler, NULL), TAG, "reg");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, event_handler, NULL), TAG, "reg");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, event_handler, NULL), TAG, "reg");

    esp_netif_t *netif = esp_netif_create_default_wifi_sta();
    ESP_RETURN_ON_FALSE(netif, ESP_FAIL, TAG, "create sta netif");
    ESP_RETURN_ON_ERROR(esp_netif_set_hostname(netif, CONFIG_RC_HOSTNAME), TAG, "hostname");

    wifi_init_config_t wcfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&wcfg), TAG, "wifi init");

    network_prov_mgr_config_t mcfg = {
        .scheme = network_prov_scheme_ble,
        .scheme_event_handler = NETWORK_PROV_SCHEME_BLE_EVENT_HANDLER_FREE_BTDM,
        .network_prov_wifi_conn_cfg = {
            .wifi_conn_attempts = CONFIG_RC_PROV_WIFI_ATTEMPTS,
        },
    };
    ESP_RETURN_ON_ERROR(network_prov_mgr_init(mcfg), TAG, "prov mgr init");

    bool provisioned = false;
    ESP_RETURN_ON_ERROR(network_prov_mgr_is_wifi_provisioned(&provisioned), TAG, "is provisioned");

    if (!provisioned) {
        ESP_RETURN_ON_ERROR(start_provisioning(), TAG, "provisioning");
    } else {
        ESP_LOGI(TAG, "Wi-Fi credentials found, connecting");
        /* Releases the manager and, through FREE_BTDM, the BLE memory. */
        ESP_RETURN_ON_ERROR(network_prov_mgr_deinit(), TAG, "prov mgr deinit");
        s_auto_reconnect = true;
        ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "set mode");
        ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "wifi start");
    }

    ESP_RETURN_ON_ERROR(button_start(), TAG, "button");
    return ESP_OK;
}

bool net_prov_wait_connected(TickType_t timeout)
{
    if (!s_events) {
        return false;
    }
    EventBits_t bits = xEventGroupWaitBits(s_events, CONNECTED_BIT, pdFALSE, pdTRUE, timeout);
    return (bits & CONNECTED_BIT) != 0;
}

bool net_prov_is_connected(void)
{
    return s_events && (xEventGroupGetBits(s_events) & CONNECTED_BIT);
}

esp_err_t net_prov_reprovision(void)
{
    ESP_LOGW(TAG, "Erasing Wi-Fi credentials and restarting into provisioning");
    s_auto_reconnect = false;
    esp_err_t err = network_prov_mgr_reset_wifi_provisioning();
    if (err != ESP_OK) {
        return err;
    }
    vTaskDelay(pdMS_TO_TICKS(200)); /* let the log drain */
    esp_restart();
    return ESP_OK; /* not reached */
}
