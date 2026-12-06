#include "mc_aec.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define FAR_RMS      60.0f    /* her reference quieter than this (~-55 dBFS) is silence */
#define DT_K         4.0f     /* double talk: microphone energy over 4x (6 dB above) the echo she can make */
#define DT_HOLD      10       /* chunks (200 ms) without learning after double talk */
#define DT_RELEARN   100      /* 2 s of nonstop "double talk" while she talks: the echo path changed */
#define COUP_LEARN   15       /* chunks (300 ms) of her talking alone before double talk is judged */
#define MU_FAST      0.5f     /* NLMS step size for the first seconds, then MU_SLOW */
#define MU_SLOW      0.25f
#define FAST_SAMPLES (16000 * 3)
#define NLMS_EPS     (MC_AEC_TAPS * 30.0f * 30.0f)
#define EST_LAMBDA   (1.0f - 1.0f / 2000.0f) /* the correlation forgets over ~1 s (2 kHz samples) */
#define EST_EVERY    12       /* chunks between delay decisions (240 ms) */
#define EST_MIN      25       /* chunks of her talking before the first decision */
#define EST_CONF     0.2f     /* normalised correlation needed to trust a delay */
#define EST_PRE      (3 * MC_AEC_DEC) /* the filter starts 1.5 ms before the correlation peak */
#define HOLD_FALL    0.875f   /* x_hold: 7/8 per 20 ms chunk */

void mc_aec_init(mc_aec_t *a)
{
    memset(a, 0, sizeof(*a));
    a->delay = -1;
    a->cand = -1;
}

void mc_aec_relearn(mc_aec_t *a)
{
    a->coup_n = 0;
    a->dt_hold = 0;
    a->dt_run = 0;
    a->pd = a->pe = 0;
}

void mc_aec_ref(mc_aec_t *a, const int16_t *x, size_t n)
{
    uint32_t w = a->wpos;
    for (size_t i = 0; i < n; i++) {
        a->ring[(w + i) & (MC_AEC_RING - 1)] = x ? x[i] : 0;
    }
    __atomic_store_n(&a->wpos, w + (uint32_t)n, __ATOMIC_RELEASE);
}

float mc_aec_erle_db(const mc_aec_t *a)
{
    if (a->delay < 0 || a->pe <= 0 || a->pd <= 0) {
        return 0;
    }
    return 10.0f * log10f(a->pd / a->pe);
}

/* The reference for the next n microphone samples, appended to hist. */
static void take_reference(mc_aec_t *a, size_t n)
{
    memmove(a->hist, a->hist + n, (MC_AEC_HIST - n) * sizeof(float));
    float *xn = a->hist + MC_AEC_HIST - n;
    uint32_t w = __atomic_load_n(&a->wpos, __ATOMIC_ACQUIRE);
    uint32_t avail = w - a->rpos;
    if (avail > MC_AEC_RING - MC_AEC_CHUNK) { /* we fell far behind: what we had is overwritten */
        a->rpos = w - (uint32_t)n;
        avail = (uint32_t)n;
        a->underruns++;
    }
    size_t take = avail < n ? avail : n;
    for (size_t i = 0; i < take; i++) {
        xn[i] = a->ring[(a->rpos + i) & (MC_AEC_RING - 1)];
    }
    for (size_t i = take; i < n; i++) {
        xn[i] = 0;
    }
    a->rpos += (uint32_t)take;
    if (take < n && w != 0) {
        a->underruns++; /* the speaker side is behind: from here on the bulk delay may differ */
    }
}

/* Mean energy of hist[from, to). */
static float energy(const float *h, int from, int to)
{
    float s = 0;
    for (int i = from; i < to; i++) {
        s += h[i] * h[i];
    }
    return to > from ? s / (float)(to - from) : 0;
}

static void set_delay(mc_aec_t *a, int nd)
{
    if (a->delay < 0) {
        memset(a->w, 0, sizeof(a->w));
    } else { /* keep what is learned: move the taps by the change */
        int s = nd - a->delay;
        float old[MC_AEC_TAPS];
        memcpy(old, a->w, sizeof(old));
        for (int k = 0; k < MC_AEC_TAPS; k++) {
            int j = k + s;
            a->w[k] = j >= 0 && j < MC_AEC_TAPS ? old[j] : 0;
        }
    }
    a->delay = nd;
    a->delay_changes++;
    mc_aec_relearn(a);
}

/* One decimated (2 kHz) sample pair for the delay search. Both are scaled by their own short-term level
 * (~100 ms), so a loud reply does not outweigh a softer one that came after it. */
static void push_decimated(mc_aec_t *a, float xd, float dd, bool active)
{
    a->px = 0.995f * a->px + 0.005f * xd * xd;
    a->pd_s = 0.995f * a->pd_s + 0.005f * dd * dd;
    float xn = xd / sqrtf(a->px + 1e3f), dn = dd / sqrtf(a->pd_s + 1e3f);
    a->xd[a->xd_pos] = xn;
    if (active) {
        const float l = EST_LAMBDA;
        int p = a->xd_pos;
        for (int k = 0; k <= p; k++) { /* corr[k] += d(t) * x(t - k) */
            a->corr[k] = l * a->corr[k] + dn * a->xd[p - k];
        }
        for (int k = p + 1; k < MC_AEC_LAGS; k++) {
            a->corr[k] = l * a->corr[k] + dn * a->xd[p - k + MC_AEC_LAGS];
        }
        a->ex = l * a->ex + xn * xn;
        a->ed = l * a->ed + dn * dn;
    }
    a->xd_pos = (a->xd_pos + 1) % MC_AEC_LAGS;
}

static void decide_delay(mc_aec_t *a)
{
    int best = 0;
    float peak = 0;
    for (int k = 0; k < MC_AEC_LAGS; k++) {
        float v = fabsf(a->corr[k]);
        if (v > peak) {
            peak = v;
            best = k;
        }
    }
    a->conf = peak / sqrtf(a->ex * a->ed + 1e-9f);
    if (a->conf < EST_CONF) {
        a->cand_n = 0;
        return;
    }
    if (a->cand >= 0 && abs(best - a->cand) <= 1) {
        a->cand_n++;
    } else {
        a->cand = best;
        a->cand_n = 1;
    }
    if (a->cand_n < 2) {
        return;
    }
    int nd = best * MC_AEC_DEC - EST_PRE;
    if (nd < 0) {
        nd = 0;
    }
    if (nd > MC_AEC_MAX_DELAY - 1) {
        nd = MC_AEC_MAX_DELAY - 1;
    }
    if (a->delay < 0 || abs(nd - a->delay) > 2 * MC_AEC_DEC) {
        set_delay(a, nd);
    }
}

void mc_aec_process(mc_aec_t *a, const int16_t *mic, int16_t *out, size_t n, bool adapt, mc_aec_stat_t *st)
{
    if (n > MC_AEC_CHUNK) {
        n = MC_AEC_CHUNK;
    }
    take_reference(a, n);
    const int base = MC_AEC_HIST - (int)n; /* hist[base + j]: reference taken with microphone sample j */

    /* microphone, DC removed */
    float *d = a->d;
    float dE = 0;
    for (size_t j = 0; j < n; j++) {
        float x = (float)mic[j];
        float y = x - a->mic_x1 + 0.995f * a->mic_y1;
        a->mic_x1 = x;
        a->mic_y1 = y;
        d[j] = y;
        dE += y * y;
    }
    dE /= (float)n;

    /* her voice that can echo in this chunk */
    const int D = a->delay;
    float xE = D >= 0 ? energy(a->hist, base - D - MC_AEC_TAPS + 1, base + (int)n - D)
                      : energy(a->hist, base - MC_AEC_MAX_DELAY, base + (int)n); /* delay unknown: all of it */
    float x_rms = sqrtf(xE);
    bool far = x_rms > FAR_RMS;
    a->x_hold = fmaxf(x_rms, a->x_hold * HOLD_FALL);
    a->xrecent = energy(a->hist, base, base + (int)n) > FAR_RMS * FAR_RMS ? MC_AEC_MAX_DELAY / MC_AEC_CHUNK + 1
                                                                          : (a->xrecent > 0 ? a->xrecent - 1 : 0);

    /* double talk: louder than her echo can be */
    bool dt = far && a->coup_n >= COUP_LEARN && dE > DT_K * a->coup * xE;
    if (far) {
        if (!dt) {
            float r = dE / (xE + 1.0f);
            a->coup = a->coup_n == 0 ? r : 0.9f * a->coup + 0.1f * r;
            a->coup_n++;
            a->dt_run = 0;
        } else if (++a->dt_run > DT_RELEARN) {
            mc_aec_relearn(a); /* nonstop for 2 s: her echo got louder (moved, volume), not the child */
        }
    }
    if (dt) {
        a->dt_hold = DT_HOLD;
    } else if (a->dt_hold > 0) {
        a->dt_hold--;
    }
    bool frozen = dt || a->dt_hold > 0;

    /* delay search on 2 kHz box sums of the reference and the microphone. Not stopped by double talk: the
     * child's voice does not correlate with hers, and with a wrong delay her own echo looks like double talk. */
    bool active = a->xrecent > 0 && dE > FAR_RMS * FAR_RMS;
    for (size_t j = 0; j < n; j++) {
        a->accx += a->hist[base + (int)j];
        a->accd += d[j];
        if (++a->acc_n == MC_AEC_DEC) {
            push_decimated(a, a->accx, a->accd, active);
            a->accx = a->accd = 0;
            a->acc_n = 0;
        }
    }
    if (active) {
        a->est_n++;
    }
    if (++a->est_chunks >= EST_EVERY) {
        a->est_chunks = 0;
        if (a->est_n >= EST_MIN) {
            decide_delay(a); /* may move the filter: from the next chunk on */
        }
    }

    /* cancel (and learn) */
    float *e = a->e;
    float eE = 0;
    bool filter = D >= 0 && D == a->delay && x_rms > FAR_RMS * 0.25f;
    bool learn = filter && adapt && far && !frozen;
    float mu = a->adapted < FAST_SAMPLES ? MU_FAST : MU_SLOW;
    float norm = 0;
    if (learn) {
        const float *xp = a->hist + base - D;
        for (int k = 0; k < MC_AEC_TAPS; k++) {
            norm += xp[-k] * xp[-k];
        }
    }
    for (size_t j = 0; j < n; j++) {
        float v = d[j];
        if (filter) {
            const float *xp = a->hist + base + (int)j - D; /* xp[-k]: reference k samples after the bulk delay */
            float y = 0;
            for (int k = 0; k < MC_AEC_TAPS; k++) {
                y += a->w[k] * xp[-k];
            }
            v -= y;
            if (learn) {
                if (j > 0) {
                    norm += xp[0] * xp[0] - xp[-MC_AEC_TAPS] * xp[-MC_AEC_TAPS];
                    if (norm < 0) {
                        norm = 0;
                    }
                }
                float g = mu * v / (norm + NLMS_EPS);
                for (int k = 0; k < MC_AEC_TAPS; k++) {
                    a->w[k] += g * xp[-k];
                }
            }
        }
        e[j] = v;
        eE += v * v;
    }
    eE /= (float)n;
    if (learn) {
        a->adapted += (uint32_t)n;
    }
    if (filter && eE > 4.0f * dE && dE > FAR_RMS * FAR_RMS) { /* the filter adds echo: start it again */
        memset(a->w, 0, sizeof(a->w));
        a->adapted = 0;
        e = d;
        eE = dE;
    }
    for (size_t j = 0; j < n; j++) {
        float v = e[j];
        out[j] = (int16_t)(v > 32767.0f ? 32767 : (v < -32768.0f ? -32768 : (int)lrintf(v)));
    }

    /* how much echo is removed, while she talks alone */
    if (filter && far && !frozen) {
        a->pd = 0.95f * a->pd + 0.05f * dE;
        a->pe = 0.95f * a->pe + 0.05f * eE;
    }
    if (st) {
        st->d_rms = sqrtf(dE);
        st->x_rms = x_rms;
        st->x_hold = a->x_hold;
        st->e_rms = sqrtf(eE);
        st->far = far;
        st->dt = dt;
    }
}

/* ------------------------------------------------------------------ voice detectors */

void mc_barge_init(mc_barge_t *b)
{
    memset(b, 0, sizeof(*b));
    b->k = 1.0f;
    b->quiet = MC_BARGE_WINDOW;
}

void mc_barge_relearn(mc_barge_t *b)
{
    b->k = 1.0f;
    b->learned = 0;
    b->recent = 0;
    memset(b->dtw, 0, sizeof(b->dtw));
    b->quiet = MC_BARGE_WINDOW;
}

void mc_barge_stream_start(mc_barge_t *b)
{
    b->recent = 0;
    b->stream_frames = 0;
    b->quiet = MC_BARGE_WINDOW;
}

int mc_barge_frame(mc_barge_t *b, float e_rms, float x_peak, int dt_chunks)
{
    b->gate = 0;
    if (++b->stream_frames <= 1) {
        return MC_BARGE_NONE; /* her first 100 ms: the echo is just arriving */
    }
    float thr = fmaxf(MC_BARGE_MIN_RMS, fmaxf(MC_BARGE_RATIO * b->k * x_peak, MC_BARGE_NOISE * b->floor));
    bool loud = b->learned >= MC_BARGE_LEARN && e_rms > thr;
    b->recent = ((b->recent << 1) | (loud ? 1u : 0u)) & ((1u << MC_BARGE_WINDOW) - 1);
    memmove(b->dtw + 1, b->dtw, (MC_BARGE_WINDOW - 1) * sizeof(int));
    b->dtw[0] = loud ? dt_chunks : 0;
    if (loud) {
        b->quiet = 0;
        int n = __builtin_popcount(b->recent), dt = 0;
        for (int i = 0; i < MC_BARGE_WINDOW; i++) {
            dt += b->dtw[i];
        }
        if (n >= MC_BARGE_FRAMES && dt >= MC_BARGE_DT) { /* the child's words: from the first loud frame */
            int span = MC_BARGE_WINDOW;
            while (span > 1 && !(b->recent & (1u << (span - 1)))) {
                span--;
            }
            b->span = span;
            b->recent = 0;
            memset(b->dtw, 0, sizeof(b->dtw));
            return MC_BARGE_FIRE;
        }
        return MC_BARGE_LOUD;
    }
    /* she talks alone (no double talk, nothing loud for a while): learn how much of her the canceller leaves.
     * Down fast, up slowly, so a child's quiet syllables between loud ones are not learned as her echo. */
    if (++b->quiet > MC_BARGE_WINDOW && x_peak > 300 && dt_chunks == 0) {
        float r = e_rms / x_peak;
        if (b->learned == 0) {
            b->k = r;
        } else {
            b->k = r < b->k ? 0.8f * b->k + 0.2f * r : 0.97f * b->k + 0.03f * r;
        }
        b->k = fminf(20.0f, fmaxf(0.02f, b->k));
        b->learned++;
    }
    return MC_BARGE_NONE;
}

bool mc_barge_idle(mc_barge_t *b, float rms)
{
    b->recent = 0;
    if (b->floor <= 0) {
        b->floor = rms;
    } else if (rms < b->floor) {
        b->floor = 0.7f * b->floor + 0.3f * rms;
    } else {
        b->floor = fminf(rms, b->floor * 1.01f); /* rises slowly: talking is not noise */
    }
    float thr = fmaxf(MC_GATE_MIN_RMS, MC_GATE_NOISE * b->floor);
    if (rms > thr) {
        if (++b->gate >= MC_GATE_FRAMES) {
            b->gate = 0;
            b->span = MC_GATE_FRAMES + 1; /* and the frame before: the start of the first word */
            return true;
        }
    } else {
        b->gate = 0;
    }
    return false;
}
