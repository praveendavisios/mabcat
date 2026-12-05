/* Wi-Fi station with automatic reconnect (1, 2, 4 ... 30 s backoff). 2.4 GHz networks only. */
#pragma once

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Called from the Wi-Fi event task. ip is "a.b.c.d" when connected, NULL when not. */
typedef void (*mc_wifi_cb_t)(bool connected, const char *ip, void *ctx);

esp_err_t mc_wifi_start(const char *ssid, const char *password, mc_wifi_cb_t cb, void *ctx);

bool mc_wifi_connected(void);

/* Signal strength in dBm, or 0 when not connected. */
int mc_wifi_rssi(void);

#ifdef __cplusplus
}
#endif
