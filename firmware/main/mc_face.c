#include "mc_face.h"

#include <math.h>
#include <string.h>

/* Colours from robot.js */
#define C_BEZEL   0x0b0d2b
#define C_SCREEN  0x1c1d72
#define C_IRIS    0x3140c9
#define C_RING    0xbdf3ff
#define C_LINE    0xe8f6ff
#define C_WHITE   0xffffff
#define C_BROW    0x7fe3ff
#define C_NOSE    0x9fdcff
#define C_PINK    0xf49bc4
#define C_STAR    0xffd84d
#define C_THINK   0xa78bfa
#define C_ZZZ     0x8fa2ff
#define C_WAVE    0x22d3ee

static const char *const NAMES[MC_EXPR_COUNT] = {
    "neutral", "happy", "excited", "thinking", "listening", "speaking", "sleeping", "concerned", "surprised",
};

static lv_obj_t *s_obj;      /* the full-screen face */
#define MAX_MINI 2
static lv_obj_t *s_mini[MAX_MINI]; /* small faces in the top bars of the math board and the lesson board */
static int s_nmini;
static mc_expr_t s_expr = MC_EXPR_NEUTRAL;
static bool s_mouth_open;
static lv_timer_t *s_mouth_timer;

/* Drawing origin (face object's top-left on the screen) and scale. All drawing code uses the
 * 800 x 480 design coordinates of robot.js; the helpers below scale them for the small face. */
static int32_t s_ox, s_oy;
static float s_k = 1.0f;

static inline int32_t SX(float v)
{
    return s_ox + (int32_t)lroundf(v * s_k);
}

static inline int32_t SY(float v)
{
    return s_oy + (int32_t)lroundf(v * s_k);
}

static inline int32_t SZ(float v) /* a size: never 0 so thin lines stay visible */
{
    int32_t r = (int32_t)lroundf(v * s_k);
    return r < 1 ? 1 : r;
}

mc_expr_t mc_face_expr_from_name(const char *name)
{
    for (int i = 0; name && i < MC_EXPR_COUNT; i++) {
        if (!strcmp(name, NAMES[i])) {
            return (mc_expr_t)i;
        }
    }
    return MC_EXPR_NEUTRAL;
}

const char *mc_face_expr_name(mc_expr_t e)
{
    return (e >= 0 && e < MC_EXPR_COUNT) ? NAMES[e] : "neutral";
}

/* ------------------------------------------------------------------ primitives */

static void fill_ellipse(lv_layer_t *L, int cx, int cy, int rx, int ry, uint32_t color, int border, uint32_t border_color)
{
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = lv_color_hex(color);
    d.bg_opa = LV_OPA_COVER;
    d.radius = LV_RADIUS_CIRCLE;
    d.border_width = border ? SZ(border) : 0;
    d.border_color = lv_color_hex(border_color);
    d.border_opa = border ? LV_OPA_COVER : LV_OPA_TRANSP;
    lv_area_t a = {SX(cx - rx), SY(cy - ry), SX(cx + rx), SY(cy + ry)};
    lv_draw_rect(L, &d, &a);
}

static void circle(lv_layer_t *L, int cx, int cy, int r, uint32_t color)
{
    fill_ellipse(L, cx, cy, r, r, color, 0, 0);
}

static void line(lv_layer_t *L, int x1, int y1, int x2, int y2, int width, uint32_t color, lv_opa_t opa)
{
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.p1.x = SX(x1);
    d.p1.y = SY(y1);
    d.p2.x = SX(x2);
    d.p2.y = SY(y2);
    d.width = SZ(width);
    d.color = lv_color_hex(color);
    d.opa = opa;
    d.round_start = 1;
    d.round_end = 1;
    lv_draw_line(L, &d);
}

static void triangle(lv_layer_t *L, float x0, float y0, float x1, float y1, float x2, float y2, uint32_t color)
{
    lv_draw_triangle_dsc_t d;
    lv_draw_triangle_dsc_init(&d);
    d.bg_color = lv_color_hex(color);
    d.bg_opa = LV_OPA_COVER;
    d.p[0].x = SX(x0);
    d.p[0].y = SY(y0);
    d.p[1].x = SX(x1);
    d.p[1].y = SY(y1);
    d.p[2].x = SX(x2);
    d.p[2].y = SY(y2);
    lv_draw_triangle(L, &d);
}

typedef enum { BULGE_UP, BULGE_DOWN, BULGE_RIGHT } bulge_t;

/*
 * The SVG uses quadratic curves "M a Q c b" whose control point is 2*s away from the chord.
 * We draw the matching circular arc: chord centre (mx,my), half-chord h, bulge s.
 */
static void curve(lv_layer_t *L, int mx, int my, int h, int s, bulge_t dir, int width, uint32_t color)
{
    float R = ((float)h * h + (float)s * s) / (2.0f * s);
    float half = asinf((float)h / R) * 180.0f / (float)M_PI;
    lv_draw_arc_dsc_t d;
    lv_draw_arc_dsc_init(&d);
    d.color = lv_color_hex(color);
    d.width = SZ(width);
    d.rounded = 1;
    d.opa = LV_OPA_COVER;
    d.radius = (uint16_t)lroundf((R + width / 2.0f) * s_k); /* LVGL radius is the outer edge */
    float base;
    switch (dir) {
    case BULGE_UP:
        d.center.x = SX(mx);
        d.center.y = SY(my - s + R);
        base = 270.0f;
        break;
    case BULGE_DOWN:
        d.center.x = SX(mx);
        d.center.y = SY(my + s - R);
        base = 90.0f;
        break;
    default: /* BULGE_RIGHT: vertical chord */
        d.center.x = SX(mx + s - R);
        d.center.y = SY(my);
        base = 360.0f;
        break;
    }
    d.start_angle = (int32_t)lroundf(fmodf(base - half, 360.0f));
    d.end_angle = (int32_t)lroundf(fmodf(base + half, 360.0f));
    lv_draw_arc(L, &d);
}

static void text(lv_layer_t *L, int x, int y_baseline, const char *t, const lv_font_t *font, uint32_t color)
{
    if (s_k < 0.5f) {
        return; /* no font that small: the small face shows sleep without the "z z" */
    }
    lv_draw_label_dsc_t d;
    lv_draw_label_dsc_init(&d);
    d.text = t;
    d.font = font;
    d.color = lv_color_hex(color);
    int32_t h = lv_font_get_line_height(font);
    lv_area_t a = {SX(x), SY(y_baseline) - h, SX(x) + 120, SY(y_baseline)};
    lv_draw_label(L, &d, &a);
}

/* ------------------------------------------------------------------ face parts */

static void eye_ball(lv_layer_t *L, int x, int y, int r)
{
    circle(L, x, y, r, C_RING);
    circle(L, x, y + 6, (int)lroundf(r * 0.8f), C_IRIS);
}

static void star(lv_layer_t *L, float cx, float cy, float R, float r)
{
    float px[10], py[10];
    for (int i = 0; i < 10; i++) {
        float a = (float)M_PI / 5.0f * i - (float)M_PI / 2.0f;
        float rr = (i % 2) ? r : R;
        px[i] = cx + rr * cosf(a);
        py[i] = cy + rr * sinf(a);
    }
    for (int i = 0; i < 10; i++) {
        int j = (i + 1) % 10;
        triangle(L, cx, cy, px[i], py[i], px[j], py[j], C_STAR);
    }
}

static void draw_eye(lv_layer_t *L, mc_expr_t e, int x, int i)
{
    switch (e) {
    case MC_EXPR_HAPPY:
        curve(L, x, 262, 70, 46, BULGE_UP, 22, C_RING);
        break;
    case MC_EXPR_EXCITED:
        star(L, x, 240, 72, 32);
        break;
    case MC_EXPR_THINKING:
        fill_ellipse(L, x, 240, 70, i ? 44 : 70, C_RING, 0, 0);
        circle(L, x + 24, i ? 232 : 214, i ? 30 : 46, C_IRIS);
        break;
    case MC_EXPR_LISTENING:
        eye_ball(L, x, 236, 80);
        circle(L, x + 26, 206, 20, C_WHITE);
        break;
    case MC_EXPR_SLEEPING:
        curve(L, x, 248, 66, 26, BULGE_DOWN, 18, C_RING);
        break;
    case MC_EXPR_CONCERNED:
        eye_ball(L, x, 252, 62);
        line(L, x - 64, i ? 150 : 168, x + 64, i ? 168 : 150, 14, C_RING, LV_OPA_COVER);
        break;
    case MC_EXPR_SURPRISED:
        circle(L, x, 236, 80, C_RING);
        circle(L, x, 236, 30, C_IRIS);
        break;
    case MC_EXPR_NEUTRAL:
    case MC_EXPR_SPEAKING:
    default:
        eye_ball(L, x, 240, 70);
        circle(L, x + 22, 214, 18, C_WHITE);
        break;
    }
}

static void draw_mouth(lv_layer_t *L, mc_expr_t e)
{
    bool open = e == MC_EXPR_SURPRISED || (e == MC_EXPR_SPEAKING && s_mouth_open);
    if (open) {
        fill_ellipse(L, 400, 384, 38, 28, C_BEZEL, 6, C_LINE);
        fill_ellipse(L, 400, 396, 20, 10, C_PINK, 0, 0);
    } else if (e == MC_EXPR_HAPPY || e == MC_EXPR_EXCITED) {
        curve(L, 400, 362, 70, 39, BULGE_DOWN, 10, C_LINE); /* smile */
    } else if (e == MC_EXPR_CONCERNED || e == MC_EXPR_SLEEPING) {
        line(L, 360, 384, 440, 384, 9, C_LINE, LV_OPA_COVER); /* flat */
    } else {
        curve(L, 375, 372, 25, 14, BULGE_DOWN, 9, C_LINE); /* closed "w" mouth */
        curve(L, 425, 372, 25, 14, BULGE_DOWN, 9, C_LINE);
    }
}

static void draw_face(lv_event_t *ev)
{
    lv_layer_t *L = lv_event_get_layer(ev);
    lv_obj_t *obj = lv_event_get_target(ev);
    lv_area_t c;
    lv_obj_get_coords(obj, &c);
    s_ox = c.x1;
    s_oy = c.y1;
    s_k = (float)lv_area_get_width(&c) / 800.0f;
    mc_expr_t e = s_expr;

    /* screen + bezel */
    lv_draw_rect_dsc_t bg;
    lv_draw_rect_dsc_init(&bg);
    bg.bg_color = lv_color_hex(C_BEZEL);
    bg.bg_opa = LV_OPA_COVER;
    lv_draw_rect(L, &bg, &c);
    bg.bg_color = lv_color_hex(C_SCREEN);
    bg.radius = SZ(110);
    lv_area_t inner = {c.x1 + SZ(6), c.y1 + SZ(6), c.x2 - SZ(6), c.y2 - SZ(6)};
    lv_draw_rect(L, &bg, &inner);

    /* brows */
    if (e == MC_EXPR_NEUTRAL || e == MC_EXPR_LISTENING || e == MC_EXPR_SPEAKING || e == MC_EXPR_HAPPY) {
        curve(L, 250, 120, 80, 22, BULGE_UP, 16, C_BROW);
        curve(L, 550, 120, 80, 22, BULGE_UP, 16, C_BROW);
    }
    draw_eye(L, e, 250, 0);
    draw_eye(L, e, 550, 1);

    /* nose */
    triangle(L, 380, 318, 400, 338, 420, 318, C_NOSE);
    draw_mouth(L, e);

    /* whiskers */
    line(L, 60, 330, 170, 340, 7, C_NOSE, LV_OPA_80);
    line(L, 60, 370, 165, 362, 7, C_NOSE, LV_OPA_80);
    line(L, 740, 330, 630, 340, 7, C_NOSE, LV_OPA_80);
    line(L, 740, 370, 635, 362, 7, C_NOSE, LV_OPA_80);

    /* extras */
    if (e == MC_EXPR_THINKING) {
        circle(L, 660, 130, 16, C_THINK);
        circle(L, 700, 88, 24, C_THINK);
        circle(L, 740, 40, 10, C_THINK);
    } else if (e == MC_EXPR_SLEEPING) {
        text(L, 640, 150, "z", &lv_font_montserrat_48, C_ZZZ);
        text(L, 700, 90, "z", &lv_font_montserrat_32, C_ZZZ);
    } else if (e == MC_EXPR_LISTENING) {
        curve(L, 690, 240, 40, 18, BULGE_RIGHT, 10, C_WAVE);
        curve(L, 720, 240, 64, 33, BULGE_RIGHT, 10, C_WAVE);
    }
}

/* ------------------------------------------------------------------ public */

static void invalidate_mouth(lv_obj_t *obj)
{
    if (!obj) {
        return; /* hidden objects are skipped by LVGL itself */
    }
    lv_area_t c, a;
    lv_obj_get_coords(obj, &c);
    float k = (float)lv_area_get_width(&c) / 800.0f;
    a.x1 = c.x1 + (int32_t)(340 * k);
    a.y1 = c.y1 + (int32_t)(340 * k);
    a.x2 = c.x1 + (int32_t)(460 * k) + 1;
    a.y2 = c.y1 + (int32_t)(420 * k) + 1;
    lv_obj_invalidate_area(obj, &a); /* redraw only the mouth */
}

static void mouth_tick(lv_timer_t *t)
{
    (void)t;
    s_mouth_open = !s_mouth_open;
    invalidate_mouth(s_obj);
    for (int i = 0; i < s_nmini; i++) {
        invalidate_mouth(s_mini[i]);
    }
}

static lv_obj_t *face_obj(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(o, draw_face, LV_EVENT_DRAW_MAIN, NULL);
    if (!s_mouth_timer) {
        s_mouth_timer = lv_timer_create(mouth_tick, 160, NULL);
        lv_timer_pause(s_mouth_timer);
    }
    return o;
}

lv_obj_t *mc_face_create(lv_obj_t *parent)
{
    s_obj = face_obj(parent);
    lv_obj_set_size(s_obj, lv_pct(100), lv_pct(100));
    return s_obj;
}

lv_obj_t *mc_face_create_mini(lv_obj_t *parent, int32_t width)
{
    lv_obj_t *o = face_obj(parent);
    lv_obj_set_size(o, width, width * 480 / 800);
    if (s_nmini < MAX_MINI) {
        s_mini[s_nmini++] = o;
    }
    return o;
}

void mc_face_set_visible(bool visible)
{
    if (s_obj) {
        if (visible) {
            lv_obj_remove_flag(s_obj, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_obj, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

void mc_face_set(mc_expr_t e)
{
    if (e < 0 || e >= MC_EXPR_COUNT) {
        e = MC_EXPR_NEUTRAL;
    }
    if (e == s_expr) {
        return;
    }
    s_expr = e;
    s_mouth_open = false;
    if (e == MC_EXPR_SPEAKING) {
        lv_timer_resume(s_mouth_timer);
    } else {
        lv_timer_pause(s_mouth_timer);
    }
    if (s_obj) {
        lv_obj_invalidate(s_obj);
    }
    for (int i = 0; i < s_nmini; i++) {
        lv_obj_invalidate(s_mini[i]);
    }
}

mc_expr_t mc_face_get(void)
{
    return s_expr;
}
