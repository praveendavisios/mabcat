/*
 * MabCat application: connects Wi-Fi -> server, authenticates, runs the teaching session
 * and turns server messages into face, captions, quiz buttons and audio.
 * Protocol: aivideo repo, docs/mabcat/WEBSOCKET_PROTOCOL.md (mirrors esp32-firmware/device_simulator.py).
 */
#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Call after the display + LVGL are running. Starts UI, audio, console, Wi-Fi and the app task. */
esp_err_t mc_app_start(void);

#ifdef __cplusplus
}
#endif
