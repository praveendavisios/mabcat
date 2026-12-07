#include "mc_board.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "lvgl.h"
#include "lvgl_port.h" /* Waveshare: lvgl_port_lock / unlock (recursive) */
#include "mc_face.h"

static const char *TAG = "mc_board";

#define LOCK()   lvgl_port_lock(-1)
#define UNLOCK() lvgl_port_unlock()

#define BAR_H           100
#define BOARD_W         800
#define BOARD_H         380
#define MAX_STEPS       160
#define MAX_STEP_PTS    4000
#define MAX_INK_STROKES 40      /* the server accepts 40 strokes and 6000 points */
#define MAX_INK_PTS     1500    /* plenty for a 2-3 digit answer */
#define INK_MIN_DIST    3       /* keep a point every 3 px */
#define INK_WIDTH       12
#define INK_MARGIN      10      /* a stroke may start this far outside the answer box */
#define AUTO_WARN_MS    2500    /* pen up this long: "Sending your answer..." (a child may be thinking) */
#define AUTO_SEND_MS    4000    /* pen up this long: send it (Done sends at once) */
#define ANIM_MS         30
#define ANIM_UNITS      3       /* ~100 points a second: looks like writing */
#define MIC_BAR_W       160
#define CLEAR_AFTER_MS  1300    /* let the child see the cross before the ink goes */
#define SUMMARY_MS      3500
#define TOUCH_READ_MS   10      /* read the touch panel faster while the board is open */

#define C_FRAME  0x1c1d72
#define C_PAPER  0xfbfaf5
#define C_BOX    0xffffff
#define C_BOX_LN 0x94a3b8
#define C_INK    0x111827
#define C_TEXT   0xe6fdff
#define C_DARK   0x1d2b53
#define C_BRAND  0x3140c9
#define C_GOOD   0x16a34a
#define C_BAD    0xdc2626
#define C_STAR   0xffc83d
#define C_MIC    0x5ee08a

enum { OP_STROKE = 0, OP_DOT = 1 };

typedef struct {
    uint8_t op;
    uint8_t width;
    uint16_t n;       /* stroke: number of points */
    uint32_t first;   /* stroke: index of its first point in s_pts */
    uint32_t color;
    int16_t x, y, r;  /* dot */
} step_t;

typedef struct {
    int16_t x, y;
} pt_t;

typedef struct {
    int16_t x, y;
    uint32_t t; /* ms since the first point */
} ink_pt_t;

static mc_board_callbacks_t s_cb;

/* objects */
static lv_obj_t *s_root, *s_title, *s_item, *s_area, *s_note, *s_ask, *s_ask_lbl, *s_sum, *s_btns;
static lv_obj_t *s_mic, *s_mic_fill; /* microphone level under the problem (hands-free listening) */
/* the rough sheet: a smaller sum from the curriculum, worked step by step, over the left of the board */
#define ROUGH_LINES 4
static lv_obj_t *s_rough, *s_rough_title, *s_rough_line[ROUGH_LINES], *s_rough_turn, *s_rough_btn;
static int s_mic_shown = -2;
static lv_timer_t *s_anim, *s_idle, *s_clear, *s_close, *s_note_tmr;
static lv_indev_t *s_touch;

/* problem */
static bool s_open;
static char s_id[32];
static int16_t s_box[4] = {548, 24, 232, 232};
static step_t *s_steps;
static int s_nsteps;
static pt_t *s_pts;
static uint32_t s_npts;
static int32_t s_progress, s_total; /* animation units shown / in all */
static uint8_t s_mark;              /* 0 none, 1 tick, 2 cross */
static bool s_busy;                 /* waiting for the server: no new ink */
static bool s_next;                 /* the result said "next": keep the board as it is */
static int s_sum_correct = -1;

/* the child's ink */
static ink_pt_t *s_ink;
static uint32_t s_ink_start[MAX_INK_STROKES];
static int s_ink_strokes;
static uint32_t s_ink_n;
static bool s_drawing;
static bool s_idle_warned;            /* the idle timer has shown its warning; next fire sends */
static void idle_arm(void);
static uint32_t s_t0;

/* drawing context (LVGL task only) */
static lv_layer_t *s_L;
static int32_t s_ox, s_oy;
static lv_area_t s_clip;

/* ------------------------------------------------------------------ small helpers */

static const char *jstr(const cJSON *o, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

static double jnum(const cJSON *o, const char *key, double def)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsNumber(v) ? v->valuedouble : def;
}

static int clampi(double v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : (int)v;
}

static uint32_t parse_color(const char *s, uint32_t def)
{
    if (!s || s[0] != '#' || strlen(s) != 7) {
        return def;
    }
    char *end;
    unsigned long v = strtoul(s + 1, &end, 16);
    return *end ? def : (uint32_t)v;
}

/* The expression for the title in the built-in font: x for times, / for divide. */
static void ascii_expr(const char *in, char *out, size_t size)
{
    size_t o = 0;
    const unsigned char *p = (const unsigned char *)(in ? in : "");
    while (*p && o + 1 < size) {
        if (*p < 0x80) {
            out[o++] = (char)*p++;
        } else if (p[0] == 0xC3 && p[1] == 0x97) { /* U+00D7 multiplication sign */
            out[o++] = 'x';
            p += 2;
        } else if (p[0] == 0xC3 && p[1] == 0xB7) { /* U+00F7 division sign */
            out[o++] = '/';
            p += 2;
        } else if (p[0] == 0xE2 && p[1] == 0x88 && p[2] == 0x92) { /* U+2212 minus sign */
            out[o++] = '-';
            p += 3;
        } else { /* skip any other character */
            p++;
            while ((*p & 0xC0) == 0x80) {
                p++;
            }
        }
    }
    out[o] = '\0';
}

/* Only id-safe characters: the id goes back into a JSON string. */
static void copy_id(const char *in, char *out, size_t size)
{
    size_t o = 0;
    for (; in && *in && o + 1 < size; in++) {
        char c = *in;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-') {
            out[o++] = c;
        }
    }
    out[o] = '\0';
}

static bool same_id(const cJSON *m)
{
    char id[sizeof(s_id)];
    copy_id(jstr(m, "board_id"), id, sizeof(id));
    return s_open && !strcmp(id, s_id);
}

static int units(const step_t *s)
{
    return s->op == OP_STROKE ? s->n : 3; /* a dot grows in 3 ticks */
}

/* Redraw a part of the board (board units). */
static void inval(int x1, int y1, int x2, int y2)
{
    lv_area_t c;
    lv_obj_get_coords(s_area, &c);
    lv_area_t a = {c.x1 + x1, c.y1 + y1, c.x1 + x2, c.y1 + y2};
    lv_obj_invalidate_area(s_area, &a);
}

static void show(lv_obj_t *o, bool on)
{
    if (on) {
        lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    }
}

static void note_set(const char *text, uint32_t ms)
{
    lv_timer_pause(s_note_tmr);
    if (!text || !text[0]) {
        show(s_note, false);
        return;
    }
    lv_label_set_text(s_note, text);
    show(s_note, true);
    if (ms) {
        lv_timer_set_period(s_note_tmr, ms);
        lv_timer_reset(s_note_tmr);
        lv_timer_resume(s_note_tmr);
    }
}

/* ------------------------------------------------------------------ drawing (LVGL task) */

static bool visible(int32_t x1, int32_t y1, int32_t x2, int32_t y2)
{
    return x2 >= s_clip.x1 && x1 <= s_clip.x2 && y2 >= s_clip.y1 && y1 <= s_clip.y2;
}

static void disc(int cx, int cy, int r, uint32_t color)
{
    if (r <= 0 || !visible(s_ox + cx - r, s_oy + cy - r, s_ox + cx + r, s_oy + cy + r)) {
        return;
    }
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = lv_color_hex(color);
    d.bg_opa = LV_OPA_COVER;
    d.radius = LV_RADIUS_CIRCLE;
    lv_area_t a = {s_ox + cx - r, s_oy + cy - r, s_ox + cx + r, s_oy + cy + r};
    lv_draw_rect(s_L, &d, &a);
}

/* One line segment with round ends. Segments outside the area being redrawn are skipped here,
 * because LVGL would queue (and clip) every one of them. */
static void seg(int x1, int y1, int x2, int y2, int w, uint32_t color)
{
    int32_t ax1 = s_ox + LV_MIN(x1, x2) - w, ax2 = s_ox + LV_MAX(x1, x2) + w;
    int32_t ay1 = s_oy + LV_MIN(y1, y2) - w, ay2 = s_oy + LV_MAX(y1, y2) + w;
    if (!visible(ax1, ay1, ax2, ay2)) {
        return;
    }
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.p1.x = s_ox + x1;
    d.p1.y = s_oy + y1;
    d.p2.x = s_ox + x2;
    d.p2.y = s_oy + y2;
    d.width = w;
    d.color = lv_color_hex(color);
    d.opa = LV_OPA_COVER;
    d.round_start = 1;
    d.round_end = 1;
    lv_draw_line(s_L, &d);
}

static void polyline(const pt_t *p, int n, int w, uint32_t color)
{
    if (n == 1) {
        disc(p[0].x, p[0].y, w / 2, color);
    }
    for (int i = 1; i < n; i++) {
        seg(p[i - 1].x, p[i - 1].y, p[i].x, p[i].y, w, color);
    }
}

static void star(int cx, int cy, int R, uint32_t color)
{
    static const int8_t U[10][2] = {{0, -100}, {22, -31}, {95, -31}, {36, 12}, {59, 81},
                                    {0, 38},   {-59, 81}, {-36, 12}, {-95, -31}, {-22, -31}};
    if (!visible(s_ox + cx - R, s_oy + cy - R, s_ox + cx + R, s_oy + cy + R)) {
        return;
    }
    lv_draw_triangle_dsc_t d;
    lv_draw_triangle_dsc_init(&d);
    d.bg_color = lv_color_hex(color);
    d.bg_opa = LV_OPA_COVER;
    for (int i = 0; i < 10; i++) {
        int j = (i + 1) % 10;
        d.p[0].x = s_ox + cx;
        d.p[0].y = s_oy + cy;
        d.p[1].x = s_ox + cx + U[i][0] * R / 100;
        d.p[1].y = s_oy + cy + U[i][1] * R / 100;
        d.p[2].x = s_ox + cx + U[j][0] * R / 100;
        d.p[2].y = s_oy + cy + U[j][1] * R / 100;
        lv_draw_triangle(s_L, &d);
    }
}

static void draw_board(lv_event_t *e)
{
    s_L = lv_event_get_layer(e);
    lv_area_t c;
    lv_obj_get_coords(s_area, &c);
    s_ox = c.x1;
    s_oy = c.y1;
    s_clip = s_L->_clip_area;

    if (s_sum_correct >= 0) { /* end of the round: stars */
        int n = LV_MIN(s_sum_correct, 10);
        int gap = 72, x0 = BOARD_W / 2 - (n - 1) * gap / 2;
        for (int i = 0; i < n; i++) {
            star(x0 + i * gap, 130, 32, C_STAR);
        }
        return;
    }

    /* answer box */
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = lv_color_hex(C_BOX);
    d.bg_opa = LV_OPA_COVER;
    d.radius = 18;
    d.border_width = 3;
    d.border_color = lv_color_hex(C_BOX_LN);
    d.border_opa = LV_OPA_COVER;
    lv_area_t a = {s_ox + s_box[0], s_oy + s_box[1], s_ox + s_box[0] + s_box[2] - 1, s_oy + s_box[1] + s_box[3] - 1};
    if (visible(a.x1, a.y1, a.x2, a.y2)) {
        lv_draw_rect(s_L, &d, &a);
    }

    /* Mab Cat's writing, as far as the animation has got */
    int32_t left = s_progress;
    for (int i = 0; i < s_nsteps && left > 0; i++) {
        const step_t *st = &s_steps[i];
        int n = units(st);
        if (st->op == OP_STROKE) {
            polyline(&s_pts[st->first], LV_MIN(n, left), st->width, st->color);
        } else {
            disc(st->x, st->y, left >= n ? st->r : st->r * left / n, st->color);
        }
        left -= n;
    }

    /* the child's ink */
    for (int k = 0; k < s_ink_strokes; k++) {
        uint32_t a0 = s_ink_start[k], b0 = k + 1 < s_ink_strokes ? s_ink_start[k + 1] : s_ink_n;
        if (b0 == a0 + 1) {
            disc(s_ink[a0].x, s_ink[a0].y, INK_WIDTH / 2, C_INK);
        }
        for (uint32_t i = a0 + 1; i < b0; i++) {
            seg(s_ink[i - 1].x, s_ink[i - 1].y, s_ink[i].x, s_ink[i].y, INK_WIDTH, C_INK);
        }
    }

    /* tick or cross */
    int mx = s_box[0] + s_box[2] - 34, my = s_box[1] + 34;
    if (s_mark == 1) {
        seg(mx - 26, my, mx - 8, my + 20, 12, C_GOOD);
        seg(mx - 8, my + 20, mx + 26, my - 24, 12, C_GOOD);
    } else if (s_mark == 2) {
        seg(mx - 20, my - 20, mx + 20, my + 20, 12, C_BAD);
        seg(mx + 20, my - 20, mx - 20, my + 20, 12, C_BAD);
    }
}

static void inval_mark(void)
{
    int mx = s_box[0] + s_box[2] - 34, my = s_box[1] + 34;
    inval(mx - 42, my - 42, mx + 42, my + 42);
}

/* ------------------------------------------------------------------ steps */

static void anim_tick(lv_timer_t *t)
{
    (void)t;
    int32_t old = s_progress;
    s_progress = LV_MIN(s_total, s_progress + ANIM_UNITS);
    int32_t u0 = 0;
    for (int i = 0; i < s_nsteps && u0 < s_progress; i++) { /* redraw only what just appeared */
        const step_t *st = &s_steps[i];
        int n = units(st);
        if (u0 + n > old) {
            if (st->op == OP_STROKE) {
                int a = LV_MAX(0, old - u0 - 1), b = LV_MIN(n, s_progress - u0);
                int x1 = INT16_MAX, y1 = INT16_MAX, x2 = INT16_MIN, y2 = INT16_MIN;
                for (int k = a; k < b; k++) {
                    const pt_t *p = &s_pts[st->first + k];
                    x1 = LV_MIN(x1, p->x);
                    y1 = LV_MIN(y1, p->y);
                    x2 = LV_MAX(x2, p->x);
                    y2 = LV_MAX(y2, p->y);
                }
                int w = st->width / 2 + 2;
                if (b > a) {
                    inval(x1 - w, y1 - w, x2 + w, y2 + w);
                }
            } else {
                inval(st->x - st->r - 1, st->y - st->r - 1, st->x + st->r + 1, st->y + st->r + 1);
            }
        }
        u0 += n;
    }
    if (s_progress >= s_total) {
        lv_timer_pause(s_anim);
    }
}

static void add_steps(const cJSON *arr)
{
    const cJSON *it;
    cJSON_ArrayForEach(it, arr)
    {
        if (s_nsteps >= MAX_STEPS) {
            ESP_LOGW(TAG, "too many board steps");
            break;
        }
        const char *op = jstr(it, "op");
        step_t st = {0};
        st.color = parse_color(jstr(it, "color"), C_DARK);
        if (op && !strcmp(op, "stroke")) {
            const cJSON *pts = cJSON_GetObjectItemCaseSensitive(it, "points");
            st.op = OP_STROKE;
            st.first = s_npts;
            st.width = (uint8_t)clampi(jnum(it, "width", 9), 1, 40);
            const cJSON *p;
            cJSON_ArrayForEach(p, pts)
            {
                if (s_npts >= MAX_STEP_PTS || !cJSON_IsArray(p) || cJSON_GetArraySize(p) < 2) {
                    continue;
                }
                s_pts[s_npts].x = (int16_t)clampi(cJSON_GetArrayItem(p, 0)->valuedouble, 0, BOARD_W);
                s_pts[s_npts].y = (int16_t)clampi(cJSON_GetArrayItem(p, 1)->valuedouble, 0, BOARD_H);
                s_npts++;
                st.n++;
            }
            if (!st.n) {
                continue;
            }
        } else if (op && !strcmp(op, "dot")) {
            st.op = OP_DOT;
            st.x = (int16_t)clampi(jnum(it, "x", 0), 0, BOARD_W);
            st.y = (int16_t)clampi(jnum(it, "y", 0), 0, BOARD_H);
            st.r = (int16_t)clampi(jnum(it, "r", 10), 1, 60);
        } else {
            continue; /* a step type this firmware does not know yet */
        }
        s_steps[s_nsteps++] = st;
        s_total += units(&st);
    }
    if (s_progress < s_total) {
        lv_timer_resume(s_anim);
    }
}

/* ------------------------------------------------------------------ the child's ink (LVGL task) */

static void clear_ink(void)
{
    s_ink_n = 0;
    s_ink_strokes = 0;
    s_drawing = false;
    lv_timer_pause(s_idle);
    lv_obj_invalidate(s_area);
}

static bool board_point(lv_point_t *p)
{
    lv_indev_t *in = lv_indev_active();
    if (!in) {
        return false;
    }
    lv_indev_get_point(in, p);
    lv_area_t c;
    lv_obj_get_coords(s_area, &c);
    p->x = LV_CLAMP(0, p->x - c.x1, BOARD_W - 1);
    p->y = LV_CLAMP(0, p->y - c.y1, BOARD_H - 1);
    return true;
}

static bool in_box(const lv_point_t *p)
{
    return p->x >= s_box[0] - INK_MARGIN && p->x <= s_box[0] + s_box[2] + INK_MARGIN && p->y >= s_box[1] - INK_MARGIN &&
           p->y <= s_box[1] + s_box[3] + INK_MARGIN;
}

static void add_ink(const lv_point_t *p, bool new_stroke)
{
    ink_pt_t *q = &s_ink[s_ink_n++];
    q->x = (int16_t)p->x;
    q->y = (int16_t)p->y;
    q->t = lv_tick_elaps(s_t0);
    int w = INK_WIDTH / 2 + 2;
    if (new_stroke) {
        inval(p->x - w, p->y - w, p->x + w, p->y + w);
    } else {
        const ink_pt_t *o = q - 1;
        inval(LV_MIN(o->x, q->x) - w, LV_MIN(o->y, q->y) - w, LV_MAX(o->x, q->x) + w, LV_MAX(o->y, q->y) + w);
    }
}

static void submit(void)
{
    lv_timer_pause(s_idle);
    if (!s_open || s_busy || s_drawing || s_sum_correct >= 0) {
        return;
    }
    if (!s_ink_n) {
        note_set("Write your answer in the box", 2000);
        return;
    }
    s_busy = true;
    note_set("Mab Cat is reading...", 0);
    if (s_cb.on_submit) {
        s_cb.on_submit(s_cb.ctx);
    }
}

static void area_event(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_point_t p;
    if (code == LV_EVENT_PRESSED) {
        if (!s_open || s_busy || s_sum_correct >= 0 || !board_point(&p)) {
            return;
        }
        if (!in_box(&p)) {
            note_set("Write your answer in the box", 1500);
            return;
        }
        if (s_ink_strokes >= MAX_INK_STROKES || s_ink_n + 2 > MAX_INK_PTS) {
            return; /* full: Done or Clear */
        }
        lv_timer_pause(s_idle);
        if (s_idle_warned) { /* still writing: not sending yet */
            s_idle_warned = false;
            note_set(NULL, 0);
        }
        if (!s_ink_n) {
            s_t0 = lv_tick_get();
        }
        s_ink_start[s_ink_strokes++] = s_ink_n;
        add_ink(&p, true);
        s_drawing = true;
    } else if (code == LV_EVENT_PRESSING) {
        if (!s_drawing || s_ink_n >= MAX_INK_PTS || !board_point(&p)) {
            return;
        }
        const ink_pt_t *q = &s_ink[s_ink_n - 1];
        int dx = p.x - q->x, dy = p.y - q->y;
        if (dx * dx + dy * dy >= INK_MIN_DIST * INK_MIN_DIST) {
            add_ink(&p, false);
        }
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        if (s_drawing) {
            s_drawing = false;
            idle_arm();
        }
    }
}

/* ------------------------------------------------------------------ timers and buttons (LVGL task) */

static void idle_arm(void)
{
    s_idle_warned = false;
    lv_timer_set_period(s_idle, AUTO_WARN_MS);
    lv_timer_reset(s_idle);
    lv_timer_resume(s_idle);
}

static void idle_fire(lv_timer_t *t)
{
    if (!s_idle_warned) { /* first the warning, then (if she still does not write) send */
        s_idle_warned = true;
        note_set("Sending your answer... keep writing if you're not done", AUTO_SEND_MS - AUTO_WARN_MS);
        lv_timer_set_period(t, AUTO_SEND_MS - AUTO_WARN_MS);
        lv_timer_reset(t);
        return;
    }
    lv_timer_pause(t);
    submit();
}

static void clear_fire(lv_timer_t *t)
{
    lv_timer_pause(t);
    s_mark = 0;
    clear_ink();
    if (!s_next) {
        s_busy = false; /* try again */
    }
}

static void note_fire(lv_timer_t *t)
{
    lv_timer_pause(t);
    show(s_note, false);
}

static void rough_hide(void)
{
    if (s_rough) {
        show(s_rough, false);
    }
}

static void reset_problem(void)
{
    rough_hide();
    s_nsteps = 0;
    s_npts = 0;
    s_progress = s_total = 0;
    s_mark = 0;
    s_busy = false;
    s_next = false;
    s_sum_correct = -1;
    s_ink_n = 0;
    s_ink_strokes = 0;
    s_drawing = false;
    lv_timer_pause(s_anim);
    lv_timer_pause(s_idle);
    lv_timer_pause(s_clear);
    lv_timer_pause(s_close);
    show(s_ask, false);
    show(s_sum, false);
    show(s_btns, true);
    note_set(NULL, 0);
    lv_obj_invalidate(s_area);
}

static void hide_board(void)
{
    if (!s_root) {
        return;
    }
    reset_problem();
    s_open = false;
    s_id[0] = '\0';
    show(s_root, false);
    mc_face_set_visible(true);
    if (s_touch) {
        lv_timer_set_period(lv_indev_get_read_timer(s_touch), LV_DEF_REFR_PERIOD);
    }
}

static void close_fire(lv_timer_t *t)
{
    lv_timer_pause(t);
    hide_board();
}

static void clear_clicked(lv_event_t *e)
{
    (void)e;
    if (s_open && !s_busy) {
        clear_ink();
    }
}

static void done_clicked(lv_event_t *e)
{
    (void)e;
    submit();
}

static void close_clicked(lv_event_t *e)
{
    (void)e;
    if (s_sum_correct >= 0) {
        hide_board(); /* the stars are showing: just go back to the face */
    } else if (s_cb.on_close) {
        s_cb.on_close(s_cb.ctx);
    }
}

static void answer_clicked(lv_event_t *e)
{
    bool yes = (bool)(intptr_t)lv_event_get_user_data(e);
    show(s_ask, false);
    if (s_cb.on_confirm) {
        s_cb.on_confirm(s_cb.ctx, yes);
    }
}

static void face_clicked(lv_event_t *e)
{
    (void)e;
    if (s_cb.on_face_tap) {
        s_cb.on_face_tap(s_cb.ctx);
    }
}

/* ------------------------------------------------------------------ build */

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_label_set_text(l, "");
    return l;
}

static lv_obj_t *button(lv_obj_t *parent, const char *text, int w, int h, uint32_t bg, uint32_t fg, lv_event_cb_t cb,
                        void *user)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
    lv_obj_set_style_radius(b, 18, 0);
    lv_obj_set_style_border_width(b, bg == C_BOX ? 2 : 0, 0);
    lv_obj_set_style_border_color(b, lv_color_hex(C_BOX_LN), 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, user);
    lv_obj_t *l = label(b, &lv_font_montserrat_24, fg);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    return b;
}

static void my_turn_clicked(lv_event_t *e)
{
    (void)e;
    rough_hide(); /* the child writes their own answer now */
}

static void rough_build(void)
{
    s_rough = lv_obj_create(s_area);
    lv_obj_remove_style_all(s_rough);
    lv_obj_set_pos(s_rough, 4, 12); /* over the problem and its counting dots, left of the answer box */
    lv_obj_set_size(s_rough, 532, BOARD_H - 24);
    lv_obj_set_style_bg_color(s_rough, lv_color_hex(0xfffdf2), 0);
    lv_obj_set_style_bg_opa(s_rough, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_rough, 20, 0);
    lv_obj_set_style_clip_corner(s_rough, true, 0);
    lv_obj_set_style_border_width(s_rough, 3, 0);
    lv_obj_set_style_border_color(s_rough, lv_color_hex(C_BOX_LN), 0);
    lv_obj_set_style_shadow_width(s_rough, 12, 0);
    lv_obj_set_style_shadow_opa(s_rough, LV_OPA_20, 0);
    lv_obj_remove_flag(s_rough, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_rough, LV_OBJ_FLAG_CLICKABLE); /* no ink under the sheet */
    for (int y = 60; y < BOARD_H - 40; y += 46) { /* ruled lines, and a red margin */
        lv_obj_t *r = lv_obj_create(s_rough);
        lv_obj_remove_style_all(r);
        lv_obj_set_pos(r, 4, y);
        lv_obj_set_size(r, 522, 2);
        lv_obj_set_style_bg_color(r, lv_color_hex(0xc9d8f0), 0);
        lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
        lv_obj_remove_flag(r, LV_OBJ_FLAG_CLICKABLE);
    }
    lv_obj_t *mg = lv_obj_create(s_rough);
    lv_obj_remove_style_all(mg);
    lv_obj_set_pos(mg, 40, 0);
    lv_obj_set_size(mg, 2, BOARD_H);
    lv_obj_set_style_bg_color(mg, lv_color_hex(0xf3b4b4), 0);
    lv_obj_set_style_bg_opa(mg, LV_OPA_COVER, 0);
    lv_obj_remove_flag(mg, LV_OBJ_FLAG_CLICKABLE);
    s_rough_title = label(s_rough, &lv_font_montserrat_24, C_BRAND);
    lv_obj_set_pos(s_rough_title, 54, 18);
    for (int i = 0; i < ROUGH_LINES; i++) {
        s_rough_line[i] = label(s_rough, &lv_font_montserrat_32, C_DARK);
        lv_obj_set_pos(s_rough_line[i], 54, 66 + i * 46);
    }
    s_rough_turn = label(s_rough, &lv_font_montserrat_32, 0xc2410c);
    lv_obj_set_pos(s_rough_turn, 54, 66 + ROUGH_LINES * 46 - 2); /* under the 4th line */
    s_rough_btn = button(s_rough, "My turn", 150, 60, C_BRAND, C_TEXT, my_turn_clicked, NULL);
    lv_obj_set_pos(s_rough_btn, 532 - 150 - 14, BOARD_H - 24 - 60 - 8);
    lv_obj_add_flag(s_rough, LV_OBJ_FLAG_HIDDEN);
}

static void line_opa(void *obj, int32_t v)
{
    lv_obj_set_style_text_opa(obj, (lv_opa_t)v, 0);
}

static void fade_in(lv_obj_t *o, uint32_t delay)
{
    lv_anim_delete(o, line_opa);
    lv_obj_set_style_text_opa(o, LV_OPA_TRANSP, 0);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, o);
    lv_anim_set_exec_cb(&a, line_opa);
    lv_anim_set_values(&a, 0, 255);
    lv_anim_set_duration(&a, 350);
    lv_anim_set_delay(&a, delay);
    lv_anim_start(&a);
}

void mc_board_init(const mc_board_callbacks_t *cb)
{
    if (cb) {
        s_cb = *cb;
    }
    s_steps = heap_caps_calloc(MAX_STEPS, sizeof(step_t), MALLOC_CAP_SPIRAM);
    s_pts = heap_caps_calloc(MAX_STEP_PTS, sizeof(pt_t), MALLOC_CAP_SPIRAM);
    s_ink = heap_caps_calloc(MAX_INK_PTS, sizeof(ink_pt_t), MALLOC_CAP_SPIRAM);
    if (!s_steps || !s_pts || !s_ink) {
        ESP_LOGE(TAG, "no memory for the board: math practice works by voice only");
        free(s_steps);
        free(s_pts);
        free(s_ink);
        s_steps = NULL;
        s_pts = NULL;
        s_ink = NULL;
        return;
    }

    LOCK();
    lv_obj_t *scr = lv_screen_active();
    s_root = lv_obj_create(scr);
    lv_obj_remove_style_all(s_root);
    lv_obj_set_size(s_root, BOARD_W, BAR_H + BOARD_H);
    lv_obj_set_pos(s_root, 0, 0);
    lv_obj_set_style_bg_color(s_root, lv_color_hex(C_FRAME), 0);
    lv_obj_set_style_bg_opa(s_root, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_to_index(s_root, -2); /* above the face, captions and quiz; below mc_ui's notice (its last object) */

    /* top bar: small face, the problem, "1 / 5", close */
    lv_obj_t *mini = mc_face_create_mini(s_root, 140);
    lv_obj_set_pos(mini, 14, 8);
    lv_obj_add_event_cb(mini, face_clicked, LV_EVENT_CLICKED, NULL);

    s_title = label(s_root, &lv_font_montserrat_48, C_TEXT);
    lv_obj_set_width(s_title, 420);
    lv_label_set_long_mode(s_title, LV_LABEL_LONG_CLIP);
    lv_obj_align(s_title, LV_ALIGN_LEFT_MID, 176, -(BOARD_H / 2)); /* centred in the bar */

    s_item = label(s_root, &lv_font_montserrat_24, C_TEXT);
    lv_obj_set_style_bg_color(s_item, lv_color_hex(C_BRAND), 0);
    lv_obj_set_style_bg_opa(s_item, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_item, 20, 0);
    lv_obj_set_style_pad_hor(s_item, 16, 0);
    lv_obj_set_style_pad_ver(s_item, 6, 0);
    lv_obj_align(s_item, LV_ALIGN_TOP_RIGHT, -110, 32);

    /* mic level: a slim bar under the problem while Mab Cat listens */
    s_mic = lv_obj_create(s_root);
    lv_obj_remove_style_all(s_mic);
    lv_obj_set_size(s_mic, MIC_BAR_W, 8);
    lv_obj_set_pos(s_mic, 178, 86);
    lv_obj_set_style_radius(s_mic, 4, 0);
    lv_obj_set_style_bg_color(s_mic, lv_color_hex(C_BRAND), 0);
    lv_obj_set_style_bg_opa(s_mic, LV_OPA_COVER, 0);
    lv_obj_set_style_clip_corner(s_mic, true, 0);
    lv_obj_remove_flag(s_mic, LV_OBJ_FLAG_CLICKABLE);
    s_mic_fill = lv_obj_create(s_mic);
    lv_obj_remove_style_all(s_mic_fill);
    lv_obj_set_size(s_mic_fill, 0, 8);
    lv_obj_set_style_bg_color(s_mic_fill, lv_color_hex(C_MIC), 0);
    lv_obj_set_style_bg_opa(s_mic_fill, LV_OPA_COVER, 0);
    lv_obj_add_flag(s_mic, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *close = button(s_root, LV_SYMBOL_CLOSE, 76, 76, C_BOX, C_DARK, close_clicked, NULL);
    lv_obj_set_style_radius(close, LV_RADIUS_CIRCLE, 0);
    lv_obj_align(close, LV_ALIGN_TOP_RIGHT, -14, 12);

    /* the board itself: everything is drawn by draw_board; the child writes on it */
    s_area = lv_obj_create(s_root);
    lv_obj_remove_style_all(s_area);
    lv_obj_set_pos(s_area, 0, BAR_H);
    lv_obj_set_size(s_area, BOARD_W, BOARD_H);
    lv_obj_set_style_bg_color(s_area, lv_color_hex(C_PAPER), 0);
    lv_obj_set_style_bg_opa(s_area, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_area, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(s_area, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_flag(s_area, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_add_event_cb(s_area, draw_board, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_add_event_cb(s_area, area_event, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_area, area_event, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(s_area, area_event, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s_area, area_event, LV_EVENT_PRESS_LOST, NULL);

    /* Clear / Done under the answer box */
    s_btns = lv_obj_create(s_area);
    lv_obj_remove_style_all(s_btns);
    lv_obj_set_size(s_btns, 232, 80);
    lv_obj_set_pos(s_btns, 548, 272);
    lv_obj_set_flex_flow(s_btns, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(s_btns, 12, 0);
    lv_obj_remove_flag(s_btns, LV_OBJ_FLAG_SCROLLABLE);
    button(s_btns, "Clear", 110, 76, C_BOX, C_DARK, clear_clicked, NULL);
    button(s_btns, LV_SYMBOL_OK " Done", 110, 76, C_BRAND, C_TEXT, done_clicked, NULL);

    /* a short line at the bottom left */
    s_note = label(s_area, &lv_font_montserrat_24, C_DARK);
    lv_obj_set_width(s_note, 500);
    lv_label_set_long_mode(s_note, LV_LABEL_LONG_WRAP);
    lv_obj_set_pos(s_note, 24, 300);
    lv_obj_add_flag(s_note, LV_OBJ_FLAG_HIDDEN);

    /* "Did you write 7?"  Yes / No */
    s_ask = lv_obj_create(s_area);
    lv_obj_remove_style_all(s_ask);
    lv_obj_set_pos(s_ask, 24, 276);
    lv_obj_set_size(s_ask, 480, 84);
    lv_obj_set_style_bg_color(s_ask, lv_color_hex(C_BOX), 0);
    lv_obj_set_style_bg_opa(s_ask, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_ask, 16, 0);
    lv_obj_set_style_border_width(s_ask, 2, 0);
    lv_obj_set_style_border_color(s_ask, lv_color_hex(C_BOX_LN), 0);
    lv_obj_set_style_pad_all(s_ask, 10, 0);
    lv_obj_set_style_pad_column(s_ask, 12, 0);
    lv_obj_set_flex_flow(s_ask, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_ask, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(s_ask, LV_OBJ_FLAG_SCROLLABLE);
    s_ask_lbl = label(s_ask, &lv_font_montserrat_24, C_DARK);
    lv_obj_set_flex_grow(s_ask_lbl, 1);
    button(s_ask, "Yes", 96, 60, C_BRAND, C_TEXT, answer_clicked, (void *)(intptr_t) true);
    button(s_ask, "No", 96, 60, C_BOX, C_DARK, answer_clicked, (void *)(intptr_t) false);
    lv_obj_add_flag(s_ask, LV_OBJ_FLAG_HIDDEN);

    /* end of the round: "4 / 5" under the stars */
    s_sum = label(s_area, &lv_font_montserrat_48, C_DARK);
    lv_obj_align(s_sum, LV_ALIGN_TOP_MID, 0, 210);
    lv_obj_add_flag(s_sum, LV_OBJ_FLAG_HIDDEN);

    rough_build();

    s_anim = lv_timer_create(anim_tick, ANIM_MS, NULL);
    lv_timer_pause(s_anim);
    s_idle = lv_timer_create(idle_fire, AUTO_WARN_MS, NULL);
    lv_timer_pause(s_idle);
    s_clear = lv_timer_create(clear_fire, CLEAR_AFTER_MS, NULL);
    lv_timer_pause(s_clear);
    s_close = lv_timer_create(close_fire, SUMMARY_MS, NULL);
    lv_timer_pause(s_close);
    s_note_tmr = lv_timer_create(note_fire, 1500, NULL);
    lv_timer_pause(s_note_tmr);

    for (lv_indev_t *in = lv_indev_get_next(NULL); in; in = lv_indev_get_next(in)) {
        if (lv_indev_get_type(in) == LV_INDEV_TYPE_POINTER) {
            s_touch = in;
            break;
        }
    }
    UNLOCK();
}

/* ------------------------------------------------------------------ public (any task) */

void mc_board_show(const cJSON *m)
{
    if (!s_root) {
        return;
    }
    LOCK();
    reset_problem();
    copy_id(jstr(m, "board_id"), s_id, sizeof(s_id));
    const cJSON *box = cJSON_GetObjectItemCaseSensitive(m, "answer_box");
    if (cJSON_IsArray(box) && cJSON_GetArraySize(box) == 4) {
        s_box[0] = (int16_t)clampi(cJSON_GetArrayItem(box, 0)->valuedouble, 0, BOARD_W - 40);
        s_box[1] = (int16_t)clampi(cJSON_GetArrayItem(box, 1)->valuedouble, 0, BOARD_H - 40);
        s_box[2] = (int16_t)clampi(cJSON_GetArrayItem(box, 2)->valuedouble, 40, BOARD_W - s_box[0]);
        s_box[3] = (int16_t)clampi(cJSON_GetArrayItem(box, 3)->valuedouble, 40, BOARD_H - s_box[1]);
    }
    char buf[48];
    ascii_expr(jstr(m, "expression"), buf, sizeof(buf));
    lv_label_set_text(s_title, buf);
    int item = (int)jnum(m, "item", 0), total = (int)jnum(m, "total", 0);
    if (item > 0 && total > 1) { /* one asked problem: no "1 / 1" */
        snprintf(buf, sizeof(buf), "%d / %d", item, total);
        lv_label_set_text(s_item, buf);
        show(s_item, true);
    } else {
        show(s_item, false);
    }
    if (!s_open) {
        s_open = true;
        show(s_root, true);
        mc_face_set_visible(false); /* nothing is drawn under the board */
        if (s_touch) {
            lv_timer_set_period(lv_indev_get_read_timer(s_touch), TOUCH_READ_MS);
        }
    }
    add_steps(cJSON_GetObjectItemCaseSensitive(m, "steps"));
    UNLOCK();
}

bool mc_board_result(const cJSON *m)
{
    if (!s_root) {
        return false;
    }
    bool next = false;
    LOCK();
    if (same_id(m)) {
        const char *support = jstr(m, "support");
        if (!support || strcmp(support, "walk")) { /* working it out together: the paper stays */
            rough_hide();
        }
        const char *status = jstr(m, "status");
        status = status ? status : "";
        s_busy = false;
        note_set(NULL, 0);
        if (!strcmp(status, "confirm")) {
            char buf[48];
            const char *read = jstr(m, "read");
            snprintf(buf, sizeof(buf), "Did you write %.8s?", read ? read : "that");
            lv_label_set_text(s_ask_lbl, buf);
            show(s_ask, true);
            s_busy = true; /* until Yes / No */
        } else if (!strcmp(status, "unavailable")) {
            note_set("Say the answer out loud", 0);
        } else {
            bool correct = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(m, "correct"));
            next = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(m, "next"));
            if (next && !correct) {
                clear_ink(); /* Mab Cat writes the answer in a clean box */
            }
            if (correct) {
                s_mark = 1;
            } else if (strcmp(status, "unreadable")) {
                s_mark = 2;
            } else {
                note_set("Write it again, nice and big", 2500);
            }
            inval_mark();
            if (next) {
                s_next = true;
                s_busy = true; /* until the next board_show */
                show(s_btns, false);
            }
            add_steps(cJSON_GetObjectItemCaseSensitive(m, "steps"));
            if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(m, "clear"))) {
                s_busy = true; /* the child sees the cross, then the ink goes and they try again */
                lv_timer_reset(s_clear);
                lv_timer_resume(s_clear);
            }
        }
    }
    UNLOCK();
    return next;
}

void mc_board_hint(const cJSON *m)
{
    if (!s_root) {
        return;
    }
    LOCK();
    if (same_id(m)) {
        rough_hide();
        add_steps(cJSON_GetObjectItemCaseSensitive(m, "steps"));
    }
    UNLOCK();
}

void mc_board_rough(const cJSON *m)
{
    if (!s_root || !s_rough) {
        return;
    }
    LOCK();
    if (same_id(m)) {
        char buf[48];
        /* the title is in the child's language: the built-in font shows it only when it is English */
        const char *title = jstr(m, "title");
        bool latin = title && *title;
        for (const char *c = title; latin && *c; c++) {
            latin = (unsigned char)*c < 0x80;
        }
        bool walk = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(m, "walk"));
        bool open = !lv_obj_has_flag(s_rough, LV_OBJ_FLAG_HIDDEN);
        /* working it out together: lines already on the paper stay; only the new ones are written in */
        int keep = walk && open ? (int)jnum(m, "new_from", 0) : 0;
        lv_label_set_text(s_rough_title, latin ? title : walk ? "Step by step" : "Rough sheet");
        if (!keep) {
            fade_in(s_rough_title, 100);
        }
        uint32_t delay = keep ? 150 : 500;
        int n = 0;
        const cJSON *it;
        cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(m, "lines"))
        {
            if (n < ROUGH_LINES && cJSON_IsString(it)) {
                ascii_expr(it->valuestring, buf, sizeof(buf));
                lv_obj_set_style_text_font(s_rough_line[n], strlen(buf) > 24 ? &lv_font_montserrat_24
                                                                             : &lv_font_montserrat_32, 0);
                lv_label_set_text(s_rough_line[n], buf);
                show(s_rough_line[n], true);
                if (n >= keep) {
                    fade_in(s_rough_line[n], delay);
                    delay += walk ? 500 : 1000; /* one step at a time, as Mab Cat says it */
                } else {
                    lv_anim_delete(s_rough_line[n], line_opa);
                    lv_obj_set_style_text_opa(s_rough_line[n], LV_OPA_COVER, 0);
                }
                n++;
            }
        }
        for (int i = n; i < ROUGH_LINES; i++) {
            show(s_rough_line[i], false);
        }
        char turn[64];
        ascii_expr(jstr(m, "your_turn"), buf, sizeof(buf));
        if (buf[0]) {
            snprintf(turn, sizeof(turn), "Your turn: %s", buf);
        } else {
            snprintf(turn, sizeof(turn), "Your turn!");
        }
        lv_label_set_text(s_rough_turn, turn);
        show(s_rough_turn, buf[0] || !walk); /* the end of working it out: no "your turn" */
        fade_in(s_rough_turn, delay + 300);
        show(s_rough_btn, !walk); /* together, the child answers each step: no My turn */
        show(s_rough, true);
    }
    UNLOCK();
}

void mc_board_close(const cJSON *m)
{
    if (!s_root) {
        return;
    }
    LOCK();
    const cJSON *sum = m ? cJSON_GetObjectItemCaseSensitive(m, "summary") : NULL;
    int total = (int)jnum(sum, "total", 0), correct = (int)jnum(sum, "correct", 0);
    if (s_open && total > 0) {
        reset_problem();
        s_sum_correct = LV_CLAMP(0, correct, total);
        s_busy = true;
        char buf[32];
        snprintf(buf, sizeof(buf), "%d / %d", s_sum_correct, total);
        lv_label_set_text(s_sum, buf);
        show(s_sum, true);
        show(s_btns, false);
        lv_label_set_text(s_title, correct * 2 >= total ? "Well done!" : "Good try!");
        show(s_item, false);
        lv_timer_reset(s_close);
        lv_timer_resume(s_close);
    } else {
        hide_board();
    }
    UNLOCK();
}

void mc_board_reset(void)
{
    if (!s_root) {
        return;
    }
    LOCK();
    hide_board();
    UNLOCK();
}

void mc_board_set_level(int level)
{
    if (!s_root) {
        return;
    }
    level = level < 0 ? -1 : level > 100 ? 100 : level;
    if (level == s_mic_shown || (level >= 0 && s_mic_shown >= 0 && abs(level - s_mic_shown) < 4)) {
        return; /* no visible change: no redraw */
    }
    LOCK();
    show(s_mic, level >= 0);
    if (level >= 0) {
        /* peaks of quiet speech are ~10-30: stretch them so the bar moves when the child talks */
        int w = level * 3 > 100 ? MIC_BAR_W : MIC_BAR_W * level * 3 / 100;
        lv_obj_set_width(s_mic_fill, w);
    }
    s_mic_shown = level;
    UNLOCK();
}

bool mc_board_ready(void)
{
    return s_root != NULL;
}

bool mc_board_active(void)
{
    return s_open;
}

void mc_board_id(char *buf, size_t size)
{
    LOCK();
    snprintf(buf, size, "%s", s_open ? s_id : "");
    UNLOCK();
}

void mc_board_note(const char *text)
{
    if (!s_root) {
        return;
    }
    LOCK();
    note_set(text, text ? 3000 : 0);
    UNLOCK();
}

void mc_board_retry(const char *note)
{
    if (!s_root) {
        return;
    }
    LOCK();
    if (s_open && !s_next && s_sum_correct < 0) {
        s_busy = false;
        show(s_ask, false);
        note_set(note, 3000);
    }
    UNLOCK();
}

char *mc_board_answer_json(void)
{
    if (!s_root) {
        return NULL;
    }
    LOCK();
    if (!s_open || !s_ink_n) {
        UNLOCK();
        return NULL;
    }
    size_t cap = 96 + strlen(s_id) + (size_t)s_ink_n * 24 + (size_t)s_ink_strokes * 4;
    char *buf = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        UNLOCK();
        return NULL;
    }
    size_t o = (size_t)snprintf(buf, cap, "{\"type\":\"board_answer\",\"board_id\":\"%s\",\"strokes\":[", s_id);
    for (int k = 0; k < s_ink_strokes && o < cap; k++) {
        uint32_t a = s_ink_start[k], b = k + 1 < s_ink_strokes ? s_ink_start[k + 1] : s_ink_n;
        o += (size_t)snprintf(buf + o, cap - o, "%s[", k ? "," : "");
        for (uint32_t i = a; i < b && o < cap; i++) {
            o += (size_t)snprintf(buf + o, cap - o, "%s[%d,%d,%lu]", i > a ? "," : "", s_ink[i].x, s_ink[i].y,
                                  (unsigned long)s_ink[i].t);
        }
        if (o < cap) {
            o += (size_t)snprintf(buf + o, cap - o, "]");
        }
    }
    if (o + 3 > cap) { /* cannot happen with the size above; never send half a message */
        free(buf);
        UNLOCK();
        return NULL;
    }
    snprintf(buf + o, cap - o, "]}");
    UNLOCK();
    return buf;
}
