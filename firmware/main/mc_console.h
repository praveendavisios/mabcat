/*
 * Setup console on the USB serial port (the same port idf.py monitor uses).
 *   mabcat> wifi "My WiFi" mypassword
 *   mabcat> server 192.168.1.20 8000
 *   mabcat> device mabcat-001 mcd_xxxxxxxx
 *   mabcat> reboot
 * Type `help` for every command.
 */
#pragma once

#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void (*on_volume)(int volume);                 /* apply a new speaker volume now (optional) */
    void (*status)(char *buf, size_t size);        /* one-paragraph runtime status for `status` (optional) */
} mc_console_hooks_t;

esp_err_t mc_console_start(const mc_console_hooks_t *hooks);

#ifdef __cplusplus
}
#endif
