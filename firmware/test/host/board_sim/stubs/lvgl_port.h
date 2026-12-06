/* Host stand-in for the Waveshare LVGL port: one thread, so the lock does nothing. */
#pragma once
#include <stdbool.h>
#include "lvgl.h"
static inline bool lvgl_port_lock(int timeout_ms)
{
    (void)timeout_ms;
    return true;
}
static inline void lvgl_port_unlock(void) {}
