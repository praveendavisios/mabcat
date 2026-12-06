idf_component_register(
    SRCS "app_main.c"
         "mc_aec.c"
         "mc_app.c"
         "mc_audio.c"
         "mc_board.c"
         "mc_config.c"
         "mc_console.c"
         "mc_face.c"
         "mc_lesson.c"
         "mc_proto.c"
         "mc_ui.c"
         "mc_wifi.c"
         "mc_ws.c"
    INCLUDE_DIRS "."
    REQUIRES lvgl
    PRIV_REQUIRES nvs_flash esp_wifi esp_netif esp_event esp_timer console json mbedtls esp_app_format
                  esp_websocket_client esp_codec_dev
                  i2c io_extension rgb_lcd_port touch lvgl_port speaker_microphone
)
