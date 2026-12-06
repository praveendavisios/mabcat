/*
 * MabCat firmware entry point (Waveshare ESP32-S3-Touch-LCD-4.3C).
 * Board bring-up follows Waveshare's 12_lvgl_transplant example, in the same order.
 */
#include "esp_app_desc.h"
#include "esp_log.h"
#include "gt911.h"
#include "io_extension.h"
#include "lvgl_port.h"
#include "mc_app.h"
#include "mc_config.h"
#include "nvs_flash.h"
#include "rgb_lcd_port.h"

static const char *TAG = "mabcat";

static void nvs_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS partition was reset (%s)", esp_err_to_name(err));
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
}

void app_main(void)
{
    ESP_LOGI(TAG, "MabCat firmware %s", esp_app_get_description()->version);

    nvs_init();
    mc_config_load();

    DEV_I2C_Init();       /* I2C bus: GPIO8 SDA, GPIO9 SCL */
    IO_EXTENSION_Init();  /* CH32V003 IO expander at 0x24: touch reset, backlight, speaker amp */
    waveshare_rgb_lcd_bl_off();

    esp_lcd_touch_handle_t tp = touch_gt911_init(DEV_I2C_Get_Bus_Device());
    esp_lcd_panel_handle_t panel = waveshare_esp32_s3_rgb_lcd_init();
    ESP_ERROR_CHECK(lvgl_port_init(panel, tp));

    /* Never restart in a loop with a dark screen: if something fails, the screen and the log say what. */
    esp_err_t err = mc_app_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "start failed (%s): see the lines above", esp_err_to_name(err));
    }

    waveshare_rgb_lcd_bl_on();
}
