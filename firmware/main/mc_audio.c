#include "mc_audio.h"
#include "mc_aec.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "esp_codec_dev.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "speaker_microphone.h" /* Waveshare: speaker_init(), microphone_init() */

static const char *TAG = "mc_audio";

#define PLAY_BUF_BYTES   (1024 * 1024)                                /* ~32 s of 16 kHz mono in PSRAM */
#define PREBUFFER_BYTES  (MC_AUDIO_SAMPLE_RATE * 2 * 300 / 1000)     /* 300 ms jitter buffer */
#define REBUFFER_BYTES   (MC_AUDIO_SAMPLE_RATE * 2 * 150 / 1000)     /* ran dry mid-reply: wait for 150 ms */
#define CHUNK_SAMPLES    320                                          /* 20 ms */
#define PUSH_CHUNK_BYTES 1024
#define MIC_QUEUE_LEN    8                                            /* 800 ms of frames */
#define HELD_MAX         5                                            /* frames kept while the stream is off */
/* frames in the queue + one being sent + one being filled, and the frames kept while the stream is off */
#define MIC_SLOTS        (MIC_QUEUE_LEN + 2 + HELD_MAX)
#define HELD_US          1500000  /* kept frames are sent if the stream opens within this time of the event */
#define TX_DMA_MS        90       /* I2S TX DMA (6 x 240 frames): written but not yet heard */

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
static bool s_ready;                      /* mc_audio_init() succeeded: without it every call does nothing */

/* capture state */
static volatile bool s_mic_on;
static volatile int s_mic_level;
static QueueHandle_t s_mic_q;
static StaticQueue_t s_mic_q_struct;
static int16_t *s_mic_slots;              /* MIC_SLOTS frames, PSRAM */
static uint32_t s_mic_slot_next;
static uint32_t s_mic_dropped;

/* echo canceller, barge-in and standby */
static mc_aec_t *s_aec;
static mc_barge_t s_barge;
static volatile bool s_barge_on;
static volatile bool s_standby;
static volatile bool s_aec_relearn;       /* volume changed: learn her echo level again */
static volatile bool s_mic_start;         /* the stream was switched on: send the kept frames first */
static int16_t *s_hist[HELD_MAX];         /* the last frames while the stream is off (0: newest) */
static int s_hist_n;
static volatile int s_send_n;             /* how many of them to send (set at a barge-in / voice event) */
static volatile int64_t s_send_at_us;
static volatile uint32_t s_played;        /* samples of the current reply written to the speaker */
static volatile int s_aec_us;             /* processing time of the last 100 ms frame */
static int16_t s_silence[CHUNK_SAMPLES];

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

/* Write mono samples to both I2S slots. Every sample that reaches the speaker, silence included, is also
 * given to the echo canceller, so the speaker and the microphones stay in step. */
static void write_out(const int16_t *mono, int16_t *stereo, size_t samples)
{
    for (size_t i = 0; i < samples; i++) {
        stereo[2 * i] = mono[i];
        stereo[2 * i + 1] = mono[i];
    }
    if (s_aec) {
        mc_aec_ref(s_aec, mono, samples);
    }
    if (esp_codec_dev_write(s_play, stereo, (int)(samples * 2 * sizeof(int16_t))) != ESP_CODEC_DEV_OK) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

static void play_task(void *arg)
{
    (void)arg;
    int16_t *mono = heap_caps_malloc(CHUNK_SAMPLES * sizeof(int16_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    int16_t *stereo = heap_caps_malloc(CHUNK_SAMPLES * 2 * sizeof(int16_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    assert(mono && stereo);
    uint32_t playing_stream = 0;
    size_t carry = 0;     /* odd byte left over from a short read */
    bool refill = false;  /* the buffer ran dry mid-reply: silence until REBUFFER_BYTES are back */
    uint32_t refills = 0;

    /* The speaker clock never stops: between replies we write silence (paced by the I2S DMA, 20 ms a chunk).
     * The old way (sleep until there is audio) let the DMA run dry, which shifts the echo by a random amount. */
    for (;;) {
        if (s_flush_done != s_flush_gen) {
            uint32_t gen = s_flush_gen;
            drain_buffer();
            write_out(s_silence, stereo, CHUNK_SAMPLES); /* a frame may still be in flight from the network task */
            write_out(s_silence, stereo, CHUNK_SAMPLES);
            drain_buffer();
            carry = 0;
            refill = false;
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
                s_played = 0;
                refill = false;
                playing_stream = s_stream;
                emit(MC_AUDIO_EV_PLAYBACK_STARTED, playing_stream);
            } else {
                if (s_stream && s_stream_ended && avail == 0) {
                    /* stream ended without any audio (e.g. TTS error) */
                    uint32_t sid = s_stream;
                    s_stream = 0;
                    emit(MC_AUDIO_EV_PLAYBACK_FINISHED, sid);
                }
                write_out(s_silence, stereo, CHUNK_SAMPLES);
                continue;
            }
        }
        if (refill) { /* many tiny gaps sound broken; one short wait does not */
            if (avail < REBUFFER_BYTES && !s_stream_ended && s_flush_done == s_flush_gen) {
                write_out(s_silence, stereo, CHUNK_SAMPLES);
                continue;
            }
            refill = false;
        }
        uint8_t *dst = (uint8_t *)mono + carry;
        size_t n = xStreamBufferReceive(s_sb, dst, CHUNK_SAMPLES * 2 - carry, pdMS_TO_TICKS(20)) + carry;
        size_t samples = n / 2;
        carry = n % 2;
        if (samples > 0) {
            uint8_t odd = ((uint8_t *)mono)[n - 1];
            write_out(mono, stereo, samples);
            s_played += samples;
            if (carry) {
                ((uint8_t *)mono)[0] = odd;
            }
        } else if (s_stream_ended && xStreamBufferBytesAvailable(s_sb) == 0) {
            s_playing = false;
            if (s_stream == playing_stream) {
                s_stream = 0;
            }
            emit(MC_AUDIO_EV_PLAYBACK_FINISHED, playing_stream);
            write_out(s_silence, stereo, CHUNK_SAMPLES);
            if (refills) {
                ESP_LOGI(TAG, "reply played; the network ran dry %lu time(s)", (unsigned long)refills);
                refills = 0;
            }
        } else {
            write_out(s_silence, stereo, CHUNK_SAMPLES); /* network underrun: what the speaker hears */
            refill = true;
            refills++;
        }
    }
}

void mc_audio_play_begin(uint32_t stream_id, int sample_rate)
{
    if (!s_ready) {
        return;
    }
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
    if (!s_ready) {
        return;
    }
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
    if (s_ready && stream_id == s_stream) {
        s_stream_ended = true;
        xTaskNotifyGive(s_play_task);
    }
}

void mc_audio_play_stop(void)
{
    if (!s_ready) {
        return;
    }
    s_stream = 0;
    s_stream_ended = true;
    s_flush_gen++;
    xTaskNotifyGive(s_play_task);
}

bool mc_audio_playing(void)
{
    return s_playing;
}

uint32_t mc_audio_played_ms(void)
{
    uint32_t ms = s_played * 1000u / MC_AUDIO_SAMPLE_RATE;
    return ms > TX_DMA_MS ? ms - TX_DMA_MS : 0;
}

void mc_audio_set_volume(int volume)
{
    if (s_play) {
        esp_codec_dev_set_out_vol(s_play, volume);
        s_aec_relearn = true; /* her echo is louder or softer now */
    }
}

/* ------------------------------------------------------------------ capture */

/* Queue the frames kept while the stream was off (oldest first): the start of the child's words. */
static void send_kept(void)
{
    int n = s_send_n;
    s_send_n = 0;
    if (n <= 0 || esp_timer_get_time() - s_send_at_us > HELD_US) {
        return;
    }
    if (n > s_hist_n) {
        n = s_hist_n;
    }
    for (int i = n - 1; i >= 0; i--) {
        int16_t *f = s_hist[i];
        if (xQueueSend(s_mic_q, &f, 0) != pdTRUE) {
            s_mic_dropped++;
        }
    }
}

static void mic_task(void *arg)
{
    (void)arg;
    int16_t *stereo = heap_caps_malloc(CHUNK_SAMPLES * 2 * sizeof(int16_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    assert(stereo);
    int filled = 0;
    int16_t *frame = s_mic_slots;
    int peak = 0;
    int64_t acc = 0;
    float x_peak = 0;
    int dt_chunks = 0;
    int64_t busy_us = 0;
    bool was_playing = false;
    uint32_t delay_seen = 0;
    for (;;) {
        if (esp_codec_dev_read(s_rec, stereo, CHUNK_SAMPLES * 2 * sizeof(int16_t)) != ESP_CODEC_DEV_OK) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        int16_t *chunk = frame + filled;
        for (int i = 0; i < CHUNK_SAMPLES; i++) {
            chunk[i] = (int16_t)(((int)stereo[2 * i] + (int)stereo[2 * i + 1]) / 2); /* MIC1 + MIC2 -> mono */
        }
        if (s_aec_relearn) {
            s_aec_relearn = false;
            mc_aec_relearn(s_aec);
            mc_barge_relearn(&s_barge);
        }
        /* her echo out (in place); the delay search and filter keep learning whenever she talks */
        int64_t t0 = esp_timer_get_time();
        mc_aec_stat_t st;
        mc_aec_process(s_aec, chunk, chunk, CHUNK_SAMPLES, true, &st);
        busy_us += esp_timer_get_time() - t0;
        if (s_aec->delay_changes != delay_seen) { /* the residual changes: barge-in learns her echo again */
            delay_seen = s_aec->delay_changes;
            mc_barge_relearn(&s_barge);
        }
        x_peak = fmaxf(x_peak, st.x_hold);
        dt_chunks += st.dt;
        for (int i = 0; i < CHUNK_SAMPLES; i++) {
            int v = chunk[i];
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
        /* a 100 ms frame */
        s_mic_level = peak * 100 / 32768;
        float rms = sqrtf((float)acc / MC_MIC_FRAME_SAMPLES);
        s_aec_us = (int)busy_us;
        peak = 0;
        acc = 0;
        filled = 0;
        busy_us = 0;
        bool playing = s_playing;
        if (playing && !was_playing) {
            mc_barge_stream_start(&s_barge);
        }
        was_playing = playing;
        bool keep = false;
        if (s_mic_on) {
            if (s_mic_start) {
                s_mic_start = false;
                send_kept();
            }
            s_hist_n = 0;
            if (xQueueSend(s_mic_q, &frame, 0) == pdTRUE) {
                keep = true;
            } else {
                s_mic_dropped++; /* sender is behind (slow network): drop this frame */
            }
        } else {
            /* keep the last frames: a barge-in or a wake word starts before we know it */
            memmove(s_hist + 1, s_hist, (HELD_MAX - 1) * sizeof(s_hist[0]));
            s_hist[0] = frame;
            if (s_hist_n < HELD_MAX) {
                s_hist_n++;
            }
            keep = true;
            if (s_send_n > 0 && s_send_n < HELD_MAX) {
                s_send_n++; /* an event is waiting for the stream: this frame belongs to it too */
            }
            if (playing) {
                if (s_barge_on && mc_barge_frame(&s_barge, rms, x_peak, dt_chunks) == MC_BARGE_FIRE) {
                    ESP_LOGI(TAG, "barge-in: mic after echo removal %d, her echo level %d, room noise %d, %d dB removed",
                             (int)rms, (int)x_peak, (int)s_barge.floor, (int)mc_aec_erle_db(s_aec));
                    s_send_n = s_barge.span;
                    s_send_at_us = esp_timer_get_time();
                    emit(MC_AUDIO_EV_BARGE_IN, s_stream);
                }
            } else if (x_peak < 100) { /* nobody plays and her echo has died away */
                if (mc_barge_idle(&s_barge, rms) && s_standby) {
                    s_send_n = s_barge.span;
                    s_send_at_us = esp_timer_get_time();
                    emit(MC_AUDIO_EV_VOICE, 0);
                }
            }
        }
        x_peak = 0;
        dt_chunks = 0;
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
    if (on && !s_mic_on) {
        s_mic_start = true; /* the microphone task sends the kept frames first (the child's first words) */
    }
    s_mic_on = on;
    if (!on && s_mic_q) {
        xQueueReset(s_mic_q);
    }
}

void mc_audio_barge_in(bool on)
{
    s_barge_on = on;
}

void mc_audio_standby(bool on)
{
    s_standby = on;
}

void mc_audio_aec_info(int *delay_ms, float *erle_db, int *us_per_frame)
{
    if (delay_ms) {
        *delay_ms = s_aec && s_aec->delay >= 0 ? s_aec->delay * 1000 / MC_AUDIO_SAMPLE_RATE : -1;
    }
    if (erle_db) {
        *erle_db = s_aec ? mc_aec_erle_db(s_aec) : 0;
    }
    if (us_per_frame) {
        *us_per_frame = s_aec_us;
    }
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
    /* The echo canceller (~38 KB) lives in PSRAM. Internal RAM is kept for Wi-Fi, DMA and task stacks: with
     * the canceller there, the app task had no room for its stack and the robot restarted at boot. The part
     * it works on each 20 ms (~3 KB) stays in the data cache, so PSRAM costs little time. */
    s_aec = heap_caps_malloc(sizeof(mc_aec_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_aec) {
        s_aec = heap_caps_malloc(sizeof(mc_aec_t), MALLOC_CAP_8BIT);
    }
    if (!sb_storage || !s_mic_slots || !q_storage || !s_aec) {
        ESP_LOGE(TAG, "audio buffers: out of memory");
        return ESP_ERR_NO_MEM;
    }
    mc_aec_init(s_aec);
    mc_barge_init(&s_barge);
    ESP_LOGI(TAG, "echo canceller: %u bytes in %s", (unsigned)sizeof(mc_aec_t),
             esp_ptr_external_ram(s_aec) ? "PSRAM" : "internal RAM");
    s_sb = xStreamBufferCreateStatic(PLAY_BUF_BYTES, 1, sb_storage, &s_sb_struct);
    s_mic_q = xQueueCreateStatic(MIC_QUEUE_LEN, sizeof(int16_t *), q_storage, &s_mic_q_struct);

    /* LVGL runs on core 1; keep audio on core 0 with Wi-Fi. */
    if (xTaskCreatePinnedToCore(play_task, "mc_play", 4096, NULL, 7, &s_play_task, 0) != pdPASS ||
        xTaskCreatePinnedToCore(mic_task, "mc_mic", 6144, NULL, 6, NULL, 0) != pdPASS ||
        xTaskCreatePinnedToCore(mic_tx_task, "mc_mic_tx", 4096, NULL, 5, NULL, 0) != pdPASS) {
        ESP_LOGE(TAG, "audio tasks: not enough internal RAM (%u bytes free, largest block %u)",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        return ESP_ERR_NO_MEM;
    }
    s_ready = true;
    ESP_LOGI(TAG, "audio ready: 16 kHz, volume %d, mic gain %d dB", volume, mic_gain_db);
    return ESP_OK;
}
