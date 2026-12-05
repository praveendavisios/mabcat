/*
 * Speaker + microphone for MabCat.
 *
 * The ES8311 (speaker) and ES7210 (2 mics) share one I2S bus, so both run at 16 kHz, 16-bit.
 *  - Playback: the server streams TTS as 16 kHz mono s16le; we buffer ~300 ms in PSRAM to absorb
 *    Wi-Fi jitter, then play it (duplicated to both I2S slots).
 *  - Capture: MIC1 and MIC2 are averaged to mono and delivered in 100 ms frames (1600 samples),
 *    the format the server expects (pcm_s16le, 16 kHz, mono).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MC_AUDIO_SAMPLE_RATE  16000
#define MC_MIC_FRAME_SAMPLES  1600   /* 100 ms */

typedef enum {
    MC_AUDIO_EV_PLAYBACK_STARTED,
    MC_AUDIO_EV_PLAYBACK_FINISHED,
} mc_audio_event_t;

/* Called from audio tasks: keep short (post to a queue). */
typedef void (*mc_audio_event_cb_t)(mc_audio_event_t ev, uint32_t stream_id, void *ctx);
typedef void (*mc_mic_frame_cb_t)(const int16_t *mono, size_t samples, void *ctx);

esp_err_t mc_audio_init(int volume, int mic_gain_db, mc_audio_event_cb_t ev_cb, mc_mic_frame_cb_t mic_cb, void *ctx);

void mc_audio_set_volume(int volume);

/* --- playback (TTS) --- */
void mc_audio_play_begin(uint32_t stream_id, int sample_rate);
/* Add PCM for a stream. Frames for any other stream id are ignored. May block briefly when the buffer is full. */
void mc_audio_play_push(uint32_t stream_id, const uint8_t *pcm, size_t len);
/* No more data will come for this stream: play what is buffered, then report FINISHED. */
void mc_audio_play_end(uint32_t stream_id);
/* Stop now and throw away buffered audio (barge-in / touch interrupt). */
void mc_audio_play_stop(void);
bool mc_audio_playing(void);

/* --- capture --- */
/* When on, every 100 ms frame is passed to mic_cb. When off, audio is read and discarded. */
void mc_audio_mic_stream(bool on);
/* Recent microphone peak level, 0-100 (for a level meter). */
int mc_audio_mic_level(void);

#ifdef __cplusplus
}
#endif
