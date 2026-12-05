/*
 * WebSocket link to the MabixAI server: ws[s]://<host>:<port>/ws/mabcat/<device_id>
 * Reassembles fragmented messages and hands complete text / binary messages to callbacks.
 * Reconnects by itself; the app re-authenticates on every on_open.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "mc_config.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void (*on_open)(void *ctx);
    void (*on_close)(void *ctx, int close_code);                     /* close_code 0 if unknown */
    void (*on_text)(void *ctx, const char *text, size_t len);        /* not NUL-terminated */
    void (*on_binary)(void *ctx, const uint8_t *data, size_t len);
    void *ctx;
} mc_ws_callbacks_t;

/* Callbacks run in the WebSocket task: keep them short (copy and post to your own queue). */
esp_err_t mc_ws_start(const mc_config_t *cfg, const mc_ws_callbacks_t *cb);

bool mc_ws_connected(void);

/* Send a text message. Returns bytes sent or -1. Thread-safe. */
int mc_ws_send_text(const char *text, int timeout_ms);

/* Send a binary message. Returns bytes sent or -1. Thread-safe. */
int mc_ws_send_bin(const uint8_t *data, size_t len, int timeout_ms);

/* Change how long to wait before reconnecting (e.g. longer after an auth failure). */
void mc_ws_set_reconnect_delay_ms(int ms);

/* Drop the current connection so it reconnects (used when heartbeats stop). */
void mc_ws_force_reconnect(void);

#ifdef __cplusplus
}
#endif
