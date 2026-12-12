#include "mc_lesson.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "lvgl.h"
#include "lvgl_port.h" /* Waveshare: lvgl_port_lock / unlock (recursive) */
#include "mc_face.h"

static const char *TAG = "mc_lesson";

#define LOCK()   lvgl_port_lock(-1)
#define UNLOCK() lvgl_port_unlock()

/* layout (screen pixels, 800 x 480) */
#define SCR_W     800
#define TOP_H     72
#define PAPER_X   8
#define PAPER_Y   74
#define PAPER_W   784
#define PAPER_H   330
#define CARD_X    18          /* picture card, in the paper */
#define CARD_Y    30
#define CARD_S    262
#define PIC_PAD   20
#define PIC_S     222         /* the picture's 100 x 100 box, in pixels */
#define TEXT_X    300
#define TEXT_W    468
#define TEXT_H    306
#define BOT_Y     410
#define MARK_X    (PAPER_W - 64)
#define MARK_Y    52

#define MAX_SHAPES 96          /* a scene of up to three drawings (the server keeps it to 64) */
#define MAX_PTS    720
#define MAX_PARTS  3
#define INK_PTS    1500         /* the child's finger drawing */
#define INK_STROKES 60
#define INK_W      6
#define MOTION_MS  70           /* the parts keep moving gently once drawn (about 14 frames a second) */
#define POKE_MS    1600         /* a tapped part jumps, and shows its name this long */
#define TAP_SLOP   10           /* a press that moves more than this is drawing, not a tap */
#define MAX_WORDS  90
#define MAX_DOTS   14
#define WORD_MS    110          /* one word written every 110 ms */
#define SHAPE_MS   500          /* each shape takes half a second to draw */
#define FRAME_MS   33
#define CONFETTI_N 30
#define CONFETTI_MS 2600

#define C_FRAME  0x1c1d72
#define C_PAPER  0xfbfaf5
#define C_RULE   0xe3e9f5
#define C_CARD   0xffffff
#define C_CARD_LN 0xd9dee9
#define C_TEXT   0xe8f6ff
#define C_DARK   0x1d2b53
#define C_TITLE  0x2c3e9e
#define C_BRAND  0x3355e0
#define C_BTN    0x2a3fc4
#define C_HL     0xffe066
#define C_HL_TXT 0xb03a00
#define C_GOOD   0x16a34a
#define C_BAD    0xdc2626
#define C_STAR   0xfbbf24
#define C_STAR_OFF 0xd9dee9
#define C_DOT    0x3a4bb0
#define C_DOT_PAST 0x5ee08a
#define C_DOT_NOW  0xffd34d
#define C_MIC    0x5ee08a

enum { SH_CIRCLE, SH_ELLIPSE, SH_RECT, SH_POLY, SH_LINE, SH_ARC };

typedef struct {
    uint8_t t;
    bool fill_on, line_on;
    uint8_t lw;          /* line width, px */
    uint32_t fill, line;
    int16_t x, y;        /* px in the picture box */
    int16_t a, b, c;     /* circle r | ellipse rx ry | rect w h radius | arc r a0 a1 */
    uint16_t first, n;   /* poly / line points in s_pp */
    int8_t g;            /* the part it belongs to (-1: none, e.g. an arrow) */
    int32_t at;          /* ms after the picture starts that this shape starts (-1: evenly, one after another) */
} shape_t;

enum { ANIM_NONE, ANIM_BOB, ANIM_SWAY, ANIM_PULSE };

typedef struct {
    char name[16];
    char label[24];      /* empty when the built-in font cannot show it */
    int16_t x, y, w, h;  /* px in the picture box */
    uint8_t anim;
} part_t;

typedef struct {
    int16_t x, y;
} pt_t;

static mc_lesson_callbacks_t s_cb;

/* objects */
static lv_obj_t *s_root, *s_name, *s_dots, *s_dot[MAX_DOTS + 1], *s_mic, *s_mic_fill;
static lv_obj_t *s_paper, *s_text, *s_kind, *s_title, *s_stars, *s_words, *s_opts;
static lv_obj_t *s_back, *s_again, *s_next, *s_next_lbl, *s_hint;
static lv_timer_t *s_tick;
static int s_mic_shown = -2;

/* the step on screen */
static bool s_open, s_auto, s_done, s_quiz;
static int s_step, s_total, s_read_ms;
static shape_t *s_sh;          /* MAX_SHAPES, in PSRAM */
static int s_nsh;
static pt_t *s_pp;              /* MAX_PTS, in PSRAM */
static part_t s_part[MAX_PARTS];
static int s_nparts;
static bool s_moving;           /* some part has a motion */
static int s_poke = -1;         /* the part tapped last, jumping */
static uint32_t s_poke_t0;
/* The motion's clock moves only when tick() asks for a new frame, so every redraw until the next frame
 * (a stroke of ink, a full redraw) draws the parts in the same place. */
static uint32_t s_motion_ms, s_poke_ms = UINT32_MAX;
static bool s_find_step, s_draw_step;
static pt_t *s_ink;             /* INK_PTS, in PSRAM: the child's strokes, px in the picture box */
static int s_ink_n, s_ink_strokes;
static uint16_t s_ink_start[INK_STROKES + 1];
static uint32_t s_ink_col[INK_STROKES];
static uint32_t s_pen = 0x1d2b53;
static lv_point_t s_press;
static bool s_pressing, s_inking;
static struct {
    bool on;
    float k, cx, cy;
    int dx, dy;
} s_tf;                         /* the motion of the part being drawn */
static int s_npp;
static uint32_t s_t0;          /* when the step appeared (lv_tick) */
static int s_shape_gap;        /* ms between the shapes' starts */
static int32_t s_last_start;   /* when the last shape starts, ms */

/* when shape i starts drawing: its own "at" (maths scenes pause between stages), else evenly one after another */
static int32_t shape_start(int i)
{
    return s_sh[i].at >= 0 ? s_sh[i].at : (int32_t)i * s_shape_gap;
}
static bool s_pic_drawn;

/* the rough sheet: a small worked example from the curriculum, over the picture card */
#define ROUGH_LINES 4
#define C_ROUGH    0xfffdf2
#define C_ROUGH_LN 0xc9d8f0
#define C_ROUGH_MG 0xf3b4b4
#define C_TURN     0xc2410c
static lv_obj_t *s_rough, *s_rough_title, *s_rough_line[ROUGH_LINES], *s_rough_turn;
static bool s_rough_on;
static int s_twinkle;          /* which way the stars around the card twinkle (changes every 400 ms) */
static int s_stars_on, s_stars_of;
static uint8_t s_mark;         /* 0 none, 1 tick, 2 cross */
static uint32_t s_mark_t0;
static bool s_confetti;
static int s_picked = -1;
static int s_nopts;
static lv_obj_t *s_opt_btn[4];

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

static uint32_t parse_color(const char *s, uint32_t def, bool *on)
{
    if (s && !strcmp(s, "bg")) {
        *on = true;
        return C_CARD; /* "the paper": the card behind the picture */
    }
    if (!s || s[0] != '#' || strlen(s) != 7) {
        *on = false;
        return def;
    }
    char *end;
    unsigned long v = strtoul(s + 1, &end, 16);
    *on = !*end;
    return *end ? def : (uint32_t)v;
}

static void show(lv_obj_t *o, bool on)
{
    if (on) {
        lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    }
}

static uint32_t utf8_next(const unsigned char **p)
{
    const unsigned char *s = *p;
    uint32_t c = *s++;
    int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    if (extra) {
        c &= 0x3F >> extra;
    }
    while (extra-- && (*s & 0xC0) == 0x80) {
        c = (c << 6) | (*s++ & 0x3F);
    }
    *p = s;
    return c;
}

/* What the built-in (Latin) font can draw. False when there are letters of another script. */
static bool to_ascii(const char *in, char *out, size_t size)
{
    bool ok = true;
    size_t o = 0;
    const unsigned char *p = (const unsigned char *)(in ? in : "");
    while (*p && o + 4 < size) {
        uint32_t c = utf8_next(&p);
        const char *rep;
        char one[2] = {0, 0};
        if (c >= 0x20 && c < 0x7F) {
            one[0] = (char)c;
            rep = one;
        } else if (c == '\n' || c == '\t') {
            rep = " ";
        } else if (c == 0x2018 || c == 0x2019) {
            rep = "'";
        } else if (c == 0x201C || c == 0x201D) {
            rep = "\"";
        } else if (c == 0x2013 || c == 0x2014) {
            rep = "-";
        } else if (c == 0x2026) {
            rep = "...";
        } else if (c == 0xD7) { /* sums on the rough sheet: 3 × 4, 12 ÷ 3, -> the answer */
            rep = "x";
        } else if (c == 0xF7) {
            rep = "/";
        } else if (c == 0x2192) {
            rep = "->";
        } else if ((c >= 0x2000 && c <= 0x206F) || c >= 0x1F000 || (c >= 0x2600 && c <= 0x27BF) || c == 0xFE0F) {
            rep = ""; /* other punctuation, emoji */
        } else if (c >= 0xC0 && c <= 0x24F) {
            rep = "?";
        } else {
            ok = false;
            rep = "";
        }
        size_t rl = strlen(rep);
        memcpy(out + o, rep, rl);
        o += rl;
    }
    out[o] = '\0';
    return ok;
}

static const char *lang_name(const char *code)
{
    static const char *const names[][2] = {{"ml", "Malayalam"}, {"hi", "Hindi"}, {"ta", "Tamil"},
                                           {"kn", "Kannada"},   {"te", "Telugu"}, {"en", "English"}};
    for (size_t i = 0; code && i < sizeof(names) / sizeof(names[0]); i++) {
        if (!strncmp(code, names[i][0], 2)) {
            return names[i][1];
        }
    }
    return "your language";
}

static float ease_out(float f)
{
    f = f < 0 ? 0 : f > 1 ? 1 : f;
    return 1 - (1 - f) * (1 - f);
}

/* ------------------------------------------------------------------ drawing (LVGL task) */

static bool visible(int32_t x1, int32_t y1, int32_t x2, int32_t y2)
{
    return x2 >= s_clip.x1 && x1 <= s_clip.x2 && y2 >= s_clip.y1 && y1 <= s_clip.y2;
}

static void fill_rect(int x, int y, int w, int h, int radius, uint32_t color, int border, uint32_t border_color)
{
    lv_area_t a = {s_ox + x, s_oy + y, s_ox + x + w - 1, s_oy + y + h - 1};
    if (w <= 0 || h <= 0 || !visible(a.x1, a.y1, a.x2, a.y2)) {
        return;
    }
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = lv_color_hex(color);
    d.bg_opa = LV_OPA_COVER;
    d.radius = radius;
    if (border) {
        d.border_width = border;
        d.border_color = lv_color_hex(border_color);
        d.border_opa = LV_OPA_COVER;
    }
    lv_draw_rect(s_L, &d, &a);
}

static void seg(int x1, int y1, int x2, int y2, int w, uint32_t color)
{
    if (!visible(s_ox + LV_MIN(x1, x2) - w, s_oy + LV_MIN(y1, y2) - w, s_ox + LV_MAX(x1, x2) + w,
                 s_oy + LV_MAX(y1, y2) + w)) {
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

static void tri(int cx, int cy, int x1, int y1, int x2, int y2, uint32_t color)
{
    lv_draw_triangle_dsc_t d;
    lv_draw_triangle_dsc_init(&d);
    d.bg_color = lv_color_hex(color);
    d.bg_opa = LV_OPA_COVER;
    d.p[0].x = s_ox + cx;
    d.p[0].y = s_oy + cy;
    d.p[1].x = s_ox + x1;
    d.p[1].y = s_oy + y1;
    d.p[2].x = s_ox + x2;
    d.p[2].y = s_oy + y2;
    lv_draw_triangle(s_L, &d);
}

static void star(int cx, int cy, int R, uint32_t color)
{
    static const int8_t U[10][2] = {{0, -100}, {22, -31}, {95, -31}, {36, 12}, {59, 81},
                                    {0, 38},   {-59, 81}, {-36, 12}, {-95, -31}, {-22, -31}};
    if (R <= 0 || !visible(s_ox + cx - R, s_oy + cy - R, s_ox + cx + R, s_oy + cy + R)) {
        return;
    }
    for (int i = 0; i < 10; i++) {
        int j = (i + 1) % 10;
        tri(cx, cy, cx + U[i][0] * R / 100, cy + U[i][1] * R / 100, cx + U[j][0] * R / 100, cy + U[j][1] * R / 100,
            color);
    }
}

/* A filled polygon as a fan from its centre (the pictures are drawn so that this works), then its outline. */
static void polygon(const pt_t *p, int n, int cx, int cy, bool fill_on, uint32_t fill, bool line_on, uint32_t line,
                    int lw)
{
    int x1 = 9999, y1 = 9999, x2 = -9999, y2 = -9999;
    for (int i = 0; i < n; i++) {
        x1 = LV_MIN(x1, p[i].x);
        y1 = LV_MIN(y1, p[i].y);
        x2 = LV_MAX(x2, p[i].x);
        y2 = LV_MAX(y2, p[i].y);
    }
    if (n < 2 || !visible(s_ox + x1 - lw, s_oy + y1 - lw, s_ox + x2 + lw, s_oy + y2 + lw)) {
        return;
    }
    if (fill_on && n >= 3) {
        for (int i = 0; i < n; i++) {
            const pt_t *a = &p[i], *b = &p[(i + 1) % n];
            tri(cx, cy, a->x, a->y, b->x, b->y, fill);
        }
    }
    if (line_on && lw > 0) {
        for (int i = 0; i < n; i++) {
            const pt_t *a = &p[i], *b = &p[(i + 1) % n];
            seg(a->x, a->y, b->x, b->y, lw, line);
        }
    }
}

static int tfx(int x)
{
    return s_tf.on ? (int)lroundf(s_tf.cx + (x - s_tf.cx) * s_tf.k) + s_tf.dx : x;
}

static int tfy(int y)
{
    return s_tf.on ? (int)lroundf(s_tf.cy + (y - s_tf.cy) * s_tf.k) + s_tf.dy : y;
}

/* One shape of the picture, `f` (0..1) of the way drawn. ox, oy: the picture box in the paper.
 * s_tf moves it with its part (bob, sway, pulse, or the jump of a tapped part). */
static void draw_shape(const shape_t *s, float f, int ox, int oy)
{
    if (f <= 0) {
        return;
    }
    shape_t moved;
    if (s_tf.on) {
        moved = *s;
        moved.x = (int16_t)tfx(s->x);
        moved.y = (int16_t)tfy(s->y);
        if (s->t == SH_RECT) {
            moved.a = (int16_t)(tfx(s->x + s->a) - moved.x);
            moved.b = (int16_t)(tfy(s->y + s->b) - moved.y);
            moved.c = (int16_t)(s->c * s_tf.k);
        } else if (s->t != SH_POLY && s->t != SH_LINE) {
            moved.a = (int16_t)lroundf(s->a * s_tf.k); /* circle r, ellipse rx, arc r */
            if (s->t == SH_ELLIPSE) {
                moved.b = (int16_t)lroundf(s->b * s_tf.k);
            }
        }
        s = &moved;
    }
    f = f > 1 ? 1 : f;
    float g = ease_out(f);
    int lw = s->lw;
    switch (s->t) {
    case SH_CIRCLE: {
        int r = (int)(s->a * g + 0.5f);
        if (r <= 0) {
            return;
        }
        lv_area_t a = {s_ox + ox + s->x - r, s_oy + oy + s->y - r, s_ox + ox + s->x + r, s_oy + oy + s->y + r};
        if (!visible(a.x1 - lw, a.y1 - lw, a.x2 + lw, a.y2 + lw)) {
            return;
        }
        lv_draw_rect_dsc_t d;
        lv_draw_rect_dsc_init(&d);
        d.radius = LV_RADIUS_CIRCLE;
        d.bg_opa = s->fill_on ? LV_OPA_COVER : LV_OPA_TRANSP;
        d.bg_color = lv_color_hex(s->fill);
        if (s->line_on && lw) {
            d.border_width = lw;
            d.border_color = lv_color_hex(s->line);
            d.border_opa = LV_OPA_COVER;
            a.x1 -= lw / 2;
            a.y1 -= lw / 2;
            a.x2 += lw / 2;
            a.y2 += lw / 2;
        }
        lv_draw_rect(s_L, &d, &a);
        return;
    }
    case SH_RECT: {
        int w = (int)(s->a * g), h = (int)(s->b * g);
        int x = ox + s->x + (s->a - w) / 2, y = oy + s->y + (s->b - h) / 2;
        if (s->fill_on) {
            fill_rect(x, y, w, h, s->c, s->fill, s->line_on ? lw : 0, s->line);
        } else if (s->line_on && w > 0 && h > 0) {
            lv_area_t a = {s_ox + x, s_oy + y, s_ox + x + w - 1, s_oy + y + h - 1};
            if (visible(a.x1, a.y1, a.x2, a.y2)) {
                lv_draw_rect_dsc_t d;
                lv_draw_rect_dsc_init(&d);
                d.bg_opa = LV_OPA_TRANSP;
                d.radius = s->c;
                d.border_width = lw;
                d.border_color = lv_color_hex(s->line);
                d.border_opa = LV_OPA_COVER;
                lv_draw_rect(s_L, &d, &a);
            }
        }
        return;
    }
    case SH_ELLIPSE: {
        pt_t p[28];
        for (int i = 0; i < 28; i++) {
            float t = (float)i * 6.2831853f / 28;
            p[i].x = (int16_t)(ox + s->x + cosf(t) * s->a * g);
            p[i].y = (int16_t)(oy + s->y + sinf(t) * s->b * g);
        }
        polygon(p, 28, ox + s->x, oy + s->y, s->fill_on, s->fill, s->line_on, s->line, lw);
        return;
    }
    case SH_POLY: {
        pt_t p[64];
        int n = LV_MIN(s->n, 64);
        long sx = 0, sy = 0;
        for (int i = 0; i < n; i++) {
            sx += tfx(s_pp[s->first + i].x);
            sy += tfy(s_pp[s->first + i].y);
        }
        int cx = n ? (int)(sx / n) : 0, cy = n ? (int)(sy / n) : 0;
        for (int i = 0; i < n; i++) { /* grow from the middle */
            p[i].x = (int16_t)(ox + cx + (tfx(s_pp[s->first + i].x) - cx) * g);
            p[i].y = (int16_t)(oy + cy + (tfy(s_pp[s->first + i].y) - cy) * g);
        }
        polygon(p, n, ox + cx, oy + cy, s->fill_on, s->fill, s->line_on, s->line, lw);
        return;
    }
    case SH_LINE: { /* drawn like a pen: as far along as f */
        pt_t p[64];
        int n = LV_MIN(s->n, 64);
        for (int i = 0; i < n; i++) {
            p[i].x = (int16_t)tfx(s_pp[s->first + i].x);
            p[i].y = (int16_t)tfy(s_pp[s->first + i].y);
        }
        float total = 0;
        for (int i = 1; i < n; i++) {
            total += hypotf((float)(p[i].x - p[i - 1].x), (float)(p[i].y - p[i - 1].y));
        }
        float left = total * f;
        for (int i = 1; i < n && left > 0; i++) {
            float len = hypotf((float)(p[i].x - p[i - 1].x), (float)(p[i].y - p[i - 1].y));
            float k = len > left ? left / len : 1;
            seg(ox + p[i - 1].x, oy + p[i - 1].y, ox + p[i - 1].x + (int)((p[i].x - p[i - 1].x) * k),
                oy + p[i - 1].y + (int)((p[i].y - p[i - 1].y) * k), lw, s->line);
            left -= len;
        }
        return;
    }
    case SH_ARC: {
        int r = s->a;
        if (!visible(s_ox + ox + s->x - r - lw, s_oy + oy + s->y - r - lw, s_ox + ox + s->x + r + lw,
                     s_oy + oy + s->y + r + lw)) {
            return;
        }
        int a0 = s->b, a1 = s->c;
        if (a1 <= a0) {
            a1 += 360;
        }
        lv_draw_arc_dsc_t d;
        lv_draw_arc_dsc_init(&d);
        d.color = lv_color_hex(s->line);
        d.width = lw;
        d.center.x = s_ox + ox + s->x;
        d.center.y = s_oy + oy + s->y;
        d.radius = (uint16_t)r;
        d.start_angle = a0;
        d.end_angle = a0 + (int)((a1 - a0) * f);
        d.rounded = 1;
        d.opa = LV_OPA_COVER;
        if (d.end_angle > d.start_angle) {
            lv_draw_arc(s_L, &d);
        }
        return;
    }
    default:
        return;
    }
}

static uint32_t elapsed(void)
{
    return lv_tick_elaps(s_t0);
}

/* How part g moves in the current motion frame: sets s_tf for draw_shape. */
static void part_motion(int g)
{
    uint32_t el = s_motion_ms;
    s_tf.on = false;
    if (g < 0 || g >= s_nparts || !s_pic_drawn) {
        return;
    }
    const part_t *p = &s_part[g];
    float t = el / 1000.0f + g * 0.7f; /* the parts do not move in step */
    s_tf.k = 1;
    s_tf.dx = s_tf.dy = 0;
    s_tf.cx = p->x + p->w / 2.0f;
    s_tf.cy = p->y + p->h / 2.0f;
    bool still = s_ink_strokes > 0; /* the child is drawing on it: hold still */
    if (!still && p->anim == ANIM_BOB) {
        s_tf.dy = (int)lroundf(4 * sinf(t * 4.5f));
    } else if (!still && p->anim == ANIM_SWAY) {
        s_tf.dx = (int)lroundf(4 * sinf(t * 3.5f));
    } else if (!still && p->anim == ANIM_PULSE) {
        s_tf.k = 1 + 0.06f * sinf(t * 5.2f);
    }
    if (g == s_poke) { /* tapped: a jump */
        uint32_t pt = s_poke_ms;
        if (pt < 450) {
            float j = sinf(3.14159f * pt / 450.0f);
            s_tf.dy -= (int)(12 * j);
            s_tf.k *= 1 + 0.12f * j;
        }
    }
    s_tf.on = s_tf.k != 1 || s_tf.dx || s_tf.dy;
}

static void draw_text(int x, int y, int w, const char *text, const lv_font_t *font, uint32_t color, uint32_t bg)
{
    int h = lv_font_get_line_height(font) + 8;
    if (bg) {
        fill_rect(x, y, w, h, h / 2, bg, 2, C_CARD_LN);
    }
    lv_area_t a = {s_ox + x, s_oy + y + 4, s_ox + x + w - 1, s_oy + y + h};
    if (!visible(a.x1, a.y1, a.x2, a.y2)) {
        return;
    }
    lv_draw_label_dsc_t d;
    lv_draw_label_dsc_init(&d);
    d.font = font;
    d.color = lv_color_hex(color);
    d.align = LV_TEXT_ALIGN_CENTER;
    d.text = text;
    lv_draw_label(s_L, &d, &a);
}

static void draw_ink(int ox, int oy)
{
    for (int k = 0; k < s_ink_strokes; k++) {
        int a = s_ink_start[k], b = k + 1 < s_ink_strokes ? s_ink_start[k + 1] : s_ink_n;
        if (b - a == 1) {
            fill_rect(ox + s_ink[a].x - INK_W / 2, oy + s_ink[a].y - INK_W / 2, INK_W, INK_W, INK_W / 2, s_ink_col[k], 0, 0);
        }
        for (int i = a + 1; i < b; i++) {
            seg(ox + s_ink[i - 1].x, oy + s_ink[i - 1].y, ox + s_ink[i].x, oy + s_ink[i].y, INK_W, s_ink_col[k]);
        }
    }
}

static void draw_paper(lv_event_t *e)
{
    s_L = lv_event_get_layer(e);
    lv_area_t c;
    lv_obj_get_coords(s_paper, &c);
    s_ox = c.x1;
    s_oy = c.y1;
    s_clip = s_L->_clip_area;
    uint32_t el = elapsed();

    for (int y = 34; y < PAPER_H; y += 34) { /* ruled lines */
        if (visible(s_ox, s_oy + y, s_ox + PAPER_W, s_oy + y)) {
            fill_rect(10, y, PAPER_W - 20, 2, 0, C_RULE, 0, 0);
        }
    }

    /* the picture card, the picture drawn shape by shape */
    float pop = ease_out(el / 350.0f);
    int cs = (int)(CARD_S * (0.6f + 0.4f * pop));
    int cx = CARD_X + (CARD_S - cs) / 2, cy = CARD_Y + (CARD_S - cs) / 2;
    fill_rect(cx, cy, cs, cs, 26, C_CARD, 4, C_CARD_LN);
    if (pop >= 1) {
        int ox = CARD_X + PIC_PAD, oy = CARD_Y + PIC_PAD;
        for (int i = 0; i < s_nsh; i++) {
            int32_t t = (int32_t)el - 300 - shape_start(i);
            part_motion(s_sh[i].g);
            draw_shape(&s_sh[i], t / (float)SHAPE_MS, ox, oy);
        }
        s_tf.on = false;
        if (s_draw_step && !s_ink_strokes) {
            draw_text(ox, oy + PIC_S / 2 - 14, PIC_S, "Draw here!", &lv_font_montserrat_24, 0x8a94b8, 0);
        }
        draw_ink(ox, oy);
        if (s_poke >= 0 && s_poke < s_nparts && s_part[s_poke].label[0] && !s_find_step && !s_quiz &&
            s_poke_ms < POKE_MS) { /* the tapped part's name */
            const part_t *p = &s_part[s_poke];
            int w = LV_MIN(PIC_S + 2 * PIC_PAD, 24 + 13 * (int)strlen(p->label));
            int x = LV_MAX(-PIC_PAD, LV_MIN(PIC_S + PIC_PAD - w, p->x + p->w / 2 - w / 2));
            int y = LV_MIN(PIC_S + PIC_PAD - 34, p->y + p->h - 6);
            draw_text(ox + x, oy + y, w, p->label, &lv_font_montserrat_20, C_DARK, 0xfff7cc);
        }
        if (s_pic_drawn) { /* twinkling stars around the card */
            int phase = s_twinkle;
            star(CARD_X + CARD_S - 6, CARD_Y + 8, phase ? 14 : 9, C_STAR);
            star(CARD_X + 8, CARD_Y + CARD_S - 20, phase ? 8 : 12, C_STAR);
            star(CARD_X + CARD_S + 4, CARD_Y + CARD_S / 2 + 30, phase ? 7 : 10, 0xfca5a5);
        }
    }

    /* tick or cross, stamped */
    if (s_mark) {
        float k = ease_out(lv_tick_elaps(s_mark_t0) / 300.0f);
        int r = (int)(30 * (2.2f - 1.2f * k));
        uint32_t col = s_mark == 1 ? C_GOOD : C_BAD;
        if (s_mark == 1) {
            seg(MARK_X - r, MARK_Y, MARK_X - r / 3, MARK_Y + r * 2 / 3, 12, col);
            seg(MARK_X - r / 3, MARK_Y + r * 2 / 3, MARK_X + r, MARK_Y - r * 3 / 4, 12, col);
        } else {
            seg(MARK_X - r * 2 / 3, MARK_Y - r * 2 / 3, MARK_X + r * 2 / 3, MARK_Y + r * 2 / 3, 12, col);
            seg(MARK_X + r * 2 / 3, MARK_Y - r * 2 / 3, MARK_X - r * 2 / 3, MARK_Y + r * 2 / 3, 12, col);
        }
    }

    /* confetti for the done screen */
    if (s_confetti && el < CONFETTI_MS + 1000) {
        static const uint32_t col[] = {0xf59e0b, 0x22c55e, 0x3b82f6, 0xec4899, 0xa855f7, 0xef4444};
        for (int i = 0; i < CONFETTI_N; i++) {
            int32_t t = (int32_t)el - (i * 7 % 10) * 100;
            if (t <= 0) {
                continue;
            }
            float k = t / (float)CONFETTI_MS;
            if (k > 1) {
                continue;
            }
            int x = (i * 37 % 100) * PAPER_W / 100 + (int)(((i * 53) % 60 - 30) * k);
            int y = -12 + (int)((PAPER_H + 24) * k * k);
            fill_rect(x, y, 9, 13, 2, col[i % 6], 0, 0);
        }
    }
}

static void draw_stars(lv_event_t *e)
{
    lv_layer_t *L = lv_event_get_layer(e);
    lv_area_t c;
    lv_obj_get_coords(s_stars, &c);
    lv_layer_t *saved = s_L;
    int32_t sx = s_ox, sy = s_oy;
    lv_area_t sc = s_clip;
    s_L = L;
    s_ox = c.x1;
    s_oy = c.y1;
    s_clip = L->_clip_area;
    uint32_t el = elapsed();
    for (int i = 0; i < s_stars_of && i < 10; i++) {
        float k = ease_out(((int32_t)el - 300 - i * 250) / 350.0f);
        int R = (int)(20 * (k < 1 ? k * 1.25f : 1.0f));
        star(24 + i * 48, 26, R, i < s_stars_on ? C_STAR : C_STAR_OFF);
    }
    s_L = saved;
    s_ox = sx;
    s_oy = sy;
    s_clip = sc;
}

/* ------------------------------------------------------------------ animation */

static void tick(lv_timer_t *t)
{
    (void)t;
    if (!s_open) {
        lv_timer_pause(s_tick);
        return;
    }
    uint32_t el = elapsed();
    bool busy = false;
    int pic_ms = 300 + (s_nsh ? s_last_start + SHAPE_MS : 0);
    if (el < (uint32_t)pic_ms + FRAME_MS * 2) { /* the picture is being drawn */
        lv_area_t a;
        lv_obj_get_coords(s_paper, &a);
        a.x1 += CARD_X - 8;
        a.y1 += CARD_Y - 8;
        a.x2 = a.x1 + CARD_S + 30;
        a.y2 = a.y1 + CARD_S + 16;
        lv_obj_invalidate_area(s_paper, &a);
        busy = true;
    } else if (!s_pic_drawn) {
        s_pic_drawn = true;
        s_twinkle = -1; /* the stars around the card come out now */
    }
    bool poked = s_poke >= 0 && lv_tick_elaps(s_poke_t0) < POKE_MS + 100;
    bool moving = s_pic_drawn && !s_rough_on && ((s_moving && !s_ink_strokes) || poked);
    int phase = (int)(el / 400) % 2;
    if (moving || (s_pic_drawn && !s_rough_on && phase != s_twinkle)) { /* parts moving, or the stars twinkle */
        s_twinkle = phase;
        s_motion_ms = el; /* the next frame */
        s_poke_ms = s_poke >= 0 ? lv_tick_elaps(s_poke_t0) : UINT32_MAX;
        lv_area_t a;
        lv_obj_get_coords(s_paper, &a);
        a.x1 += CARD_X - 10;
        a.y1 += CARD_Y - 12;
        a.x2 = a.x1 + CARD_S + 40;
        a.y2 = a.y1 + CARD_S + 24;
        lv_obj_invalidate_area(s_paper, &a);
    }
    if (s_mark && lv_tick_elaps(s_mark_t0) < 400) {
        lv_area_t a;
        lv_obj_get_coords(s_paper, &a);
        a.x1 += MARK_X - 80;
        a.y1 += MARK_Y - 80;
        a.x2 = a.x1 + 160;
        a.y2 = a.y1 + 160;
        lv_obj_invalidate_area(s_paper, &a);
        busy = true;
    }
    if (s_confetti && el < CONFETTI_MS + 1100) {
        lv_obj_invalidate(s_paper);
        busy = true;
    }
    if (s_done && el < 300 + (uint32_t)s_stars_of * 250 + 450) {
        lv_obj_invalidate(s_stars);
        busy = true;
    }
    lv_timer_set_period(s_tick, busy ? FRAME_MS : moving ? MOTION_MS : 100);
}

static void start_anim(void)
{
    s_t0 = lv_tick_get();
    s_motion_ms = 0;
    s_poke_ms = UINT32_MAX;
    s_pic_drawn = false;
    lv_timer_set_period(s_tick, FRAME_MS);
    lv_timer_reset(s_tick);
    lv_timer_resume(s_tick);
    lv_obj_invalidate(s_paper);
}

static void word_opa(void *obj, int32_t v)
{
    lv_obj_set_style_text_opa(obj, (lv_opa_t)v, 0);
    if (lv_obj_has_flag(obj, LV_OBJ_FLAG_USER_1)) {
        lv_obj_set_style_bg_opa(obj, (lv_opa_t)v, 0);
    }
}

static void fade_in(lv_obj_t *o, uint32_t delay, uint32_t ms)
{
    lv_anim_delete(o, word_opa); /* the title is faded in again for every step */
    lv_obj_set_style_text_opa(o, LV_OPA_TRANSP, 0);
    if (lv_obj_has_flag(o, LV_OBJ_FLAG_USER_1)) {
        lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    }
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, o);
    lv_anim_set_exec_cb(&a, word_opa);
    lv_anim_set_values(&a, 0, 255);
    lv_anim_set_duration(&a, ms);
    lv_anim_set_delay(&a, delay);
    lv_anim_start(&a);
}

/* ------------------------------------------------------------------ building a step */

static bool is_key(const char *word, const cJSON *highlight)
{
    char w[48];
    size_t n = 0;
    for (const char *p = word; *p && n + 1 < sizeof(w); p++) {
        if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9')) {
            w[n++] = (char)(*p | ((*p >= 'A' && *p <= 'Z') ? 0x20 : 0));
        }
    }
    w[n] = '\0';
    if (!n) {
        return false;
    }
    const cJSON *h;
    cJSON_ArrayForEach(h, highlight)
    {
        if (!cJSON_IsString(h)) {
            continue;
        }
        /* any word of the key phrase */
        const char *s = h->valuestring;
        while (*s) {
            char k[48];
            size_t m = 0;
            while (*s == ' ') {
                s++;
            }
            while (*s && *s != ' ' && m + 1 < sizeof(k)) {
                char ch = *s++;
                if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')) {
                    k[m++] = (char)(ch | ((ch >= 'A' && ch <= 'Z') ? 0x20 : 0));
                }
            }
            while (*s && *s != ' ') {
                s++;
            }
            k[m] = '\0';
            if (m && !strcmp(k, w)) {
                return true;
            }
        }
    }
    return false;
}

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_label_set_text(l, "");
    return l;
}

/* Write one line word by word; returns the delay after its last word. */
static uint32_t write_line(const char *text, const cJSON *highlight, const lv_font_t *font, uint32_t delay,
                           bool new_line, int *count)
{
    char buf[400];
    to_ascii(text, buf, sizeof(buf));
    bool first = true;
    char *save = NULL;
    for (char *w = strtok_r(buf, " ", &save); w && *count < MAX_WORDS; w = strtok_r(NULL, " ", &save)) {
        lv_obj_t *l = label(s_words, font, C_DARK);
        lv_label_set_text(l, w);
        if (is_key(w, highlight)) {
            lv_obj_add_flag(l, LV_OBJ_FLAG_USER_1);
            lv_obj_set_style_bg_color(l, lv_color_hex(C_HL), 0);
            lv_obj_set_style_text_color(l, lv_color_hex(C_HL_TXT), 0);
            lv_obj_set_style_radius(l, 4, 0);
            lv_obj_set_style_pad_hor(l, 3, 0);
        }
        if (first && new_line) {
            lv_obj_add_flag(l, LV_OBJ_FLAG_FLEX_IN_NEW_TRACK);
        }
        first = false;
        fade_in(l, delay, 220);
        delay += WORD_MS;
        (*count)++;
    }
    return delay + 250;
}

/* ------------------------------------------------------------------ the rough sheet */

static void rough_hide(void)
{
    if (s_rough && s_rough_on) {
        s_rough_on = false;
        show(s_rough, false);
        lv_obj_invalidate(s_paper);
    }
}

/* A line for the sheet in the built-in font, cut at a word near `max` characters. False: another script. */
static bool rough_text(const char *in, char *out, size_t size, size_t max)
{
    if (!to_ascii(in, out, size)) {
        return false;
    }
    if (strlen(out) > max) {
        out[max] = '\0';
        char *sp = strrchr(out, ' ');
        if (sp && sp > out + max / 2) {
            *sp = '\0';
        }
        strncat(out, "...", size - strlen(out) - 1);
    }
    return out[0] != '\0';
}

/* Mab Cat works a small example on her rough sheet, line by line, then "Your turn: 7 + 5 = ?".
 * walk: the child's own question worked out together; lines before `keep` are already on the sheet. */
static void rough_show(const char *title, const cJSON *lines, const char *your_turn, bool walk, int keep)
{
    if (!s_rough) {
        return;
    }
    char buf[200];
    keep = s_rough_on && walk ? keep : 0;
    lv_label_set_text(s_rough_title, rough_text(title, buf, sizeof(buf), 22) ? buf : walk ? "Step by step" : "Rough sheet");
    if (!keep) {
        fade_in(s_rough_title, 100, 250);
    }
    uint32_t delay = keep ? 150 : 500;
    int n = 0;
    bool other = false;
    const cJSON *it;
    cJSON_ArrayForEach(it, lines)
    {
        if (n >= ROUGH_LINES || !cJSON_IsString(it)) {
            continue;
        }
        if (!rough_text(it->valuestring, buf, sizeof(buf), walk ? 150 : 70)) {
            other = true; /* a book line in Malayalam etc.: Mab Cat reads it out */
            continue;
        }
        lv_obj_t *l = s_rough_line[n];
        bool sum = strlen(buf) <= 22;
        lv_obj_set_style_text_font(l, sum ? &lv_font_montserrat_24 : &lv_font_montserrat_16, 0);
        lv_label_set_text(l, buf);
        show(l, true);
        if (n < keep) { /* already written: stays as it is */
            lv_anim_delete(l, word_opa);
            lv_obj_set_style_text_opa(l, LV_OPA_COVER, 0);
        } else {
            fade_in(l, delay, 300);
            delay += sum ? 900 : 1400; /* one step at a time, as she says it */
        }
        n++;
    }
    if (!n && other) {
        lv_obj_t *l = s_rough_line[n++];
        lv_obj_set_style_text_font(l, &lv_font_montserrat_16, 0);
        lv_label_set_text(l, "(Mab Cat is reading it)");
        show(l, true);
        fade_in(l, delay, 300);
        delay += 600;
    }
    for (int i = n; i < ROUGH_LINES; i++) {
        show(s_rough_line[i], false);
    }
    char turn[96];
    if (your_turn && rough_text(your_turn, buf, sizeof(buf), 26)) {
        snprintf(turn, sizeof(turn), "Your turn: %s", buf);
    } else {
        snprintf(turn, sizeof(turn), walk ? "Say the whole answer!" : "Your turn!");
    }
    lv_label_set_text(s_rough_turn, turn);
    fade_in(s_rough_turn, delay + 300, 400);
    s_rough_on = true;
    show(s_rough, true);
    lv_obj_invalidate(s_paper);
}

static void rough_build(void)
{
    s_rough = lv_obj_create(s_paper);
    lv_obj_remove_style_all(s_rough);
    lv_obj_set_pos(s_rough, CARD_X, CARD_Y);
    lv_obj_set_size(s_rough, CARD_S, CARD_S);
    lv_obj_set_style_bg_color(s_rough, lv_color_hex(C_ROUGH), 0);
    lv_obj_set_style_bg_opa(s_rough, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_rough, 22, 0);
    lv_obj_set_style_clip_corner(s_rough, true, 0);
    lv_obj_set_style_border_width(s_rough, 4, 0);
    lv_obj_set_style_border_color(s_rough, lv_color_hex(C_CARD_LN), 0);
    lv_obj_set_style_shadow_width(s_rough, 10, 0);
    lv_obj_set_style_shadow_opa(s_rough, LV_OPA_20, 0);
    lv_obj_remove_flag(s_rough, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_rough, LV_OBJ_FLAG_CLICKABLE); /* taps stay on the sheet, not the picture under it */
    for (int y = 52; y < CARD_S - 8; y += 36) {      /* ruled lines (a line of writing each), and a red margin */
        lv_obj_t *r = lv_obj_create(s_rough);
        lv_obj_remove_style_all(r);
        lv_obj_set_pos(r, 4, y);
        lv_obj_set_size(r, CARD_S - 8, 2);
        lv_obj_set_style_bg_color(r, lv_color_hex(C_ROUGH_LN), 0);
        lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
        lv_obj_remove_flag(r, LV_OBJ_FLAG_CLICKABLE);
    }
    lv_obj_t *mg = lv_obj_create(s_rough);
    lv_obj_remove_style_all(mg);
    lv_obj_set_pos(mg, 30, 0);
    lv_obj_set_size(mg, 2, CARD_S);
    lv_obj_set_style_bg_color(mg, lv_color_hex(C_ROUGH_MG), 0);
    lv_obj_set_style_bg_opa(mg, LV_OPA_COVER, 0);
    lv_obj_remove_flag(mg, LV_OBJ_FLAG_CLICKABLE);

    s_rough_title = label(s_rough, &lv_font_montserrat_20, C_TITLE);
    lv_obj_set_pos(s_rough_title, 40, 16);
    lv_obj_t *col = lv_obj_create(s_rough);
    lv_obj_remove_style_all(col);
    lv_obj_set_pos(col, 40, 59);
    lv_obj_set_size(col, CARD_S - 52, 140);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 36 - 27, 0); /* a 24 px line is 27 px high: one per ruled line */
    lv_obj_remove_flag(col, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(col, LV_OBJ_FLAG_CLICKABLE);
    for (int i = 0; i < ROUGH_LINES; i++) {
        s_rough_line[i] = label(col, &lv_font_montserrat_24, C_DARK);
        lv_obj_set_width(s_rough_line[i], CARD_S - 56);
        lv_label_set_long_mode(s_rough_line[i], LV_LABEL_LONG_WRAP);
    }
    s_rough_turn = label(s_rough, &lv_font_montserrat_20, C_TURN);
    lv_obj_set_width(s_rough_turn, CARD_S - 52);
    lv_label_set_long_mode(s_rough_turn, LV_LABEL_LONG_DOT);
    lv_obj_set_pos(s_rough_turn, 40, 52 + 36 * 4 + 8);
    lv_obj_add_flag(s_rough, LV_OBJ_FLAG_HIDDEN);
}

static size_t text_len(const cJSON *arr)
{
    size_t n = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, arr)
    {
        if (cJSON_IsString(it)) {
            n += strlen(it->valuestring) + 1;
        }
    }
    return n;
}

static void set_dots(int step, int total, bool quiz)
{
    int n = LV_MIN(total, MAX_DOTS);
    for (int i = 0; i <= MAX_DOTS; i++) {
        lv_obj_t *d = s_dot[i];
        bool on = i < n || (i == MAX_DOTS && quiz);
        show(d, on);
        if (!on) {
            continue;
        }
        uint32_t col = i == MAX_DOTS ? C_DOT_NOW : i + 1 < step ? C_DOT_PAST : i + 1 == step && !quiz ? C_DOT_NOW
                                                                                                      : quiz ? C_DOT_PAST
                                                                                                             : C_DOT;
        int size = (i + 1 == step && !quiz) || i == MAX_DOTS ? 16 : 11;
        lv_obj_set_size(d, size, size);
        lv_obj_set_style_bg_color(d, lv_color_hex(col), 0);
    }
}

static void set_kind(const char *kind, const char *text)
{
    static const struct {
        const char *k;
        uint32_t bg, fg;
        const char *label;
    } K[] = {{"title", 0xe9edff, 0x3355e0, LV_SYMBOL_FILE " Today"},
             {"explain", 0xe9edff, 0x3355e0, LV_SYMBOL_EYE_OPEN " Let's learn"},
             {"words", 0xfff1d6, 0x9a5b00, LV_SYMBOL_LIST " New words"},
             {"example", 0xe6f8ee, 0x0f7a50, LV_SYMBOL_IMAGE " Example"},
             {"activity", 0xfde9f3, 0xb0236b, LV_SYMBOL_PLAY " Try it"},
             {"recap", 0xfff6cc, 0x8a6a00, LV_SYMBOL_OK " Remember"},
             {"quiz", 0xefe6ff, 0x6d2fd6, "? Question"},
             {"done", 0xe2f6ed, 0x0f8a5c, LV_SYMBOL_OK " Well done"},
             {"scene", 0xe9edff, 0x3355e0, LV_SYMBOL_IMAGE " Look"},
             {"find", 0xfde9f3, 0xb0236b, LV_SYMBOL_EYE_OPEN " Find it"},
             {"draw", 0xfff1d6, 0x9a5b00, LV_SYMBOL_EDIT " Draw it"},
             {"worksheet", 0xefe6ff, 0x6d2fd6, LV_SYMBOL_EDIT " Worksheet"},
             {"fun", 0xffeadb, 0xc2410c, LV_SYMBOL_PLAY " Fun corner"}};
    size_t i = 1;
    for (size_t j = 0; j < sizeof(K) / sizeof(K[0]); j++) {
        if (kind && !strcmp(kind, K[j].k)) {
            i = j;
        }
    }
    lv_obj_set_style_bg_color(s_kind, lv_color_hex(K[i].bg), 0);
    lv_obj_set_style_text_color(s_kind, lv_color_hex(K[i].fg), 0);
    lv_label_set_text(s_kind, text ? text : K[i].label);
}

static void parse_picture(const cJSON *pic)
{
    s_nsh = 0;
    s_npp = 0;
    const cJSON *shapes = cJSON_GetObjectItemCaseSensitive(pic, "shapes");
    const cJSON *it;
    float k = PIC_S / 100.0f;
    cJSON_ArrayForEach(it, shapes)
    {
        if (s_nsh >= MAX_SHAPES) {
            break;
        }
        const char *t = jstr(it, "t");
        if (!t) {
            continue;
        }
        shape_t s = {0};
        const cJSON *g = cJSON_GetObjectItemCaseSensitive(it, "g");
        s.g = (int8_t)(cJSON_IsNumber(g) && g->valueint >= 0 && g->valueint < MAX_PARTS ? g->valueint : -1);
        const cJSON *at = cJSON_GetObjectItemCaseSensitive(it, "at");
        s.at = cJSON_IsNumber(at) && at->valuedouble >= 0 ? (int32_t)LV_MIN(at->valuedouble, 20000) : -1;
        s.t = !strcmp(t, "circle") ? SH_CIRCLE : !strcmp(t, "ellipse") ? SH_ELLIPSE : !strcmp(t, "rect") ? SH_RECT
              : !strcmp(t, "poly") ? SH_POLY : !strcmp(t, "line") ? SH_LINE : !strcmp(t, "arc") ? SH_ARC : 255;
        if (s.t == 255) {
            continue;
        }
        s.fill = parse_color(jstr(it, "fill"), C_CARD, &s.fill_on);
        s.line = parse_color(jstr(it, "line"), C_DARK, &s.line_on);
        double lw = jnum(it, "lw", 0);
        s.lw = (uint8_t)(lw > 0 ? LV_MAX(1, (int)(lw * k + 0.5f)) : 0);
        s.x = (int16_t)(jnum(it, "x", 0) * k);
        s.y = (int16_t)(jnum(it, "y", 0) * k);
        switch (s.t) {
        case SH_CIRCLE:
            s.a = (int16_t)(jnum(it, "r", 0) * k);
            break;
        case SH_ELLIPSE:
            s.a = (int16_t)(jnum(it, "rx", 0) * k);
            s.b = (int16_t)(jnum(it, "ry", 0) * k);
            break;
        case SH_RECT:
            s.a = (int16_t)(jnum(it, "w", 0) * k);
            s.b = (int16_t)(jnum(it, "h", 0) * k);
            s.c = (int16_t)(jnum(it, "r", 0) * k);
            break;
        case SH_ARC:
            s.a = (int16_t)(jnum(it, "r", 0) * k);
            s.b = (int16_t)jnum(it, "a0", 0);
            s.c = (int16_t)jnum(it, "a1", 360);
            break;
        default: { /* poly, line */
            const cJSON *pts = cJSON_GetObjectItemCaseSensitive(it, "pts");
            int n = cJSON_GetArraySize(pts) / 2;
            if (n < 2 || s_npp + n > MAX_PTS) {
                continue;
            }
            s.first = (uint16_t)s_npp;
            s.n = (uint16_t)n;
            for (int i = 0; i < n; i++) {
                s_pp[s_npp].x = (int16_t)(cJSON_GetArrayItem(pts, 2 * i)->valuedouble * k);
                s_pp[s_npp].y = (int16_t)(cJSON_GetArrayItem(pts, 2 * i + 1)->valuedouble * k);
                s_npp++;
            }
        }
        }
        if (s.t == SH_LINE || s.t == SH_ARC) {
            s.fill_on = false;
            if (!s.line_on || !s.lw) {
                continue;
            }
        }
        s_sh[s_nsh++] = s;
    }
    s_shape_gap = s_nsh ? LV_MIN(180, 2600 / s_nsh) : 0;
    s_last_start = 0;
    for (int i = 0; i < s_nsh; i++) {
        s_last_start = LV_MAX(s_last_start, shape_start(i));
    }

    /* the parts: what can be tapped, and how each one moves */
    s_nparts = 0;
    s_moving = false;
    s_poke = -1;
    cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(pic, "parts"))
    {
        if (s_nparts >= MAX_PARTS) {
            break;
        }
        const cJSON *box = cJSON_GetObjectItemCaseSensitive(it, "box");
        const char *name = jstr(it, "name");
        if (!name || cJSON_GetArraySize(box) != 4) {
            continue;
        }
        part_t *pt = &s_part[s_nparts++];
        memset(pt, 0, sizeof(*pt));
        snprintf(pt->name, sizeof(pt->name), "%s", name);
        if (!to_ascii(jstr(it, "label"), pt->label, sizeof(pt->label))) {
            pt->label[0] = 0; /* the font cannot show it: she says it instead */
        }
        pt->x = (int16_t)(cJSON_GetArrayItem(box, 0)->valuedouble * k);
        pt->y = (int16_t)(cJSON_GetArrayItem(box, 1)->valuedouble * k);
        pt->w = (int16_t)(cJSON_GetArrayItem(box, 2)->valuedouble * k);
        pt->h = (int16_t)(cJSON_GetArrayItem(box, 3)->valuedouble * k);
        const char *anim = jstr(it, "anim");
        pt->anim = !anim ? ANIM_NONE : !strcmp(anim, "bob") ? ANIM_BOB : !strcmp(anim, "sway") ? ANIM_SWAY
                   : !strcmp(anim, "pulse") ? ANIM_PULSE : ANIM_NONE;
        s_moving = s_moving || pt->anim != ANIM_NONE;
    }
}

/* A drawing to trace: its colours faded towards the card's white. */
static uint32_t faint(uint32_t c)
{
    uint32_t r = (c >> 16) & 0xff, g = (c >> 8) & 0xff, b = c & 0xff;
    r += (255 - r) * 4 / 5;
    g += (255 - g) * 4 / 5;
    b += (255 - b) * 4 / 5;
    return (r << 16) | (g << 8) | b;
}

/* ------------------------------------------------------------------ the child's finger on the picture */

static void ink_clear(void)
{
    s_ink_n = 0;
    s_ink_strokes = 0;
    s_inking = false;
}

/* A point of the stroke being drawn (px in the picture box); `fresh` starts a new stroke. */
static void ink_add(int x, int y, bool fresh)
{
    x = LV_MAX(-PIC_PAD, LV_MIN(PIC_S + PIC_PAD, x));
    y = LV_MAX(-PIC_PAD, LV_MIN(PIC_S + PIC_PAD, y));
    if (fresh) {
        if (s_ink_strokes >= INK_STROKES || s_ink_n >= INK_PTS) {
            s_inking = false; /* full: the rest is not drawn */
            return;
        }
        s_ink_start[s_ink_strokes] = (uint16_t)s_ink_n;
        s_ink_col[s_ink_strokes++] = s_pen;
    } else {
        if (!s_inking || s_ink_n >= INK_PTS) {
            return;
        }
        const pt_t *last = &s_ink[s_ink_n - 1];
        if (abs(last->x - x) + abs(last->y - y) < 3) {
            return;
        }
    }
    s_ink[s_ink_n].x = (int16_t)x;
    s_ink[s_ink_n].y = (int16_t)y;
    s_ink_n++;
    s_inking = true;
    lv_area_t a; /* redraw only around the new piece */
    lv_obj_get_coords(s_paper, &a);
    int ox = a.x1 + CARD_X + PIC_PAD, oy = a.y1 + CARD_Y + PIC_PAD;
    const pt_t *p0 = &s_ink[fresh ? s_ink_n - 1 : s_ink_n - 2];
    a.x1 = ox + LV_MIN(p0->x, x) - INK_W - 2;
    a.y1 = oy + LV_MIN(p0->y, y) - INK_W - 2;
    a.x2 = ox + LV_MAX(p0->x, x) + INK_W + 2;
    a.y2 = oy + LV_MAX(p0->y, y) + INK_W + 2;
    lv_obj_invalidate_area(s_paper, &a);
}

/* The part under a tap (the nearest centre when boxes overlap), -1 for none. */
static int part_at(int x, int y)
{
    int best = -1, best_d = 1 << 30;
    for (int i = 0; i < s_nparts; i++) {
        const part_t *p = &s_part[i];
        if (x < p->x - 6 || x > p->x + p->w + 6 || y < p->y - 6 || y > p->y + p->h + 6) {
            continue;
        }
        int dx = x - (p->x + p->w / 2), dy = y - (p->y + p->h / 2), d = dx * dx + dy * dy;
        if (d < best_d) {
            best = i;
            best_d = d;
        }
    }
    return best;
}

/* Press on the picture card: a short tap names a part (or answers "find it"); a press that moves draws. */
static void paper_touch(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *in = lv_indev_active();
    if (!in || s_done) {
        return;
    }
    lv_point_t p;
    lv_indev_get_point(in, &p);
    lv_area_t c;
    lv_obj_get_coords(s_paper, &c);
    int x = p.x - (c.x1 + CARD_X + PIC_PAD), y = p.y - (c.y1 + CARD_Y + PIC_PAD);
    bool on_card = x >= -PIC_PAD && x <= PIC_S + PIC_PAD && y >= -PIC_PAD && y <= PIC_S + PIC_PAD;
    if (code == LV_EVENT_PRESSED) {
        s_pressing = on_card;
        s_inking = false;
        s_press.x = x;
        s_press.y = y;
        if (on_card && s_draw_step) {
            ink_add(x, y, true);
        }
    } else if (code == LV_EVENT_PRESSING && s_pressing) {
        if (!s_inking && abs(x - s_press.x) + abs(y - s_press.y) > TAP_SLOP) {
            ink_add(s_press.x, s_press.y, true); /* it is a drawing, not a tap */
        }
        ink_add(x, y, false);
    } else if ((code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) && s_pressing) {
        s_pressing = false;
        if (s_inking || s_draw_step) {
            s_inking = false;
            return;
        }
        int i = part_at(s_press.x, s_press.y);
        if (i >= 0) {
            s_poke = i;
            s_poke_t0 = lv_tick_get();
            lv_timer_set_period(s_tick, MOTION_MS);
            lv_timer_resume(s_tick);
            if (s_cb.on_tap && !s_quiz) { /* on a question it only jumps: no name, nothing sent */
                s_cb.on_tap(s_cb.ctx, s_part[i].name);
            }
        }
    }
}

static const uint32_t PENS[] = {0x1d2b53, 0x16a34a, 0xdc2626, 0xf59e0b, 0x2563eb};
static lv_obj_t *s_pen_btn[5];

static void pen_clicked(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    s_pen = PENS[i];
    for (int k = 0; k < 5; k++) {
        lv_obj_set_style_border_width(s_pen_btn[k], k == i ? 5 : 2, 0);
    }
}

static void ink_clear_clicked(lv_event_t *e)
{
    (void)e;
    ink_clear();
    s_mark = 0;
    lv_obj_invalidate(s_paper);
}

static void ink_done_clicked(lv_event_t *e)
{
    (void)e;
    if (s_cb.on_drawing) {
        s_cb.on_drawing(s_cb.ctx);
    }
}

static void clear_opts(void)
{
    lv_obj_clean(s_opts);
    s_nopts = 0;
    s_picked = -1;
    show(s_opts, false);
}

static void enable(lv_obj_t *b, bool on)
{
    if (on) {
        lv_obj_remove_state(b, LV_STATE_DISABLED);
    } else {
        lv_obj_add_state(b, LV_STATE_DISABLED);
    }
}

static void open_board(void)
{
    if (!s_open) {
        s_open = true;
        show(s_root, true);
        mc_face_set_visible(false);
    }
}

/* ------------------------------------------------------------------ events (LVGL task) */

static void action_clicked(lv_event_t *e)
{
    mc_lesson_action_t a = (mc_lesson_action_t)(intptr_t)lv_event_get_user_data(e);
    if (a == MC_LESSON_CLOSE && s_done) {
        mc_lesson_close(); /* the stars are showing: just go back to the face */
    }
    if (s_cb.on_action) {
        s_cb.on_action(s_cb.ctx, a);
    }
}

static void option_clicked(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (s_picked >= 0) {
        return; /* one answer at a time: the next question comes from the server */
    }
    s_picked = i;
    for (int k = 0; k < s_nopts; k++) {
        lv_obj_set_style_border_color(s_opt_btn[k], lv_color_hex(k == i ? C_BRAND : C_CARD_LN), 0);
    }
    if (s_cb.on_option) {
        s_cb.on_option(s_cb.ctx, i);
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

static lv_obj_t *button(lv_obj_t *parent, const char *text, int w, int h, uint32_t bg, uint32_t fg, lv_event_cb_t cb,
                        void *user, lv_obj_t **lbl)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
    lv_obj_set_style_radius(b, h / 2, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_40, LV_STATE_DISABLED);
    lv_obj_set_style_text_opa(b, LV_OPA_50, LV_STATE_DISABLED);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, user);
    lv_obj_t *l = label(b, &lv_font_montserrat_24, fg);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    if (lbl) {
        *lbl = l;
    }
    return b;
}

void mc_lesson_init(const mc_lesson_callbacks_t *cb)
{
    if (cb) {
        s_cb = *cb;
    }
    /* the picture's shapes and the child's ink live in PSRAM (internal RAM is short) */
    s_sh = heap_caps_calloc(MAX_SHAPES, sizeof(shape_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_pp = heap_caps_calloc(MAX_PTS, sizeof(pt_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_ink = heap_caps_calloc(INK_PTS, sizeof(pt_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_sh || !s_pp || !s_ink) {
        ESP_LOGE(TAG, "no memory for the lesson board: lessons are spoken only");
        free(s_sh);
        free(s_pp);
        free(s_ink);
        s_sh = NULL;
        s_pp = NULL;
        s_ink = NULL;
        return;
    }
    LOCK();
    lv_obj_t *scr = lv_screen_active();
    s_root = lv_obj_create(scr);
    lv_obj_remove_style_all(s_root);
    lv_obj_set_size(s_root, SCR_W, 480);
    lv_obj_set_pos(s_root, 0, 0);
    lv_obj_set_style_bg_color(s_root, lv_color_hex(C_FRAME), 0);
    lv_obj_set_style_bg_opa(s_root, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_to_index(s_root, -2); /* above the face, captions, quiz and math board; below mc_ui's notice */

    /* top bar: small face, the lesson's name, mic level, step dots, close */
    lv_obj_t *mini = mc_face_create_mini(s_root, 104);
    lv_obj_set_pos(mini, 10, 5);
    lv_obj_add_event_cb(mini, face_clicked, LV_EVENT_CLICKED, NULL);

    s_name = label(s_root, &lv_font_montserrat_24, C_TEXT);
    lv_obj_set_width(s_name, 330);
    lv_label_set_long_mode(s_name, LV_LABEL_LONG_DOT);
    lv_obj_set_pos(s_name, 126, 16);

    s_mic = lv_obj_create(s_root);
    lv_obj_remove_style_all(s_mic);
    lv_obj_set_size(s_mic, 140, 7);
    lv_obj_set_pos(s_mic, 128, 52);
    lv_obj_set_style_radius(s_mic, 4, 0);
    lv_obj_set_style_bg_color(s_mic, lv_color_hex(C_BTN), 0);
    lv_obj_set_style_bg_opa(s_mic, LV_OPA_COVER, 0);
    lv_obj_set_style_clip_corner(s_mic, true, 0);
    s_mic_fill = lv_obj_create(s_mic);
    lv_obj_remove_style_all(s_mic_fill);
    lv_obj_set_size(s_mic_fill, 0, 7);
    lv_obj_set_style_bg_color(s_mic_fill, lv_color_hex(C_MIC), 0);
    lv_obj_set_style_bg_opa(s_mic_fill, LV_OPA_COVER, 0);
    lv_obj_add_flag(s_mic, LV_OBJ_FLAG_HIDDEN);

    s_dots = lv_obj_create(s_root);
    lv_obj_remove_style_all(s_dots);
    lv_obj_set_size(s_dots, 250, 30);
    lv_obj_align(s_dots, LV_ALIGN_TOP_RIGHT, -84, 21);
    lv_obj_set_flex_flow(s_dots, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_dots, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(s_dots, 6, 0);
    lv_obj_remove_flag(s_dots, LV_OBJ_FLAG_SCROLLABLE);
    for (int i = 0; i <= MAX_DOTS; i++) {
        s_dot[i] = lv_obj_create(s_dots);
        lv_obj_remove_style_all(s_dot[i]);
        lv_obj_set_size(s_dot[i], 11, 11);
        lv_obj_set_style_radius(s_dot[i], LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(s_dot[i], LV_OPA_COVER, 0);
        lv_obj_add_flag(s_dot[i], LV_OBJ_FLAG_HIDDEN);
    }

    lv_obj_t *close = button(s_root, LV_SYMBOL_CLOSE, 60, 60, C_CARD, C_DARK, action_clicked,
                             (void *)(intptr_t)MC_LESSON_CLOSE, NULL);
    lv_obj_align(close, LV_ALIGN_TOP_RIGHT, -12, 6);

    /* the whiteboard: ruled paper, picture card, tick/cross and confetti are drawn by draw_paper */
    s_paper = lv_obj_create(s_root);
    lv_obj_remove_style_all(s_paper);
    lv_obj_set_pos(s_paper, PAPER_X, PAPER_Y);
    lv_obj_set_size(s_paper, PAPER_W, PAPER_H);
    lv_obj_set_style_bg_color(s_paper, lv_color_hex(C_PAPER), 0);
    lv_obj_set_style_bg_opa(s_paper, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_paper, 14, 0);
    lv_obj_set_style_clip_corner(s_paper, false, 0);
    lv_obj_remove_flag(s_paper, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_paper, draw_paper, LV_EVENT_DRAW_MAIN_END, NULL);
    lv_obj_add_flag(s_paper, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_paper, paper_touch, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_paper, paper_touch, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(s_paper, paper_touch, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s_paper, paper_touch, LV_EVENT_PRESS_LOST, NULL);

    /* the words: kind of step, title, (stars), lines, answers */
    s_text = lv_obj_create(s_paper);
    lv_obj_remove_style_all(s_text);
    lv_obj_set_pos(s_text, TEXT_X, 12);
    lv_obj_set_size(s_text, TEXT_W, TEXT_H);
    lv_obj_set_flex_flow(s_text, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_text, 8, 0);
    lv_obj_remove_flag(s_text, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(s_text, LV_OBJ_FLAG_CLICKABLE);

    s_kind = label(s_text, &lv_font_montserrat_20, C_BRAND);
    lv_obj_set_style_bg_opa(s_kind, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_kind, 16, 0);
    lv_obj_set_style_pad_hor(s_kind, 14, 0);
    lv_obj_set_style_pad_ver(s_kind, 5, 0);

    s_title = label(s_text, &lv_font_montserrat_32, C_TITLE);
    lv_obj_set_width(s_title, TEXT_W);
    lv_label_set_long_mode(s_title, LV_LABEL_LONG_WRAP);

    s_stars = lv_obj_create(s_text);
    lv_obj_remove_style_all(s_stars);
    lv_obj_set_size(s_stars, TEXT_W, 54);
    lv_obj_add_event_cb(s_stars, draw_stars, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_add_flag(s_stars, LV_OBJ_FLAG_HIDDEN);

    s_words = lv_obj_create(s_text);
    lv_obj_remove_style_all(s_words);
    lv_obj_set_width(s_words, TEXT_W);
    lv_obj_set_height(s_words, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(s_words, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_column(s_words, 8, 0);
    lv_obj_set_style_pad_row(s_words, 6, 0);
    lv_obj_remove_flag(s_words, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(s_words, LV_OBJ_FLAG_CLICKABLE);
    rough_build();

    s_opts = lv_obj_create(s_text);
    lv_obj_remove_style_all(s_opts);
    lv_obj_set_width(s_opts, TEXT_W);
    lv_obj_set_height(s_opts, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(s_opts, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_column(s_opts, 10, 0);
    lv_obj_set_style_pad_row(s_opts, 10, 0);
    lv_obj_remove_flag(s_opts, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_opts, LV_OBJ_FLAG_HIDDEN);

    /* bottom: Back, Again, a hint, Next */
    s_back = button(s_root, LV_SYMBOL_LEFT " Back", 150, 60, C_CARD, C_DARK, action_clicked,
                    (void *)(intptr_t)MC_LESSON_BACK, NULL);
    lv_obj_set_pos(s_back, 12, BOT_Y + 4);
    s_again = button(s_root, LV_SYMBOL_REFRESH " Again", 160, 60, C_CARD, C_DARK, action_clicked,
                     (void *)(intptr_t)MC_LESSON_REPEAT, NULL);
    lv_obj_set_pos(s_again, 174, BOT_Y + 4);
    s_hint = label(s_root, &lv_font_montserrat_16, 0xc6cdf5);
    lv_obj_set_width(s_hint, 230);
    lv_label_set_long_mode(s_hint, LV_LABEL_LONG_WRAP);
    lv_obj_set_pos(s_hint, 350, BOT_Y + 14);
    s_next = button(s_root, "Next " LV_SYMBOL_RIGHT, 190, 60, C_BRAND, 0xffffff, action_clicked,
                    (void *)(intptr_t)MC_LESSON_NEXT, &s_next_lbl);
    lv_obj_set_pos(s_next, SCR_W - 202, BOT_Y + 4);

    s_tick = lv_timer_create(tick, FRAME_MS, NULL);
    lv_timer_pause(s_tick);
    UNLOCK();
    ESP_LOGI(TAG, "lesson board ready");
}

/* ------------------------------------------------------------------ public (any task) */

void mc_lesson_show(const cJSON *m)
{
    if (!s_root) {
        return;
    }
    LOCK();
    const char *kind = jstr(m, "kind");
    s_step = (int)jnum(m, "step", 1);
    s_total = (int)jnum(m, "total", 1);
    s_done = kind && !strcmp(kind, "done");
    s_quiz = false;
    rough_hide();
    s_mark = 0;
    s_find_step = cJSON_IsObject(cJSON_GetObjectItemCaseSensitive(m, "find"));
    const cJSON *draw = cJSON_GetObjectItemCaseSensitive(m, "draw");
    s_draw_step = cJSON_IsObject(draw);
    ink_clear();
    const cJSON *auto_next = cJSON_GetObjectItemCaseSensitive(m, "auto_next");
    s_auto = cJSON_IsTrue(auto_next);
    const char *lang = jstr(m, "language");

    char buf[200];
    to_ascii(jstr(m, "lesson_title"), buf, sizeof(buf));
    lv_label_set_text(s_name, buf);
    set_dots(s_step, s_total, false);
    set_kind(kind, NULL);

    /* the title and lines, if the font can show them */
    const cJSON *lines = cJSON_GetObjectItemCaseSensitive(m, "lines");
    const cJSON *highlight = cJSON_GetObjectItemCaseSensitive(m, "highlight");
    const char *title = jstr(m, "title");
    bool latin = to_ascii(title, buf, sizeof(buf));
    const cJSON *it;
    cJSON_ArrayForEach(it, lines)
    {
        char tmp[400];
        latin = latin && (!cJSON_IsString(it) || to_ascii(it->valuestring, tmp, sizeof(tmp)));
    }
    size_t len = text_len(lines);
    s_read_ms = LV_MIN(16000, 2500 + 65 * (int)(len + (title ? strlen(title) : 0)));
    if (!latin) {
        snprintf(buf, sizeof(buf), "Listen to Mab Cat");
    }
    lv_obj_set_style_text_font(s_title, strlen(buf) > 26 ? &lv_font_montserrat_24 : &lv_font_montserrat_32, 0);
    lv_label_set_text(s_title, buf);
    fade_in(s_title, 80, 300);

    lv_obj_clean(s_words);
    int count = 0;
    uint32_t delay = 300;
    const lv_font_t *font = len > 150 ? &lv_font_montserrat_20 : &lv_font_montserrat_24;
    if (latin) {
        bool first = true;
        cJSON_ArrayForEach(it, lines)
        {
            if (cJSON_IsString(it)) {
                delay = write_line(it->valuestring, highlight, font, delay, !first, &count);
                first = false;
            }
        }
    } else {
        char note[96];
        snprintf(note, sizeof(note), "Mab Cat is saying this in %s.", lang_name(lang));
        delay = write_line(note, NULL, &lv_font_montserrat_24, delay, false, &count);
    }

    /* the done screen: stars, and the next lesson */
    clear_opts();
    show(s_stars, s_done);
    s_confetti = s_done;
    if (s_done) {
        s_stars_on = (int)jnum(m, "stars", 0);
        s_stars_of = (int)jnum(m, "out_of", 0);
        show(s_stars, s_stars_of > 0);
        const cJSON *nxt = cJSON_GetObjectItemCaseSensitive(m, "next_lesson");
        if (cJSON_IsObject(nxt)) {
            char nt[80], txt[110];
            to_ascii(jstr(nxt, "title"), nt, sizeof(nt));
            snprintf(txt, sizeof(txt), "Next lesson: %.60s " LV_SYMBOL_RIGHT, nt);
            lv_obj_t *b = button(s_opts, txt, TEXT_W, 56, C_BRAND, 0xffffff, action_clicked,
                                 (void *)(intptr_t)MC_LESSON_NEXT, NULL);
            lv_obj_set_style_radius(b, 18, 0);
            lv_obj_t *l = lv_obj_get_child(b, 0);
            lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
            lv_obj_set_width(l, TEXT_W - 30);
            lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
            show(s_opts, true);
        }
        enable(s_next, cJSON_IsObject(nxt));
    } else {
        enable(s_next, true);
    }
    enable(s_back, s_step > 1 && !s_done);
    enable(s_again, !s_done);

    if (s_draw_step) { /* "draw it": pens, Clear and Done; her drawing faint on the card to trace */
        for (int i = 0; i < 5; i++) {
            lv_obj_t *b = lv_button_create(s_opts);
            lv_obj_set_size(b, 54, 54);
            lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_color(b, lv_color_hex(PENS[i]), 0);
            lv_obj_set_style_border_color(b, lv_color_hex(0xffffff), 0);
            lv_obj_set_style_border_width(b, i == 0 ? 5 : 2, 0);
            lv_obj_set_style_shadow_width(b, 6, 0);
            lv_obj_add_event_cb(b, pen_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)i);
            s_pen_btn[i] = b;
        }
        s_pen = PENS[0];
        button(s_opts, LV_SYMBOL_TRASH " Clear", 150, 56, C_CARD, C_DARK, ink_clear_clicked, NULL, NULL);
        button(s_opts, LV_SYMBOL_OK " Done", 150, 56, C_GOOD, 0xffffff, ink_done_clicked, NULL, NULL);
        show(s_opts, true);
    }
    lv_label_set_text(s_hint, s_done ? "" : s_draw_step ? "Draw with your finger, then tap Done"
                              : s_find_step ? "Tap the right picture" : "Tap the picture, or my face to ask");

    if (s_draw_step) {
        parse_picture(cJSON_GetObjectItemCaseSensitive(draw, "picture"));
        for (int i = 0; i < s_nsh; i++) {
            s_sh[i].fill = faint(s_sh[i].fill);
            s_sh[i].line = faint(s_sh[i].line);
            s_sh[i].g = -1;
        }
        s_nparts = 0;
        s_moving = false;
    } else {
        parse_picture(cJSON_GetObjectItemCaseSensitive(m, "picture"));
    }
    open_board();
    start_anim();
    UNLOCK();
}

void mc_lesson_quiz(const char *question, const char *const *options, int count, const cJSON *picture)
{
    if (!s_root || !s_open) {
        return;
    }
    LOCK();
    s_quiz = true;
    s_done = false;
    rough_hide();
    s_confetti = false;
    s_mark = 0;
    s_find_step = s_draw_step = false;
    ink_clear();
    set_kind("quiz", "? Question");
    set_dots(s_total, s_total, true);
    char buf[300];
    bool latin = to_ascii(question, buf, sizeof(buf));
    lv_obj_set_style_text_font(s_title, strlen(buf) > 60 ? &lv_font_montserrat_24 : &lv_font_montserrat_32, 0);
    lv_label_set_text(s_title, latin ? buf : "Listen to Mab Cat's question");
    fade_in(s_title, 50, 300);
    lv_obj_clean(s_words);
    show(s_stars, false);
    clear_opts();
    int words = 0;
    if (count <= 0) {
        write_line("Say your answer!", NULL, &lv_font_montserrat_20, 400, false, &words);
    }
    for (int i = 0; i < count && i < 4; i++) {
        char ob[120];
        if (!to_ascii(options[i], ob, sizeof(ob)) || !ob[0]) {
            snprintf(ob, sizeof(ob), "%d", i + 1);
        }
        lv_obj_t *b = button(s_opts, ob, TEXT_W / 2 - 6, 64, C_CARD, C_DARK, option_clicked, (void *)(intptr_t)i, NULL);
        lv_obj_set_style_radius(b, 16, 0);
        lv_obj_set_style_border_width(b, 3, 0);
        lv_obj_set_style_border_color(b, lv_color_hex(C_CARD_LN), 0);
        lv_obj_t *l = lv_obj_get_child(b, 0);
        lv_obj_set_width(l, TEXT_W / 2 - 26);
        lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(l, strlen(ob) > 18 ? &lv_font_montserrat_16 : &lv_font_montserrat_20, 0);
        s_opt_btn[s_nopts++] = b;
    }
    show(s_opts, count > 0);
    enable(s_back, false);
    enable(s_again, false);
    enable(s_next, false);
    lv_label_set_text(s_hint, "Have a go - it's fine to say \"I don't know\"");
    const cJSON *shapes = cJSON_GetObjectItemCaseSensitive(picture, "shapes");
    if (cJSON_IsArray(shapes) && cJSON_GetArraySize(shapes) > 0) { /* the question's own moving picture */
        parse_picture(picture);
        start_anim();
        UNLOCK();
        return;
    }
    /* a big question mark on the card */
    static const char *QPIC =
        "{\"shapes\":[{\"t\":\"circle\",\"x\":50,\"y\":50,\"r\":40,\"fill\":\"#efe6ff\",\"line\":\"#6d2fd6\",\"lw\":3},"
        "{\"t\":\"arc\",\"x\":50,\"y\":38,\"r\":15,\"a0\":180,\"a1\":90,\"line\":\"#6d2fd6\",\"lw\":7},"
        "{\"t\":\"line\",\"pts\":[50,53,50,62],\"line\":\"#6d2fd6\",\"lw\":7},"
        "{\"t\":\"circle\",\"x\":50,\"y\":75,\"r\":4.5,\"fill\":\"#6d2fd6\"}]}";
    cJSON *q = cJSON_Parse(QPIC);
    parse_picture(q);
    cJSON_Delete(q);
    start_anim();
    UNLOCK();
}

void mc_lesson_quiz_help(const cJSON *m)
{
    if (!s_root || !s_open || !s_quiz || !m) {
        return;
    }
    const char *kind = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "kind"));
    const char *title = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "title"));
    const char *your_turn = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "your_turn"));
    const char *note = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "note"));
    const cJSON *lines = cJSON_GetObjectItemCaseSensitive(m, "lines");
    const cJSON *highlight = cJSON_GetObjectItemCaseSensitive(m, "highlight");
    kind = kind ? kind : "";
    bool example = !strcmp(kind, "example"), guided = !strcmp(kind, "guided"), together = !strcmp(kind, "together");
    bool walk = !strcmp(kind, "walk");
    const char *ask = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "ask"));
    LOCK();
    char buf[64];
    bool latin = title && to_ascii(title, buf, sizeof(buf)) && buf[0];
    set_kind("quiz", latin ? buf : !strcmp(kind, "hint") ? "Hint" : together ? "Together" : example ? "Rough sheet"
                                 : walk ? "Step by step" : guided ? "Finish it" : "Let's learn");
    lv_obj_clean(s_words);
    int count = 0;
    uint32_t delay = 300;
    if (example) { /* the worked example goes on the rough sheet; here: your turn now */
        char nb[200];
        delay = write_line(note && to_ascii(note, nb, sizeof(nb)) && nb[0] ? note : "Now you try yours. Take your time!",
                           NULL, &lv_font_montserrat_24, delay, false, &count);
        rough_show(title, lines, your_turn, false, 0);
    } else if (walk) { /* their own question on the sheet, one small step at a time; here: the small question */
        char ab[200];
        delay = write_line(ask && to_ascii(ask, ab, sizeof(ab)) && ab[0] ? ask : "(Mab Cat is asking you)", NULL,
                           &lv_font_montserrat_24, delay, false, &count);
        rough_show(title, lines, your_turn, true, (int)jnum(m, "new_from", 0));
    } else {
        bool first = true, shown = false;
        const cJSON *it;
        cJSON_ArrayForEach(it, lines)
        {
            char lb[300];
            if (cJSON_IsString(it) && to_ascii(it->valuestring, lb, sizeof(lb))) {
                /* guided: the child's own working with a gap ("7 + 5 = ?", "Sunlight and ___") */
                delay = write_line(it->valuestring, highlight, guided ? &lv_font_montserrat_32 : &lv_font_montserrat_20,
                                   delay, !first, &count);
                first = false;
                shown = true;
            }
        }
        if (!shown && cJSON_GetArraySize(lines) > 0) {
            write_line("(Mab Cat is saying it)", NULL, &lv_font_montserrat_20, delay, false, &count);
        }
    }
    const cJSON *pic = cJSON_GetObjectItemCaseSensitive(m, "picture");
    s_mark = 0;
    lv_label_set_text(s_hint, together ? "Say it with Mab Cat!" : guided ? "Finish it with Mab Cat"
                              : walk ? "Say it - one small step at a time"
                                     : "Take your time - tell Mab Cat what you think");
    if (cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(pic, "shapes"))) {
        rough_hide();
        ink_clear();
        parse_picture(pic); /* the lesson's own step, drawn again */
        start_anim();
    } else {
        lv_obj_invalidate(s_paper); /* the question's picture (or the rough sheet) stays */
    }
    UNLOCK();
}

void mc_lesson_mark(bool correct)
{
    if (!s_root || !s_open || !s_quiz) {
        return;
    }
    LOCK();
    s_mark = correct ? 1 : 2;
    s_mark_t0 = lv_tick_get();
    if (s_picked >= 0 && s_picked < s_nopts) {
        lv_obj_t *b = s_opt_btn[s_picked];
        lv_obj_set_style_bg_color(b, lv_color_hex(correct ? 0xe2f6ed : 0xfde8ea), 0);
        lv_obj_set_style_border_color(b, lv_color_hex(correct ? C_GOOD : C_BAD), 0);
    }
    if (!correct) {
        s_picked = -1; /* try again */
    }
    lv_timer_set_period(s_tick, FRAME_MS);
    lv_timer_resume(s_tick);
    lv_obj_invalidate(s_paper);
    UNLOCK();
}

void mc_lesson_teach_mark(const cJSON *m)
{
    if (!s_root || !s_open || s_quiz) {
        return;
    }
    LOCK();
    const cJSON *st = cJSON_GetObjectItemCaseSensitive(m, "step");
    if (!cJSON_IsNumber(st) || st->valueint == s_step) {
        bool correct = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(m, "correct"));
        s_mark = correct ? 1 : 2;
        s_mark_t0 = lv_tick_get();
        s_auto = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(m, "auto_next"));
        const char *part = jstr(m, "part");
        for (int i = 0; part && i < s_nparts; i++) {
            if (!strcmp(s_part[i].name, part) && (correct || s_auto)) { /* the right one jumps */
                s_poke = i;
                s_poke_t0 = lv_tick_get();
            }
        }
        lv_timer_set_period(s_tick, FRAME_MS);
        lv_timer_resume(s_tick);
        lv_obj_invalidate(s_paper);
    }
    UNLOCK();
}

cJSON *mc_lesson_drawing(void)
{
    cJSON *arr = cJSON_CreateArray();
    if (!s_root || !arr) {
        return arr;
    }
    LOCK();
    for (int k = 0; k < s_ink_strokes; k++) {
        int a = s_ink_start[k], b = k + 1 < s_ink_strokes ? s_ink_start[k + 1] : s_ink_n;
        cJSON *o = cJSON_CreateObject();
        cJSON *pts = cJSON_CreateArray();
        for (int i = a; i < b; i++) { /* px -> the picture's 100 x 100 box */
            cJSON_AddItemToArray(pts, cJSON_CreateNumber(LV_MAX(0, LV_MIN(100, s_ink[i].x * 100 / PIC_S))));
            cJSON_AddItemToArray(pts, cJSON_CreateNumber(LV_MAX(0, LV_MIN(100, s_ink[i].y * 100 / PIC_S))));
        }
        char col[8];
        snprintf(col, sizeof(col), "#%06lx", (unsigned long)(s_ink_col[k] & 0xffffff));
        cJSON_AddItemToObject(o, "pts", pts);
        cJSON_AddStringToObject(o, "color", col);
        cJSON_AddItemToArray(arr, o);
    }
    UNLOCK();
    return arr;
}

bool mc_lesson_draw_step(void)
{
    return s_open && s_draw_step;
}

void mc_lesson_close(void)
{
    if (!s_root) {
        return;
    }
    LOCK();
    if (s_open) {
        s_open = false;
        s_step = 0;
        s_done = s_quiz = s_confetti = false;
        s_find_step = s_draw_step = false;
        s_mark = 0;
        ink_clear();
        rough_hide();
        lv_timer_pause(s_tick);
        lv_obj_clean(s_words);
        clear_opts();
        show(s_root, false);
        mc_face_set_visible(true);
    }
    UNLOCK();
}

bool mc_lesson_ready(void)
{
    return s_root != NULL;
}

bool mc_lesson_active(void)
{
    return s_open;
}

int mc_lesson_step(void)
{
    return s_open ? s_step : 0;
}

bool mc_lesson_auto_next(void)
{
    return s_open && s_auto && !s_quiz;
}

bool mc_lesson_done_screen(void)
{
    return s_open && s_done;
}

int mc_lesson_read_ms(void)
{
    return s_read_ms;
}

void mc_lesson_set_level(int level)
{
    if (!s_root) {
        return;
    }
    int shown = level < 0 ? -1 : level * 140 / 100;
    if (shown == s_mic_shown) {
        return;
    }
    s_mic_shown = shown;
    LOCK();
    show(s_mic, level >= 0);
    if (level >= 0) {
        lv_obj_set_width(s_mic_fill, LV_MIN(140, shown));
    }
    UNLOCK();
}
