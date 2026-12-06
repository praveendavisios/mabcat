/*
 * Host test of the echo canceller and the barge-in / standby detectors (main/mc_aec.c).
 *
 * Mab Cat's voice and a child's voice are synthesised (pulse train through vowel resonators, in
 * syllables). Her voice goes to the "speaker" (the reference ring, written ahead of the microphone as the
 * playback task does), comes back to the "microphone" through an echo path (bulk delay, a few reflections
 * and a reverberation tail longer than the filter), plus room noise and, sometimes, the child.
 * Checks: the bulk delay is found, how much echo is removed, no barge-in while she talks alone, barge-in
 * when the child talks over her (also when the child is quieter than her echo, which the old level
 * detector could not hear), double talk does not spoil the filter, a delay change is found again, and the
 * standby gate opens for a voice but not for steady noise or a knock.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "mc_aec.h"

#define FS     16000
#define CH     320       /* chunk: 20 ms */
#define FRAME  1600      /* barge-in frame: 100 ms */
#define LEAD   4         /* the playback task writes 4 chunks ahead (I2S DMA) */
#define H_LEN  480

static int failures;
#define CHECK(cond, ...)                                  \
    do {                                                  \
        if (!(cond)) {                                    \
            failures++;                                   \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);   \
            printf(__VA_ARGS__);                          \
            printf("\n");                                 \
        }                                                 \
    } while (0)

/* ------------------------------------------------------------------ signals */

static uint32_t rng = 12345;
static float frand(void)
{
    rng = rng * 1664525u + 1013904223u;
    return (float)((rng >> 8) & 0xFFFFFF) / 16777216.0f;
}
static float nrand(void)
{
    return (frand() + frand() + frand() + frand() - 2.0f) * 1.732f;
}

typedef struct {
    float a1, a2, y1, y2, g;
} reso_t;

static void reso_set(reso_t *r, float f, float bw)
{
    float rad = expf(-(float)M_PI * bw / FS);
    r->a1 = 2 * rad * cosf(2 * (float)M_PI * f / FS);
    r->a2 = -rad * rad;
    r->g = 1 - rad;
}
static float reso(reso_t *r, float x)
{
    float y = r->g * x + r->a1 * r->y1 + r->a2 * r->y2;
    r->y2 = r->y1;
    r->y1 = y;
    return y;
}

/* Syllables of a voice into out[from, to), scaled to `level` RMS over the voiced parts. */
static void speak(float *out, int from, int to, float f0, float fscale, float level)
{
    static const float vowels[][2] = {{730, 1090}, {270, 2290}, {300, 870}, {530, 1840},
                                      {660, 1720}, {440, 1020}, {490, 1350}};
    reso_t r1 = {0}, r2 = {0}, r3 = {0};
    float phase = 0, acc = 0;
    int voiced = 0, t = from;
    while (t < to) {
        int syl = 2400 + (int)(frand() * 1600);
        int gap = frand() < 0.2f ? 4000 : 600 + (int)(frand() * 1200);
        const float *v = vowels[(int)(frand() * 7) % 7];
        reso_set(&r1, v[0] * fscale, 90);
        reso_set(&r2, v[1] * fscale, 110);
        reso_set(&r3, 2600 * fscale, 160);
        float pitch = f0 * (0.9f + 0.2f * frand());
        for (int i = 0; i < syl && t < to; i++, t++) {
            float f = pitch * (1 + 0.08f * sinf(6.28f * (float)i / (float)syl)) * (1 + 0.01f * nrand());
            phase += f / FS;
            float x = 0.03f * nrand();
            if (phase >= 1) {
                phase -= 1;
                x += 1;
            }
            float env = sinf((float)M_PI * (float)i / (float)syl);
            float y = reso(&r3, reso(&r2, reso(&r1, x))) * env;
            out[t] += y;
            acc += y * y;
            voiced++;
        }
        t += gap;
    }
    float rms = sqrtf(acc / (float)(voiced ? voiced : 1));
    for (int i = from; i < to && i < to; i++) {
        out[i] *= level / (rms + 1e-9f);
    }
}

static float h[H_LEN];
static void make_echo_path(void)
{
    memset(h, 0, sizeof(h));
    h[0] = 0.6f;
    h[16] = 0.3f;
    h[48] = -0.2f;
    h[112] = 0.1f;
    h[192] = 0.05f;
    for (int k = 256; k < H_LEN; k++) { /* reverberation the 256-tap filter cannot reach */
        h[k] = 0.01f * nrand() * expf(-(float)(k - 256) / 100.0f);
    }
}

/* mic[t] = echo of ref (bulk delay `delay`, switching to `delay2` at sample `switch_at`) + child + noise */
static void make_mic(float *mic, const float *ref, const float *child, int n, int delay, int delay2, int switch_at,
                     float noise)
{
    for (int t = 0; t < n; t++) {
        int D = t < switch_at ? delay : delay2;
        double y = 0;
        for (int k = 0; k < H_LEN; k++) {
            int s = t - D - k;
            if (s >= 0) {
                y += h[k] * ref[s];
            }
        }
        mic[t] = (float)y + (child ? child[t] : 0) + noise * nrand();
    }
}

static int16_t clip(float v)
{
    return (int16_t)(v > 32767 ? 32767 : (v < -32768 ? -32768 : lrintf(v)));
}

/* ------------------------------------------------------------------ the robot, simulated */

typedef struct {
    int fires, first_fire_at;     /* barge-in events (sample index of the first one) */
    int fires_after;              /* ... at or after `count_from` */
    int old_fires, old_first;     /* the old level detector (before the canceller) */
    float erle_end;               /* ERLE at the end */
    int delay;                    /* bulk delay found */
    int delay_at;                 /* sample index when it was last set */
    double sec_cpu;               /* processing time */
} result_t;

/* Run the canceller and detectors over n samples. playing[c]: a reply is playing in chunk c.
 * Barge-in events are counted from sample `count_from` (fires_after). */
static result_t run(const float *ref, const float *mic, const unsigned char *playing, int n, int count_from)
{
    static mc_aec_t a;
    mc_aec_init(&a);
    mc_barge_t b;
    mc_barge_init(&b);
    result_t r = {0, -1, 0, 0, -1, 0, -1, -1, 0};
    int16_t chunk[CH], out[CH];
    float frame_e = 0, x_peak = 0, old_acc = 0, old_play = 0, echo_k = 1.0f;
    int dt_chunks = 0, was_playing = 0, old_loud = 0, old_spoken = 0;
    uint32_t delay_seen = 0;
    int chunks = n / CH;
    clock_t t0 = clock();
    for (int c = 0; c < chunks; c++) {
        /* the playback task is LEAD chunks ahead */
        if (c == 0) {
            for (int p = 0; p < LEAD; p++) {
                for (int i = 0; i < CH; i++) {
                    chunk[i] = clip(ref[p * CH + i]);
                }
                mc_aec_ref(&a, chunk, CH);
            }
        }
        int p = c + LEAD;
        float pacc = 0;
        for (int i = 0; i < CH; i++) {
            float v = p < chunks ? ref[p * CH + i] : 0;
            chunk[i] = clip(v);
            pacc += v * v;
        }
        mc_aec_ref(&a, chunk, CH);
        int prms = (int)sqrtf(pacc / CH); /* the old detector's play level: at write time, held */
        old_play = fmaxf((float)prms, old_play * 7 / 8);

        for (int i = 0; i < CH; i++) {
            chunk[i] = clip(mic[c * CH + i]);
            old_acc += (float)chunk[i] * chunk[i];
        }
        mc_aec_stat_t st;
        mc_aec_process(&a, chunk, out, CH, true, &st);
        for (int i = 0; i < CH; i++) {
            frame_e += (float)out[i] * out[i];
        }
        x_peak = fmaxf(x_peak, st.x_hold);
        dt_chunks += st.dt;
        if (a.delay_changes != delay_seen) { /* as the firmware does: the residual changes, learn it again */
            delay_seen = a.delay_changes;
            mc_barge_relearn(&b);
            r.delay_at = (c + 1) * CH;
        }
        if ((c + 1) % (FRAME / CH)) {
            continue;
        }
        /* a 100 ms frame */
        float e_rms = sqrtf(frame_e / FRAME), d_rms = sqrtf(old_acc / FRAME);
        int at = (c + 1) * CH;
        if (playing[c]) {
            if (!was_playing) {
                mc_barge_stream_start(&b);
                old_spoken = 0;
            }
            if (mc_barge_frame(&b, e_rms, x_peak, dt_chunks) == MC_BARGE_FIRE) {
                r.fires++;
                if (at >= count_from) {
                    r.fires_after++;
                    if (r.first_fire_at < 0) {
                        r.first_fire_at = at;
                    }
                }
            }
            /* the old detector: raw microphone level vs her learned echo level */
            float thr = fmaxf(900, 2.5f * echo_k * old_play);
            if (++old_spoken > 5 && d_rms > thr) {
                if (++old_loud >= 3) {
                    old_loud = 0;
                    old_spoken = 0;
                    r.old_fires++;
                    if (at >= count_from && r.old_first < 0) {
                        r.old_first = at;
                    }
                }
            } else {
                old_loud = 0;
                if (old_play > 300) {
                    echo_k = fminf(20.0f, fmaxf(0.05f, 0.8f * echo_k + 0.2f * d_rms / old_play));
                }
            }
        } else if (x_peak < 100) {
            mc_barge_idle(&b, e_rms);
        }
        was_playing = playing[c];
        frame_e = 0;
        x_peak = 0;
        dt_chunks = 0;
        old_acc = 0;
    }
    r.sec_cpu = (double)(clock() - t0) / CLOCKS_PER_SEC;
    r.erle_end = mc_aec_erle_db(&a);
    r.delay = a.delay;
    return r;
}

/* Replies: [start, end) in seconds, separated by silence. */
static void schedule(unsigned char *playing, int chunks, const float (*replies)[2], int nrep)
{
    memset(playing, 0, (size_t)chunks);
    for (int i = 0; i < nrep; i++) {
        for (int c = (int)(replies[i][0] * FS / CH); c < (int)(replies[i][1] * FS / CH) && c < chunks; c++) {
            playing[c] = 1;
        }
    }
}

/* ------------------------------------------------------------------ tests */

#define SECONDS 24
#define N       (SECONDS * FS)
static float ref[N], child[N], mic[N];
static unsigned char playing[N / CH];

static void her_replies(const float (*replies)[2], int nrep)
{
    memset(ref, 0, sizeof(ref));
    for (int i = 0; i < nrep; i++) {
        float level = i % 3 == 1 ? 6000 : (i % 3 == 2 ? 1500 : 3000); /* loud, soft and normal replies */
        speak(ref, (int)(replies[i][0] * FS), (int)(replies[i][1] * FS), 210, 1.0f, level);
    }
    for (int t = 0; t < N; t++) { /* what the server sends: 16-bit samples */
        ref[t] = clip(ref[t]);
    }
}

static const float REPLIES[][2] = {{0.5f, 4.5f}, {5.5f, 9.0f}, {10.0f, 14.0f}, {15.0f, 19.0f}, {20.0f, 23.5f}};
#define NREP 5
#define DELAY 1200 /* 75 ms: DMA buffers + air */

static void test_echo_only(void)
{
    her_replies(REPLIES, NREP);
    make_mic(mic, ref, NULL, N, DELAY, DELAY, N, 30);
    schedule(playing, N / CH, REPLIES, NREP);
    result_t r = run(ref, mic, playing, N, 0);
    int want = DELAY - 3 * MC_AEC_DEC;
    printf("echo only: delay found %d (true %d, filter start %d), ERLE %.1f dB, barge-in %d (old detector %d), "
           "CPU %.2f s for %d s\n", r.delay, DELAY, want, r.erle_end, r.fires, r.old_fires, r.sec_cpu, SECONDS);
    CHECK(abs(r.delay - want) <= MC_AEC_DEC, "delay %d, want %d", r.delay, want);
    CHECK(r.erle_end >= 12.0f, "ERLE %.1f dB", r.erle_end);
    CHECK(r.fires == 0, "%d false barge-ins while she talks alone", r.fires);
}

/* The child talks over her at `rel_db` relative to her echo, from 16.0 s for 1.5 s; voices from `seed`. */
static result_t child_over(float rel_db, unsigned seed, int count_from)
{
    rng = seed;
    her_replies(REPLIES, NREP);
    memset(child, 0, sizeof(child));
    float echo_rms = 3000 * 0.72f; /* her normal reply level through the echo path */
    speak(child, 16 * FS, (int)(17.5f * FS), 300, 1.2f, echo_rms * powf(10, rel_db / 20));
    make_mic(mic, ref, child, N, DELAY, DELAY, N, 30);
    schedule(playing, N / CH, REPLIES, NREP);
    return run(ref, mic, playing, N, count_from);
}

#define SEEDS 4

static void test_barge_in(void)
{
    static const float levels[] = {-12, -9, -6, -3, 0, 3, 6};
    int false_new = 0, false_old = 0;
    printf("child talking over her (%d voices each), barge-in heard by:\n", SEEDS);
    printf("  level vs her echo | canceller | ms (mean) | old level detector | ms (mean)\n");
    for (unsigned i = 0; i < sizeof(levels) / sizeof(levels[0]); i++) {
        int hit = 0, hit_old = 0, ms = 0, ms_old = 0;
        for (unsigned seed = 1; seed <= SEEDS; seed++) {
            result_t r = child_over(levels[i], seed * 7919u, 16 * FS);
            false_new += r.fires - r.fires_after;
            false_old += r.old_fires - (r.old_first >= 0 ? 1 : 0); /* old_fires counts all; first one may be the child */
            if (r.first_fire_at >= 0 && r.first_fire_at - 16 * FS <= FS) {
                hit++;
                ms += (r.first_fire_at - 16 * FS) * 1000 / FS;
            }
            if (r.old_first >= 0 && r.old_first - 16 * FS <= FS) {
                hit_old++;
                ms_old += (r.old_first - 16 * FS) * 1000 / FS;
            }
        }
        printf("  %+5.0f dB          | %d/%d       | %9d | %d/%d                | %d\n", levels[i], hit, SEEDS,
               hit ? ms / hit : 0, hit_old, SEEDS, hit_old ? ms_old / hit_old : 0);
        if (levels[i] >= -3) {
            CHECK(hit == SEEDS, "child at %+.0f dB: heard %d of %d times", levels[i], hit, SEEDS);
        }
        if (levels[i] <= -6) {
            CHECK(hit > hit_old, "child at %+.0f dB: canceller %d, old detector %d", levels[i], hit, hit_old);
        }
    }
    printf("false barge-ins while she talked alone (0-16 s, %d runs): canceller %d, old detector about %d\n",
           SEEDS * 7, false_new, false_old);
    CHECK(false_new == 0, "%d false barge-ins", false_new);
}

static void test_no_false_after_child(void)
{
    /* the child talks for 1.5 s and she does not stop (worst case): from 18 s nothing may fire */
    int after = 0;
    float erle = 99;
    for (unsigned seed = 1; seed <= SEEDS; seed++) {
        result_t r = child_over(0, seed * 104729u, 18 * FS);
        after += r.fires_after;
        erle = fminf(erle, r.erle_end);
    }
    printf("after double talk (18-24 s, %d runs): false barge-ins %d, lowest ERLE at the end %.1f dB\n", SEEDS, after,
           erle);
    CHECK(after == 0, "%d false barge-ins after the child stopped", after);
    CHECK(erle >= 10.0f, "ERLE %.1f dB after double talk", erle);
}

static void test_delay_change(void)
{
    her_replies(REPLIES, NREP);
    make_mic(mic, ref, NULL, N, DELAY, DELAY + 800, 10 * FS, 30);
    schedule(playing, N / CH, REPLIES, NREP);
    result_t r = run(ref, mic, playing, N, 15 * FS);
    int want = DELAY + 800 - 3 * MC_AEC_DEC;
    printf("delay change at 10 s (+50 ms): found %d (want %d) at %.1f s, ERLE %.1f dB, barge-ins %d (from 15 s: %d)\n",
           r.delay, want, (float)r.delay_at / FS, r.erle_end, r.fires, r.fires_after);
    CHECK(r.delay_at < 13 * FS, "new delay found only at %.1f s", (float)r.delay_at / FS);
    CHECK(abs(r.delay - want) <= MC_AEC_DEC, "delay %d after the change, want %d", r.delay, want);
    CHECK(r.erle_end >= 12.0f, "ERLE %.1f dB after the change", r.erle_end);
    CHECK(r.fires_after == 0, "%d false barge-ins once the new delay is learned", r.fires_after);
}

/* A small speaker driven hard: her echo is soft-clipped at `clip_at` (the linear filter cannot model it). */
static result_t distorted(float clip_at)
{
    rng = 4242;
    her_replies(REPLIES, NREP);
    make_mic(mic, ref, NULL, N, DELAY, DELAY, N, 30);
    for (int t = 0; t < N; t++) {
        mic[t] = clip_at * tanhf(mic[t] / clip_at);
    }
    schedule(playing, N / CH, REPLIES, NREP);
    return run(ref, mic, playing, N, 0);
}

static void test_distortion(void)
{
    result_t mild = distorted(12000), hard = distorted(6000);
    printf("distorted speaker: mild ERLE %.1f dB, false barge-ins %d (old detector %d); "
           "hard ERLE %.1f dB, false barge-ins %d (old detector %d)\n",
           mild.erle_end, mild.fires, mild.old_fires, hard.erle_end, hard.fires, hard.old_fires);
    CHECK(mild.fires == 0, "%d false barge-ins with a mildly distorted speaker", mild.fires);
}

static void test_no_reference(void)
{
    /* the playback side never writes: the microphone passes through (DC removed), nothing fires */
    static mc_aec_t a;
    mc_aec_init(&a);
    int16_t in[CH], out[CH];
    double diff = 0, pow_in = 0;
    for (int c = 0; c < 200; c++) {
        for (int i = 0; i < CH; i++) {
            in[i] = clip(1000 * sinf(2 * (float)M_PI * 440 * (float)(c * CH + i) / FS) + 200);
        }
        mc_aec_stat_t st;
        mc_aec_process(&a, in, out, CH, true, &st);
        if (c > 50) {
            for (int i = 0; i < CH; i++) {
                double x = in[i] - 200.0;
                diff += (out[i] - x) * (out[i] - x);
                pow_in += x * x;
            }
        }
        CHECK(!st.far && !st.dt, "no reference: far %d dt %d", st.far, st.dt);
    }
    printf("no reference: microphone passes through, error %.1f dB\n", 10 * log10(diff / pow_in + 1e-12));
    CHECK(diff / pow_in < 0.01, "pass-through error %.4f", diff / pow_in);
}

static void test_standby_gate(void)
{
    mc_barge_t b;
    mc_barge_init(&b);
    int opened = 0;
    for (int f = 0; f < 100; f++) { /* 10 s of a fan */
        opened += mc_barge_idle(&b, 300 + 30 * nrand());
    }
    CHECK(!opened, "the gate opened for steady noise");
    opened = mc_barge_idle(&b, 4000); /* a knock: one loud frame */
    opened += mc_barge_idle(&b, 310);
    CHECK(!opened, "the gate opened for a knock");
    int at = -1;
    for (int f = 0; f < 10 && at < 0; f++) { /* "Hey Mab Cat" */
        if (mc_barge_idle(&b, 1600 + 200 * nrand())) {
            at = f;
        }
    }
    printf("standby gate: noise floor %.0f, opened after %d ms of voice\n", b.floor, (at + 1) * 100);
    CHECK(at == MC_GATE_FRAMES - 1, "gate opened at frame %d", at);
    mc_barge_init(&b);
    opened = 0;
    for (int f = 0; f < 100; f++) { /* a loud room (TV): the gate needs a voice clearly above it */
        opened += mc_barge_idle(&b, 1500 + 150 * nrand());
    }
    CHECK(!opened, "the gate opened for a steady loud room");
}

int main(void)
{
    make_echo_path();
    test_no_reference();
    test_echo_only();
    test_barge_in();
    test_no_false_after_child();
    test_delay_change();
    test_distortion();
    test_standby_gate();
    if (failures) {
        printf("%d check(s) failed\n", failures);
        return 1;
    }
    printf("mc_aec: all checks passed\n");
    return 0;
}
