#include "mc_ws.h"

#include <stdio.h>
#include <string.h>
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_websocket_client.h"
#include "freertos/FreeRTOS.h"

static const char *TAG = "mc_ws";

#define WS_OP_CONT   0x0
#define WS_OP_TEXT   0x1
#define WS_OP_BINARY 0x2
#define WS_OP_CLOSE  0x8
#define WS_OP_PING   0x9
#define WS_OP_PONG   0xA

#define RX_BUF_CAP (64 * 1024) /* largest message we accept (JSON with sources, TTS frames are ~4 KB) */

static esp_websocket_client_handle_t s_client;
static mc_ws_callbacks_t s_cb;
static volatile bool s_open;
static char s_uri[192];
static char s_user_agent[48];

/* reassembly of messages that arrive in several pieces */
static uint8_t *s_rx;
static size_t s_rx_len;
static uint8_t s_rx_type;
static bool s_rx_drop;
static int s_close_code;

static void deliver(uint8_t type, const uint8_t *data, size_t len)
{
    if (type == WS_OP_TEXT && s_cb.on_text) {
        s_cb.on_text(s_cb.ctx, (const char *)data, len);
    } else if (type == WS_OP_BINARY && s_cb.on_binary) {
        s_cb.on_binary(s_cb.ctx, data, len);
    }
}

static void handle_data(const esp_websocket_event_data_t *d)
{
    uint8_t op = d->op_code;
    if (op == WS_OP_PING || op == WS_OP_PONG) {
        return;
    }
    if (op == WS_OP_CLOSE) {
        if (d->data_len >= 2) {
            const uint8_t *p = (const uint8_t *)d->data_ptr;
            s_close_code = (p[0] << 8) | p[1];
        }
        return;
    }
    bool first_piece = d->payload_offset == 0;
    bool last_piece = d->payload_offset + d->data_len >= d->payload_len;

    /* Fast path: a whole unfragmented message in one event (normal for TTS frames). */
    if (first_piece && last_piece && d->fin && op != WS_OP_CONT && s_rx_len == 0) {
        deliver(op, (const uint8_t *)d->data_ptr, (size_t)d->data_len);
        return;
    }
    if (first_piece && op != WS_OP_CONT) {
        s_rx_type = op;
        s_rx_len = 0;
        s_rx_drop = false;
    }
    if (!s_rx_drop) {
        if (s_rx_len + (size_t)d->data_len > RX_BUF_CAP) {
            ESP_LOGW(TAG, "message larger than %d bytes dropped", RX_BUF_CAP);
            s_rx_drop = true;
        } else {
            memcpy(s_rx + s_rx_len, d->data_ptr, d->data_len);
            s_rx_len += d->data_len;
        }
    }
    if (last_piece && d->fin) {
        if (!s_rx_drop) {
            deliver(s_rx_type, s_rx, s_rx_len);
        }
        s_rx_len = 0;
        s_rx_drop = false;
    }
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *event_data)
{
    (void)arg;
    (void)base;
    const esp_websocket_event_data_t *d = event_data;
    switch (id) {
    case WEBSOCKET_EVENT_CONNECTED:
        ESP_LOGI(TAG, "connected to %s", s_uri);
        s_open = true;
        s_close_code = 0;
        s_rx_len = 0;
        if (s_cb.on_open) {
            s_cb.on_open(s_cb.ctx);
        }
        break;
    case WEBSOCKET_EVENT_DISCONNECTED:
    case WEBSOCKET_EVENT_CLOSED: {
        int code = d && d->close_status_code ? d->close_status_code : s_close_code;
        if (s_open) {
            ESP_LOGW(TAG, "connection closed (code %d)", code);
            s_open = false;
            if (s_cb.on_close) {
                s_cb.on_close(s_cb.ctx, code);
            }
        }
        break;
    }
    case WEBSOCKET_EVENT_DATA:
        handle_data(d);
        break;
    case WEBSOCKET_EVENT_ERROR:
        ESP_LOGW(TAG, "connection error (is the server running and reachable at %s?)", s_uri);
        break;
    default:
        break;
    }
}

esp_err_t mc_ws_start(const mc_config_t *cfg, const mc_ws_callbacks_t *cb)
{
    s_cb = *cb;
    if (!s_rx) {
        s_rx = heap_caps_malloc(RX_BUF_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_rx) {
            return ESP_ERR_NO_MEM;
        }
    }
    snprintf(s_uri, sizeof(s_uri), "%s://%s:%u/ws/mabcat/%s", cfg->server_tls ? "wss" : "ws", cfg->server_host,
             cfg->server_port, cfg->device_id);
    snprintf(s_user_agent, sizeof(s_user_agent), "MabCat/%s", esp_app_get_description()->version);

    esp_websocket_client_config_t wc = {
        .uri = s_uri,
        .user_agent = s_user_agent,
        .buffer_size = 8192,           /* a whole 4 KB TTS frame fits in one event */
        .task_stack = 6144,
        .task_prio = 6,
        .reconnect_timeout_ms = 3000,
        .network_timeout_ms = 10000,
        .ping_interval_sec = 10,
        .pingpong_timeout_sec = 25,   /* no pong for 25 s: drop and reconnect */
        .enable_close_reconnect = true,
    };
    if (cfg->server_tls) {
        wc.crt_bundle_attach = esp_crt_bundle_attach;
    }
    s_client = esp_websocket_client_init(&wc);
    if (!s_client) {
        return ESP_FAIL;
    }
    esp_websocket_register_events(s_client, WEBSOCKET_EVENT_ANY, on_event, NULL);
    ESP_LOGI(TAG, "connecting to %s", s_uri);
    return esp_websocket_client_start(s_client);
}

bool mc_ws_connected(void)
{
    return s_open && s_client && esp_websocket_client_is_connected(s_client);
}

int mc_ws_send_text(const char *text, int timeout_ms)
{
    if (!mc_ws_connected()) {
        return -1;
    }
    return esp_websocket_client_send_text(s_client, text, (int)strlen(text), pdMS_TO_TICKS(timeout_ms));
}

int mc_ws_send_bin(const uint8_t *data, size_t len, int timeout_ms)
{
    if (!mc_ws_connected()) {
        return -1;
    }
    return esp_websocket_client_send_bin(s_client, (const char *)data, (int)len, pdMS_TO_TICKS(timeout_ms));
}

void mc_ws_set_reconnect_delay_ms(int ms)
{
    if (s_client) {
        esp_websocket_client_set_reconnect_timeout(s_client, ms);
    }
}

void mc_ws_force_reconnect(void)
{
    if (!s_client) {
        return;
    }
    ESP_LOGW(TAG, "forcing reconnect");
    esp_websocket_client_stop(s_client); /* must not be called from the WebSocket task itself */
    if (s_open) {
        s_open = false;
        if (s_cb.on_close) {
            s_cb.on_close(s_cb.ctx, 0);
        }
    }
    esp_websocket_client_start(s_client);
}
