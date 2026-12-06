#include "mc_ui.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lvgl.h"
#include "lvgl_port.h" /* Waveshare: lvgl_port_lock / unlock */

#define C_TEXT    0xe6fdff
#define C_MUTED   0x8fa2ff
#define C_PANEL   0x0b0d2b
#define C_BRAND   0x3140c9
#define C_GOOD    0x34d399
#define C_BAD     0xfb923c

#define MAX_OPTIONS 4

static mc_ui_callbacks_t s_cb;
static lv_obj_t *s_face;
static lv_obj_t *s_status;
static lv_obj_t *s_wifi;
static lv_obj_t *s_lang;
static lv_obj_t *s_caption_box;
static lv_obj_t *s_caption;
static lv_obj_t *s_quiz;
static lv_obj_t *s_quiz_q;
static lv_obj_t *s_quiz_btn[MAX_OPTIONS];
static lv_obj_t *s_quiz_btn_lbl[MAX_OPTIONS];
static lv_obj_t *s_notice;
static lv_obj_t *s_notice_title;
static lv_obj_t *s_notice_body;
static bool s_notice_dismissable;
static lv_obj_t *s_level;
static lv_obj_t *s_math;
static lv_obj_t *s_learn;

#define LOCK()   lvgl_port_lock(-1)
#define UNLOCK() lvgl_port_unlock()

/* ------------------------------------------------------------------ text helper */

static uint32_t utf8_next(const unsigned char **p)
{
    const unsigned char *s = *p;
    uint32_t c = s[0];
    int n = 1;
    if (c >= 0xF0 && s[1] && s[2] && s[3]) {
        c = ((c & 0x07) << 18) | ((s[1] & 0x3F) << 12) | ((s[2] & 0x3F) << 6) | (s[3] & 0x3F);
        n = 4;
    } else if (c >= 0xE0 && s[1] && s[2]) {
        c = ((c & 0x0F) << 12) | ((s[1] & 0x3F) << 6) | (s[2] & 0x3F);
        n = 3;
    } else if (c >= 0xC0 && s[1]) {
        c = ((c & 0x1F) << 6) | (s[1] & 0x3F);
        n = 2;
    }
    *p = s + n;
    return c;
}

bool mc_ui_text_to_ascii(const char *in, char *out, size_t out_size)
{
    bool ok = true;
    size_t o = 0;
    const unsigned char *p = (const unsigned char *)(in ? in : "");
    while (*p && o + 4 < out_size) {
        uint32_t c = utf8_next(&p);
        const char *rep = NULL;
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
        } else if (c >= 0x2000 && c <= 0x206F) {
            rep = " "; /* other punctuation/spaces */
        } else if (c >= 0x1F000) {
            rep = ""; /* emoji */
        } else if (c >= 0xC0 && c <= 0x24F) {
            rep = "?"; /* accented Latin: font has no glyph */
        } else {
            ok = false; /* letters of another script (Indic, Arabic, CJK, ...) */
            rep = "";
        }
        size_t rl = strlen(rep);
        if (o + rl >= out_size) {
            break;
        }
        memcpy(out + o, rep, rl);
        o += rl;
    }
    out[o] = '\0';
    return ok;
}

/* ------------------------------------------------------------------ events */

static void face_clicked(lv_event_t *e)
{
    (void)e;
    if (s_cb.on_tap) {
        s_cb.on_tap(s_cb.ctx);
    }
}

static void option_clicked(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (s_cb.on_option) {
        s_cb.on_option(s_cb.ctx, idx);
    }
}

static void math_clicked(lv_event_t *e)
{
    (void)e;
    if (s_cb.on_math) {
        s_cb.on_math(s_cb.ctx);
    }
}

static void learn_clicked(lv_event_t *e)
{
    (void)e;
    if (s_cb.on_learn) {
        s_cb.on_learn(s_cb.ctx);
    }
}

static void notice_clicked(lv_event_t *e)
{
    (void)e;
    if (s_notice_dismissable) {
        lv_obj_add_flag(s_notice, LV_OBJ_FLAG_HIDDEN);
    }
}

/* ------------------------------------------------------------------ build */

static lv_obj_t *panel(lv_obj_t *parent, lv_opa_t opa)
{
    lv_obj_t *p = lv_obj_create(parent);
    lv_obj_remove_style_all(p);
    lv_obj_set_style_bg_color(p, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(p, opa, 0);
    lv_obj_set_style_radius(p, 24, 0);
    lv_obj_remove_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    return p;
}

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_label_set_text(l, "");
    return l;
}

void mc_ui_init(const mc_ui_callbacks_t *cb)
{
    if (cb) {
        s_cb = *cb;
    }
    LOCK();
    lv_obj_t *scr = lv_screen_active();
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(scr, lv_color_hex(C_PANEL), 0);

    s_face = mc_face_create(scr);
    lv_obj_add_event_cb(s_face, face_clicked, LV_EVENT_CLICKED, NULL);

    s_status = label(scr, &lv_font_montserrat_20, C_MUTED);
    lv_obj_align(s_status, LV_ALIGN_TOP_MID, 0, 14);
    lv_label_set_text(s_status, "Starting...");

    s_wifi = label(scr, &lv_font_montserrat_24, C_BAD);
    lv_obj_align(s_wifi, LV_ALIGN_TOP_RIGHT, -40, 14);
    lv_label_set_text(s_wifi, LV_SYMBOL_WIFI);

    /* the language Mab Cat is speaking (changes when the child switches by voice) */
    s_lang = label(scr, &lv_font_montserrat_20, C_MUTED);
    lv_obj_align(s_lang, LV_ALIGN_TOP_RIGHT, -84, 16);
    lv_label_set_text(s_lang, "");

    /* caption: bottom strip */
    s_caption_box = panel(scr, LV_OPA_80);
    lv_obj_set_size(s_caption_box, 740, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_all(s_caption_box, 12, 0);
    lv_obj_align(s_caption_box, LV_ALIGN_BOTTOM_MID, 0, -10);
    lv_obj_remove_flag(s_caption_box, LV_OBJ_FLAG_CLICKABLE);
    s_caption = label(s_caption_box, &lv_font_montserrat_24, C_TEXT);
    lv_obj_set_width(s_caption, lv_pct(100));
    lv_label_set_long_mode(s_caption, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(s_caption, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_max_height(s_caption_box, 120, 0);
    lv_obj_add_flag(s_caption_box, LV_OBJ_FLAG_HIDDEN);

    /* quiz: question + up to 4 buttons */
    s_quiz = panel(scr, LV_OPA_90);
    lv_obj_set_size(s_quiz, 760, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_all(s_quiz, 14, 0);
    lv_obj_set_style_pad_row(s_quiz, 12, 0);
    lv_obj_set_style_pad_column(s_quiz, 12, 0);
    lv_obj_set_flex_flow(s_quiz, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(s_quiz, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_align(s_quiz, LV_ALIGN_BOTTOM_MID, 0, -10);
    s_quiz_q = label(s_quiz, &lv_font_montserrat_24, C_TEXT);
    lv_obj_set_width(s_quiz_q, lv_pct(100));
    lv_label_set_long_mode(s_quiz_q, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(s_quiz_q, LV_TEXT_ALIGN_CENTER, 0);
    for (int i = 0; i < MAX_OPTIONS; i++) {
        s_quiz_btn[i] = lv_button_create(s_quiz);
        lv_obj_set_size(s_quiz_btn[i], 350, 64);
        lv_obj_set_style_bg_color(s_quiz_btn[i], lv_color_hex(C_BRAND), 0);
        lv_obj_set_style_radius(s_quiz_btn[i], 18, 0);
        lv_obj_add_event_cb(s_quiz_btn[i], option_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        s_quiz_btn_lbl[i] = label(s_quiz_btn[i], &lv_font_montserrat_24, C_TEXT);
        lv_obj_set_width(s_quiz_btn_lbl[i], lv_pct(100));
        lv_label_set_long_mode(s_quiz_btn_lbl[i], LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(s_quiz_btn_lbl[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(s_quiz_btn_lbl[i]);
    }
    lv_obj_add_flag(s_quiz, LV_OBJ_FLAG_HIDDEN);

    /* microphone level */
    s_level = lv_bar_create(scr);
    lv_obj_set_size(s_level, 240, 10);
    lv_obj_align(s_level, LV_ALIGN_TOP_MID, 0, 46);
    lv_bar_set_range(s_level, 0, 100);
    lv_obj_set_style_bg_color(s_level, lv_color_hex(C_PANEL), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_level, lv_color_hex(C_GOOD), LV_PART_INDICATOR);
    lv_obj_add_flag(s_level, LV_OBJ_FLAG_HIDDEN);

    /* "1+2": start math practice on the board */
    s_math = lv_button_create(scr);
    lv_obj_set_size(s_math, 120, 60);
    lv_obj_align(s_math, LV_ALIGN_TOP_LEFT, 22, 12);
    lv_obj_set_style_bg_color(s_math, lv_color_hex(C_BRAND), 0);
    lv_obj_set_style_radius(s_math, 18, 0);
    lv_obj_add_event_cb(s_math, math_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *ml = label(s_math, &lv_font_montserrat_24, C_TEXT);
    lv_label_set_text(ml, "1+2=?");
    lv_obj_center(ml);
    lv_obj_add_flag(s_math, LV_OBJ_FLAG_HIDDEN);

    /* "Learn": the next lesson from the child's curriculum, on the lesson board */
    s_learn = lv_button_create(scr);
    lv_obj_set_size(s_learn, 120, 60);
    lv_obj_align(s_learn, LV_ALIGN_TOP_LEFT, 22, 84);
    lv_obj_set_style_bg_color(s_learn, lv_color_hex(0x0f8a5c), 0);
    lv_obj_set_style_radius(s_learn, 18, 0);
    lv_obj_add_event_cb(s_learn, learn_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *ll = label(s_learn, &lv_font_montserrat_24, C_TEXT);
    lv_label_set_text(ll, "Learn");
    lv_obj_center(ll);
    lv_obj_add_flag(s_learn, LV_OBJ_FLAG_HIDDEN);

    /* full-screen notice (created last: it stays above everything, the board included) */
    s_notice = panel(scr, LV_OPA_90);
    lv_obj_set_size(s_notice, 760, 440);
    lv_obj_center(s_notice);
    lv_obj_set_style_pad_all(s_notice, 28, 0);
    lv_obj_set_style_pad_row(s_notice, 16, 0);
    lv_obj_set_flex_flow(s_notice, LV_FLEX_FLOW_COLUMN);
    lv_obj_add_flag(s_notice, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_notice, notice_clicked, LV_EVENT_CLICKED, NULL);
    s_notice_title = label(s_notice, &lv_font_montserrat_32, C_TEXT);
    s_notice_body = label(s_notice, &lv_font_montserrat_20, C_TEXT);
    lv_obj_set_width(s_notice_body, lv_pct(100));
    lv_label_set_long_mode(s_notice_body, LV_LABEL_LONG_WRAP);
    lv_obj_add_flag(s_notice, LV_OBJ_FLAG_HIDDEN);
    UNLOCK();
}

/* ------------------------------------------------------------------ setters */

void mc_ui_set_expression(mc_expr_t e)
{
    LOCK();
    mc_face_set(e);
    UNLOCK();
}

void mc_ui_set_status(const char *text)
{
    char buf[96];
    mc_ui_text_to_ascii(text, buf, sizeof(buf));
    LOCK();
    lv_label_set_text(s_status, buf);
    UNLOCK();
}

void mc_ui_set_language(const char *code)
{
    char buf[8] = "";
    for (int i = 0; code && code[i] && code[i] != '-' && i < 5; i++) { /* "ml-en" -> "ML" */
        buf[i] = (char)(code[i] >= 'a' && code[i] <= 'z' ? code[i] - 32 : code[i]);
        buf[i + 1] = 0;
    }
    LOCK();
    lv_label_set_text(s_lang, buf);
    UNLOCK();
}

void mc_ui_set_wifi(bool connected, int rssi)
{
    uint32_t color = !connected ? C_BAD : rssi > -67 ? C_GOOD : rssi > -80 ? 0xfbbf24 : C_BAD;
    LOCK();
    lv_obj_set_style_text_color(s_wifi, lv_color_hex(color), 0);
    UNLOCK();
}

void mc_ui_set_caption(const char *text, const char *fallback)
{
    static char buf[600];
    bool show = text && text[0];
    if (show && !mc_ui_text_to_ascii(text, buf, sizeof(buf))) {
        /* keep what is readable only when most of it is ASCII (e.g. English with one Malayalam word) */
        size_t readable = strlen(buf);
        if (readable < strlen(text) / 2) {
            snprintf(buf, sizeof(buf), "%s", fallback && fallback[0] ? fallback : "...");
        }
    }
    LOCK();
    if (show) {
        lv_label_set_text(s_caption, buf);
        lv_obj_remove_flag(s_caption_box, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_caption_box, LV_OBJ_FLAG_HIDDEN);
    }
    UNLOCK();
}

void mc_ui_show_quiz(const char *question, const char *const *options, int count)
{
    char buf[400];
    LOCK();
    if (!mc_ui_text_to_ascii(question, buf, sizeof(buf)) && strlen(buf) < strlen(question ? question : "") / 2) {
        snprintf(buf, sizeof(buf), "Listen to the question and tap or say your answer");
    }
    lv_label_set_text(s_quiz_q, buf);
    for (int i = 0; i < MAX_OPTIONS; i++) {
        if (i < count && options && options[i]) {
            char ob[96];
            if (!mc_ui_text_to_ascii(options[i], ob, sizeof(ob)) && strlen(ob) < strlen(options[i]) / 2) {
                snprintf(ob, sizeof(ob), "Option %d", i + 1);
            }
            lv_label_set_text(s_quiz_btn_lbl[i], ob);
            lv_obj_remove_flag(s_quiz_btn[i], LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_quiz_btn[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
    lv_obj_add_flag(s_caption_box, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_quiz, LV_OBJ_FLAG_HIDDEN);
    UNLOCK();
}

void mc_ui_hide_quiz(void)
{
    LOCK();
    lv_obj_add_flag(s_quiz, LV_OBJ_FLAG_HIDDEN);
    UNLOCK();
}

void mc_ui_show_notice(const char *title, const char *body, bool dismissable)
{
    LOCK();
    s_notice_dismissable = dismissable;
    lv_label_set_text(s_notice_title, title ? title : "");
    lv_label_set_text(s_notice_body, body ? body : "");
    lv_obj_remove_flag(s_notice, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_notice);
    UNLOCK();
}

void mc_ui_hide_notice(void)
{
    LOCK();
    lv_obj_add_flag(s_notice, LV_OBJ_FLAG_HIDDEN);
    UNLOCK();
}

void mc_ui_set_math_button(bool visible)
{
    LOCK();
    if (visible) {
        lv_obj_remove_flag(s_math, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_learn, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_math, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_learn, LV_OBJ_FLAG_HIDDEN);
    }
    UNLOCK();
}

void mc_ui_set_level(int level)
{
    LOCK();
    if (level < 0) {
        lv_obj_add_flag(s_level, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_bar_set_value(s_level, level > 100 ? 100 : level, LV_ANIM_OFF);
        lv_obj_remove_flag(s_level, LV_OBJ_FLAG_HIDDEN);
    }
    UNLOCK();
}
