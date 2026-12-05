# MabCat: codec_dev.c (file player) and its esp-audio-player / esp-file-iterator
# dependencies were removed; MabCat streams PCM itself (see main/mc_audio.c).
idf_component_register(SRCS "speaker_microphone.c"
                        INCLUDE_DIRS "."
                        REQUIRES esp_driver_i2s gpio i2c io_extension esp_codec_dev
                    )
