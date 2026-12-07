/*
 * Robot settings, stored in NVS (flash) under the "mabcat" namespace.
 * Set them from the USB serial console (see mc_console.c / firmware/README.md).
 * Nothing secret is compiled into the firmware.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MC_LISTEN_OFF = 0,      /* tap Mab Cat to talk */
    MC_LISTEN_QUESTION = 1, /* listen after Mab Cat asks a question */
    MC_LISTEN_ALWAYS = 2,   /* hands-free: listen after every reply, also on the board (default) */
} mc_listen_mode_t;

typedef struct {
    char wifi_ssid[33];
    char wifi_pass[65];
    char server_host[64];      /* LAN IP or host name of the MabixAI server (never 127.0.0.1) */
    uint16_t server_port;      /* 8000 by default */
    bool server_tls;           /* false: ws://  true: wss:// */
    char device_id[48];        /* from the dashboard's Robot devices page, e.g. mabcat-001 */
    char device_token[128];    /* mcd_... shown once when the device is registered */
    char student_id[48];       /* optional: empty = use the student linked to the device */
    char language[12];         /* "auto" or a code such as en, ml, hi, ta, kn, te, ml-en */
    uint8_t volume;            /* speaker volume 0-100 */
    uint8_t mic_gain_db;       /* ES7210 input gain, 0-37 dB */
    uint8_t listen_mode;       /* mc_listen_mode_t: when the microphone opens by itself */
    bool barge_in;             /* the child's voice stops Mab Cat (touch always does); off by default */
} mc_config_t;

/* Load from NVS (missing keys keep their defaults). Call once after nvs_flash_init(). */
esp_err_t mc_config_load(void);

/* Save the current settings to NVS. */
esp_err_t mc_config_save(void);

/* Erase all saved settings (factory reset of MabCat settings only). */
esp_err_t mc_config_erase(void);

/* The live settings. Changed by the console, read by the app at start-up. */
mc_config_t *mc_config(void);

/* True when Wi-Fi, server and device credentials are all set. *missing names the first gap. */
bool mc_config_is_complete(const char **missing);

#ifdef __cplusplus
}
#endif
