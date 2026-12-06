/*
 * Echo canceller and voice detectors for barge-in and standby (plain C, no ESP-IDF: host-tested in
 * test/host/test_mc_aec.c).
 *
 * Mab Cat's speaker and microphones are on one I2S bus, so what she plays and what the microphones hear
 * share one sample clock. The playback task gives every chunk it writes to the speaker (silence included)
 * to mc_aec_ref(); the microphone task passes each chunk it reads to mc_aec_process(), which takes the
 * same number of reference samples. The two stay a fixed distance apart, so her echo comes back a fixed
 * number of samples later (the bulk delay: DMA buffers plus air, 0-200 ms). That delay is found by
 * cross-correlation, and an NLMS filter of MC_AEC_TAPS taps after it learns the echo path and subtracts
 * its estimate of her voice from the microphone. While the child talks over her (double talk) the filter
 * stops learning, so it never learns the child's voice.
 *
 * mc_barge_*: from the residual, decides on 100 ms frames whether the child is talking over Mab Cat, and
 * when nobody plays, whether someone started talking (the standby voice gate).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MC_AEC_TAPS      256   /* 16 ms of echo after the bulk delay */
#define MC_AEC_MAX_DELAY 3200  /* bulk delays searched: 0-200 ms */
#define MC_AEC_CHUNK     320   /* most samples per mc_aec_process() call (20 ms) */
#define MC_AEC_RING      8192  /* reference ring (power of two): 512 ms */
#define MC_AEC_DEC       8     /* the delay search runs at 2 kHz */
#define MC_AEC_LAGS      (MC_AEC_MAX_DELAY / MC_AEC_DEC)
#define MC_AEC_HIST      (MC_AEC_MAX_DELAY + MC_AEC_TAPS + MC_AEC_CHUNK)

/* What one mc_aec_process() call saw. Levels are RMS in 16-bit sample units. */
typedef struct {
    float d_rms;  /* microphone */
    float x_rms;  /* her voice that can be echoing in this chunk (reference, aligned by the bulk delay) */
    float x_hold; /* x_rms with a slow fall (1 dB per 20 ms): her echo's reverberation tail */
    float e_rms;  /* residual: microphone minus the estimated echo */
    bool far;     /* she can be heard in this chunk */
    bool dt;      /* double talk: the microphone is louder than her echo can be */
} mc_aec_stat_t;

typedef struct {
    /* reference ring: the playback task writes, the microphone task reads */
    int16_t ring[MC_AEC_RING];
    volatile uint32_t wpos;
    uint32_t rpos;
    uint32_t underruns;  /* the microphone ran ahead of the playback task (alignment may have changed) */
    /* echo filter */
    float hist[MC_AEC_HIST]; /* reference aligned with the microphone, newest last */
    float d[MC_AEC_CHUNK];   /* microphone chunk being processed (DC removed) */
    float e[MC_AEC_CHUNK];   /* its residual */
    float w[MC_AEC_TAPS];
    int delay;               /* bulk delay in samples; -1 until found */
    uint32_t delay_changes;  /* how often it was set (the residual changes: barge-in learns again) */
    float mic_x1, mic_y1;    /* DC blocker */
    float coup;              /* microphone energy / her aligned energy, learned while she talks alone */
    int coup_n;
    int dt_hold, dt_run, xrecent;
    uint32_t adapted;        /* samples the filter has learned from */
    float x_hold;
    /* delay search */
    float corr[MC_AEC_LAGS];
    float xd[MC_AEC_LAGS];
    int xd_pos;
    float ex, ed, accx, accd, px, pd_s;
    int acc_n, est_n, est_chunks, cand, cand_n;
    float conf;              /* normalised correlation at the chosen delay (0-1) */
    /* echo return loss enhancement, smoothed, while she talks alone */
    float pd, pe;
} mc_aec_t;

/* Clear everything (filter, delay, learned levels). Call after a volume change too. */
void mc_aec_init(mc_aec_t *a);

/* Keep the filter and delay but learn the echo level again (after a volume change). */
void mc_aec_relearn(mc_aec_t *a);

/* Playback side: the samples just written to the speaker, silence included (x NULL: n zeros). */
void mc_aec_ref(mc_aec_t *a, const int16_t *x, size_t n);

/* Microphone side: n (<= MC_AEC_CHUNK) samples in, echo-reduced samples out (out may equal mic).
 * adapt=false: cancel with what is learned but learn nothing. st may be NULL. */
void mc_aec_process(mc_aec_t *a, const int16_t *mic, int16_t *out, size_t n, bool adapt, mc_aec_stat_t *st);

/* How much of her echo is removed (dB), 0 until known. */
float mc_aec_erle_db(const mc_aec_t *a);

/* ------------------------------------------------------------------ voice detectors */

#ifndef MC_BARGE_MIN_RMS
#define MC_BARGE_MIN_RMS  700   /* residual quieter than this is never the child talking over her (~-33 dBFS) */
#endif
#ifndef MC_BARGE_RATIO
#define MC_BARGE_RATIO    2.5f  /* residual this many times louder than her learned residual echo */
#endif
#define MC_BARGE_NOISE    3.0f  /* ... and than the room's noise floor */
#define MC_BARGE_FRAMES   3     /* in 3 of ... */
#define MC_BARGE_WINDOW   4     /* ... 4 frames (a short pause between syllables is allowed) */
#ifndef MC_BARGE_DT
#define MC_BARGE_DT       1     /* and the canceller saw double talk in one of those frames' 20 ms chunks */
#endif
#define MC_BARGE_LEARN    5     /* 100 ms frames of her talking alone before barge-in can fire */
#define MC_GATE_MIN_RMS   500   /* standby voice gate: a voice is at least this loud ... */
#define MC_GATE_NOISE     3.5f  /* ... and this many times the noise floor */
#define MC_GATE_FRAMES    2     /* for 200 ms */

enum { MC_BARGE_NONE = 0, MC_BARGE_LOUD = 1, MC_BARGE_FIRE = 2 };

typedef struct {
    float k;         /* residual / her held level while she talks alone */
    int learned;     /* frames learned (since mc_barge_init) */
    unsigned recent; /* loud frames among the last MC_BARGE_WINDOW (bit 0: this frame) */
    int dtw[MC_BARGE_WINDOW]; /* double-talk chunks of those frames (0 when not loud) */
    int quiet;       /* frames since the last loud one */
    int span;        /* on MC_BARGE_FIRE / gate open: how many of the last frames hold the child's words */
    int stream_frames;
    float floor;     /* noise floor of the room (RMS), learned while nobody plays */
    int gate;        /* consecutive voice frames (standby gate) */
} mc_barge_t;

void mc_barge_init(mc_barge_t *b);

/* Learn her residual echo again (after the canceller's delay changed, or a volume change). */
void mc_barge_relearn(mc_barge_t *b);

/* A new reply starts playing (its first 100 ms frame is never counted). */
void mc_barge_stream_start(mc_barge_t *b);

/* One 100 ms frame while she plays: residual RMS, the highest x_hold in the frame, and how many of its
 * chunks were double talk. MC_BARGE_LOUD: louder than her echo can be; MC_BARGE_FIRE: the child talked over
 * her in MC_BARGE_FRAMES of the last MC_BARGE_WINDOW frames (b->span: the last frames that hold the words). */
int mc_barge_frame(mc_barge_t *b, float e_rms, float x_peak, int dt_chunks);

/* One 100 ms frame while nobody plays: learns the noise floor; true when the standby gate opens
 * (someone talks for MC_GATE_FRAMES frames; b->span: the last frames to send). */
bool mc_barge_idle(mc_barge_t *b, float rms);

#ifdef __cplusplus
}
#endif
