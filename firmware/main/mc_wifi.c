#include "mc_wifi.h"

#include <stdio.h>
#include <string.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"

static const char *TAG = "mc_wifi";

static mc_wifi_cb_t s_cb;
static void *s_ctx;
static volatile bool s_connected;
static int s_backoff_s = 1;
static esp_timer_handle_t s_retry_timer;

static void retry_cb(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "reconnecting...");
    esp_wifi_connect();
}

static const char *reason_text(uint8_t reason)
{
    switch (reason) {
    case WIFI_REASON_NO_AP_FOUND:
        return "network not found (is it 2.4 GHz?)";
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
        return "wrong password?";
    default:
        return "disconnected";
    }
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *d = data;
        bool was = s_connected;
        s_connected = false;
        ESP_LOGW(TAG, "Wi-Fi: %s (reason %d), retry in %d s", reason_text(d->reason), d->reason, s_backoff_s);
        if (was && s_cb) {
            s_cb(false, NULL, s_ctx);
        }
        esp_timer_stop(s_retry_timer);
        esp_timer_start_once(s_retry_timer, (uint64_t)s_backoff_s * 1000000ULL);
        s_backoff_s = s_backoff_s >= 16 ? 30 : s_backoff_s * 2;
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = data;
        char ip[16];
        snprintf(ip, sizeof(ip), IPSTR, IP2STR(&e->ip_info.ip));
        ESP_LOGI(TAG, "Wi-Fi connected, IP %s", ip);
        s_connected = true;
        s_backoff_s = 1;
        if (s_cb) {
            s_cb(true, ip, s_ctx);
        }
    }
}

esp_err_t mc_wifi_start(const char *ssid, const char *password, mc_wifi_cb_t cb, void *ctx)
{
    s_cb = cb;
    s_ctx = ctx;

    ESP_ERROR_CHECK(esp_netif_init());
    esp_err_t err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    esp_netif_t *netif = esp_netif_create_default_wifi_sta();
    esp_netif_set_hostname(netif, "mabcat");

    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL));

    const esp_timer_create_args_t targs = {.callback = retry_cb, .name = "wifi_retry"};
    ESP_ERROR_CHECK(esp_timer_create(&targs, &s_retry_timer));

    wifi_config_t wc = {0};
    /* a 32-byte SSID / 64-char key fills the field with no NUL, which the Wi-Fi driver accepts */
    memcpy(wc.sta.ssid, ssid, strnlen(ssid, sizeof(wc.sta.ssid)));
    memcpy(wc.sta.password, password, strnlen(password, sizeof(wc.sta.password)));
    wc.sta.threshold.authmode = password[0] ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
    wc.sta.pmf_cfg.capable = true;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
    ESP_ERROR_CHECK(esp_wifi_start());
    /* Audio streams both ways: power save adds 100+ ms of latency to incoming packets. */
    esp_wifi_set_ps(WIFI_PS_NONE);
    ESP_LOGI(TAG, "connecting to \"%s\"", ssid);
    return ESP_OK;
}

bool mc_wifi_connected(void)
{
    return s_connected;
}

int mc_wifi_rssi(void)
{
    wifi_ap_record_t ap;
    if (!s_connected || esp_wifi_sta_get_ap_info(&ap) != ESP_OK) {
        return 0;
    }
    return ap.rssi;
}
