# Board drivers (vendored from Waveshare)

These components are copied from Waveshare's official examples for the
ESP32-S3-Touch-LCD-4.3C:

* Source: https://github.com/waveshareteam/ESP32-S3-Touch-LCD-4.3C
  (`examples/esp-idf/12_lvgl_transplant/components/`, commit `d3ad4603483d41fe08b2227ba57ebb3cb6b1e027`)
* Licence: Apache License 2.0 — see `LICENSE-waveshare`. Copyright Waveshare team.

| Component | What it does | Changed for MabCat? |
|---|---|---|
| `i2c` | Shared I2C bus (SDA GPIO8, SCL GPIO9, 400 kHz) | no |
| `gpio` | GPIO helpers | no |
| `io_extension` | IO expander at 0x24: touch reset, backlight, speaker amp, SD | no |
| `rgb_lcd_port` | 800×480 RGB LCD panel driver | no |
| `touch` | GT911 touch controller | no |
| `lvgl_port` | LVGL 9.2 display/touch glue and LVGL task | no (the bundled LVGL source tree was not copied; LVGL 9.2.0 comes from the component registry) |
| `speaker_microphone` | I2S bus + ES8311 (speaker) + ES7210 (mics) via esp_codec_dev | `codec_dev.c/.h` (SD-card file player) removed with its two dependencies; `CMakeLists.txt` trimmed; one prototype added to the header |

Pins and behaviour are exactly Waveshare's. Do not copy pin numbers from other boards.
If Waveshare publishes driver fixes, update these files from the same folder.
