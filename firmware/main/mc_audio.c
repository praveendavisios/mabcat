#include "mc_audio.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "esp_codec_dev.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "speaker_microphone.h" /* Waveshare: speaker_init(), microphone_init() */

static const char *TAG = "mc_audio";

#define PLAY_BUF_BYTES   (1024 * 1024)                                /* ~32 s of 16 kHz mono in PSRAM */
#define PREBUFFER_BYTES  (MC_AUDIO_SAMPLE_RATE * 2 * 300 / 1000)     /* 300 ms jitter buffer */
#define CHUNK_SAMPLES    320                                          /* 20 ms */
#define PUSH_CHUNK_BYTES 1024
#define MIC_QUEUE_LEN    8                                            /* 800 ms of frames */
/* frames in the queue + one being sent + one being filled */
#define MIC_SLOTS        (MIC_QUEUE_LEN + 2)
/* voice barge-in */
#define BARGE_MIN_RMS    900      /* about -31 dBFS: quieter than this is never the child talking over her */
#define BARGE_RATIO      2.5f     /* mic must be this many times louder than her learned echo */
#define BARGE_FRAMES     3        /* for 300 ms */
#define BARGE_LEARN      5        /* first 500 ms of her speech: only learn the echo */
#define BARGE_HOLD_US    1500000  /* keep the loud frames this long for the mic stream */

static esp_codec_dev_handle_t s_play;
static esp_codec_dev_handle_t s_rec;
static mc_audio_event_cb_t s_ev_cb;
static mc_mic_frame_cb_t s_mic_cb;
static void *s_ctx;

/* playback state */
static StreamBufferHandle_t s_sb;
static StaticStreamBuffer_t s_sb_struct;
static TaskHandle_t s_play_task;
static volatile uint32_t s_stream;        /* stream currently accepted (0 = none) */
static volatile bool s_stream_ended;
static volatile uint32_t s_flush_gen;     /* bumped by mc_audio_play_stop() */
static volatile uint32_t s_flush_done;    /* last generation the playback task has flushed */
static volatile bool s_playing;

/* capture state */
static volatile bool s_mic_on;
static volatile int s_mic_level;
static QueueHandle_t s_mic_q;
static StaticQueue_t s_mic_q_struct;
static int16_t *s_mic_slots;              /* MIC_SLOTS frames, PSRAM */
static uint32_t s_mic_slot_next;
static uint32_t s_mic_dropped;

/* voice barge-in */
static volatile bool s_barge_on;
static volatile int s_play_rms;           /* level of what is playing (peak-hold, 0-32767) */
static int16_t *volatile s_held[BARGE_FRAMES];
static volatile int s_held_n;
static volatile int64_t s_held_at_us;

static void emit(mc_audio_event_t ev, uint32_t sid)
{
    if (s_ev_cb) {
        s_ev_cb(ev, sid, s_ctx);
    }
}

/* ------------------------------------------------------------------ playback */

static void drain_buffer(void)
{
    uint8_t scratch[512];
    while (xStreamBufferReceive(s_sb, scratch, sizeof(scratch), 0) > 0) {
    }
}

static void play_task(void *arg)
{
    (void)arg;
    int16_t *mono = heap_caps_malloc(CHUNK_SAMPLES * sizeof(int16_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    int16_t *stereo = heap_caps_malloc(CHUNK_SAMPLES * 2 * sizeof(int16_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    assert(mono && stereo);
    uint32_t playing_stream = 0;
    size_t carry = 0; /* odd byte left over from a short read */

    for (;;) {
        if (!s_playing) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(50));
        }
        if (s_flush_done != s_flush_gen) {
            uint32_t gen = s_flush_gen;
            drain_buffer();
            vTaskDelay(pdMS_TO_TICKS(30)); /* a frame may still be in flight from the network task */
            drain_buffer();
            carry = 0;
            s_play_rms = 0;
            s_flush_done = gen;
            if (s_playing) {
                s_playing = false;
                emit(MC_AUDIO_EV_PLAYBACK_FINISHED, playing_stream);
            }
            continue;
        }
        size_t avail = xStreamBufferBytesAvailable(s_sb);
        if (!s_playing) {
            if (s_stream && (avail >= PREBUFFER_BYTES || (s_stream_ended && avail > 0))) {
                s_playing = true;
                playing_stream = s_stream;
                emit(MC_AUDIO_EV_PLAYBACK_STARTED, playing_stream);
            } else if (s_stream && s_stream_ended && avail == 0) {
                /* stream ended without any audio (e.g. TTS error) */
                uint32_t sid = s_stream;
                s_stream = 0;
                emit(MC_AUDIO_EV_PLAYBACK_FINISHED, sid);
                continue;
            } else {
                continue;
            }
        }
        uint8_t *dst = (uint8_t *)mono + carry;
        size_t n = xStreamBufferReceive(s_sb, dst, CHUNK_SAMPLES * 2 - carry, pdMS_TO_TICKS(20)) + carry;
        size_t samples = n / 2;
        carry = n % 2;
        if (samples > 0) {
            int64_t acc = 0;
            for (size_t i = 0; i < samples; i++) {
                stereo[2 * i] = mono[i];
                stereo[2 * i + 1] = mono[i];
                acc += (int32_t)mono[i] * mono[i];
            }
            int rms = (int)sqrtf((float)acc / (float)samples);
            int held = s_play_rms * 7 / 8; /* falls ~1 dB per 20 ms: covers the echo's delay and tail */
            s_play_rms = rms > held ? rms : held;
            if (carry) {
                ((uint8_t *)mono)[0] = ((uint8_t *)mono)[n - 1];
            }
            esp_codec_dev_write(s_play, stereo, (int)(samples * 2 * sizeof(int16_t)));
        } else if (s_stream_ended && xStreamBufferBytesAvailable(s_sb) == 0) {
            s_play_rms = 0;
            s_playing = false;
            if (s_stream == playing_stream) {
                s_stream = 0;
            }
            emit(MC_AUDIO_EV_PLAYBACK_FINISHED, playing_stream);
        } else {
            s_play_rms = s_play_rms * 7 / 8; /* network underrun: the I2S driver outputs silence */
        }
    }
}

void mc_audio_play_begin(uint32_t stream_id, int sample_rate)
{
    if (sample_rate != MC_AUDIO_SAMPLE_RATE) {
        ESP_LOGW(TAG, "TTS at %d Hz but codec runs at %d Hz; request tts_sample_rate=16000", sample_rate,
                 MC_AUDIO_SAMPLE_RATE);
    }
    if (s_playing || s_stream) {
        mc_audio_play_stop();
    }
    /* wait (briefly) until a previous stop has been applied, so new audio is not flushed with it */
    for (int i = 0; i < 20 && s_flush_done != s_flush_gen; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    s_stream_ended = false;
    s_stream = stream_id;
    xTaskNotifyGive(s_play_task);
}

void mc_audio_play_push(uint32_t stream_id, const uint8_t *pcm, size_t len)
{
    size_t off = 0;
    int stalls = 0;
    while (off < len && stream_id == s_stream && s_flush_done == s_flush_gen) {
        size_t n = len - off > PUSH_CHUNK_BYTES ? PUSH_CHUNK_BYTES : len - off;
        size_t sent = xStreamBufferSend(s_sb, pcm + off, n, pdMS_TO_TICKS(100));
        off += sent;
        if (sent == 0 && ++stalls > 20) { /* buffer full for 2 s: give up on this frame */
            ESP_LOGW(TAG, "playback buffer full, dropping audio");
            break;
        }
    }
    if (!s_playing) {
        xTaskNotifyGive(s_play_task);
    }
}

void mc_audio_play_end(uint32_t stream_id)
{
    if (stream_id == s_stream) {
        s_stream_ended = true;
        xTaskNotifyGive(s_play_task);
    }
}

void mc_audio_play_stop(void)
{
    s_stream = 0;
    s_stream_ended = true;
    s_flush_gen++;
    xTaskNotifyGive(s_play_task);
}

bool mc_audio_playing(void)
{
    return s_playing;
}

void mc_audio_set_volume(int volume)
{
    if (s_play) {
        esp_codec_dev_set_out_vol(s_play, volume);
    }
}

/* ------------------------------------------------------------------ capture */

static void mic_task(void *arg)
{
    (void)arg;
    int16_t *stereo = heap_caps_malloc(CHUNK_SAMPLES * 2 * sizeof(int16_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    assert(stereo);
    int filled = 0;
    int16_t *frame = s_mic_slots;
    int peak = 0;
    int64_t acc = 0;
    float echo_k = 1.0f; /* her echo at the mic / her playback level, learned while she talks alone */
    int loud = 0, spoken = 0;
    for (;;) {
        if (esp_codec_dev_read(s_rec, stereo, CHUNK_SAMPLES * 2 * sizeof(int16_t)) != ESP_CODEC_DEV_OK) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        for (int i = 0; i < CHUNK_SAMPLES; i++) {
            int v = ((int)stereo[2 * i] + (int)stereo[2 * i + 1]) / 2; /* MIC1 + MIC2 -> mono */
            frame[filled + i] = (int16_t)v;
            int a = abs(v);
            if (a > peak) {
                peak = a;
            }
            acc += (int64_t)v * v;
        }
        filled += CHUNK_SAMPLES;
        if (filled < MC_MIC_FRAME_SAMPLES) {
            continue;
        }
        s_mic_level = peak * 100 / 32768;
        int rms = (int)sqrtf((float)acc / MC_MIC_FRAME_SAMPLES);
        peak = 0;
        acc = 0;
        filled = 0;
        bool keep = false;
        if (s_barge_on && s_playing && !s_mic_on) {
            int out = s_play_rms;
            float threshold = fmaxf(BARGE_MIN_RMS, BARGE_RATIO * echo_k * (float)out);
            if (++spoken > BARGE_LEARN && rms > threshold) {
                s_held[loud] = frame; /* keep it: the start of the child's words */
                keep = true;
                if (++loud >= BARGE_FRAMES) {
                    s_held_n = loud;
                    s_held_at_us = esp_timer_get_time();
                    loud = 0;
                    spoken = 0;
                    emit(MC_AUDIO_EV_BARGE_IN, s_stream);
                }
            } else {
                loud = 0;
                if (out > 300) {
                    echo_k = fminf(20.0f, fmaxf(0.05f, 0.8f * echo_k + 0.2f * (float)rms / (float)out));
                }
            }
        } else {
            loud = 0;
            spoken = 0;
        }
        if (s_mic_on) {
            if (xQueueSend(s_mic_q, &frame, 0) == pdTRUE) {
                keep = true;
            } else {
                s_mic_dropped++; /* sender is behind (slow network): drop this frame */
            }
        }
        if (keep) { /* the next frame goes into a fresh slot */
            s_mic_slot_next = (s_mic_slot_next + 1) % MIC_SLOTS;
        }
        frame = s_mic_slots + s_mic_slot_next * MC_MIC_FRAME_SAMPLES;
    }
}

/* Sends frames from the queue, so a slow network never stalls I2S capture. */
static void mic_tx_task(void *arg)
{
    (void)arg;
    int16_t *frame;
    for (;;) {
        if (xQueueReceive(s_mic_q, &frame, portMAX_DELAY) == pdTRUE && s_mic_on && s_mic_cb) {
            s_mic_cb(frame, MC_MIC_FRAME_SAMPLES, s_ctx);
        }
    }
}

void mc_audio_mic_stream(bool on)
{
    if (s_mic_on && !on && s_mic_dropped) {
        ESP_LOGW(TAG, "%lu microphone frames dropped (network too slow)", (unsigned long)s_mic_dropped);
        s_mic_dropped = 0;
    }
    if (on && !s_mic_on && s_held_n > 0 && esp_timer_get_time() - s_held_at_us < BARGE_HOLD_US) {
        /* the child's first words, heard while Mab Cat was still talking (in the order they came) */
        for (int i = 0; i < s_held_n && i < BARGE_FRAMES; i++) {
            int16_t *f = s_held[i];
            xQueueSend(s_mic_q, &f, 0);
        }
    }
    s_held_n = 0;
    s_mic_on = on;
    if (!on) {
        xQueueReset(s_mic_q);
    }
}

void mc_audio_barge_in(bool on)
{
    s_barge_on = on;
}

int mc_audio_mic_level(void)
{
    return s_mic_level;
}

/* ------------------------------------------------------------------ init */

esp_err_t mc_audio_init(int volume, int mic_gain_db, mc_audio_event_cb_t ev_cb, mc_mic_frame_cb_t mic_cb, void *ctx)
{
    s_ev_cb = ev_cb;
    s_mic_cb = mic_cb;
    s_ctx = ctx;

    s_play = speaker_init();     /* also switches the speaker amplifier on (IO expander IO3) */
    s_rec = microphone_init();
    if (!s_play || !s_rec) {
        ESP_LOGE(TAG, "codec init failed");
        return ESP_FAIL;
    }
    esp_codec_dev_sample_info_t fs = {
        .bits_per_sample = 16,
        .channel = 2,
        .sample_rate = MC_AUDIO_SAMPLE_RATE,
    };
    if (esp_codec_dev_open(s_play, &fs) != ESP_CODEC_DEV_OK || esp_codec_dev_open(s_rec, &fs) != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "codec open failed");
        return ESP_FAIL;
    }
    esp_codec_dev_set_out_vol(s_play, volume);
    esp_codec_dev_set_in_gain(s_rec, (float)mic_gain_db);

    uint8_t *sb_storage = heap_caps_malloc(PLAY_BUF_BYTES + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_mic_slots = heap_caps_malloc(MIC_SLOTS * MC_MIC_FRAME_SAMPLES * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t *q_storage = heap_caps_malloc(MIC_QUEUE_LEN * sizeof(int16_t *), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!sb_storage || !s_mic_slots || !q_storage) {
        return ESP_ERR_NO_MEM;
    }
    s_sb = xStreamBufferCreateStatic(PLAY_BUF_BYTES, 1, sb_storage, &s_sb_struct);
    s_mic_q = xQueueCreateStatic(MIC_QUEUE_LEN, sizeof(int16_t *), q_storage, &s_mic_q_struct);

    /* LVGL runs on core 1; keep audio on core 0 with Wi-Fi. */
    xTaskCreatePinnedToCore(play_task, "mc_play", 4096, NULL, 7, &s_play_task, 0);
    xTaskCreatePinnedToCore(mic_task, "mc_mic", 4096, NULL, 6, NULL, 0);
    xTaskCreatePinnedToCore(mic_tx_task, "mc_mic_tx", 4096, NULL, 5, NULL, 0);
    ESP_LOGI(TAG, "audio ready: 16 kHz, volume %d, mic gain %d dB", volume, mic_gain_db);
    return ESP_OK;
}
