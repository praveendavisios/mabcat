/*
 * MabCat screen: the face, a status line, a Wi-Fi icon, captions, quiz buttons,
 * a microphone level bar and full-screen notices (setup steps, errors).
 * Every function takes the LVGL lock itself, so call them from any task.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "mc_face.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void (*on_tap)(void *ctx);                 /* face tapped */
    void (*on_option)(void *ctx, int index);   /* quiz option tapped */
    void (*on_math)(void *ctx);                /* "1+2" button tapped: start math practice */
    void (*on_learn)(void *ctx);               /* "Learn" button tapped: the next lesson on the lesson board */
    void *ctx;
} mc_ui_callbacks_t;

void mc_ui_init(const mc_ui_callbacks_t *cb);

void mc_ui_set_expression(mc_expr_t e);
void mc_ui_set_status(const char *text);
void mc_ui_set_wifi(bool connected, int rssi);
/* Small language tag next to the Wi-Fi icon ("en" -> "EN"); NULL or "" hides it. */
void mc_ui_set_language(const char *code);

/* Bottom caption. Text the built-in font cannot show (Malayalam, Hindi, ...) is replaced by
 * `fallback` (e.g. "Speaking Malayalam"). NULL or "" hides the caption. */
void mc_ui_set_caption(const char *text, const char *fallback);

void mc_ui_show_quiz(const char *question, const char *const *options, int count);
void mc_ui_hide_quiz(void);

/* Full-screen message. dismissable: a tap hides it. */
void mc_ui_show_notice(const char *title, const char *body, bool dismissable);
void mc_ui_hide_notice(void);

/* Microphone level bar, 0-100; negative hides it. */
void mc_ui_set_level(int level);

/* The "1+2" button (top left) that starts math practice on the board, and the "Learn" button under it
 * that starts the child's next lesson. */
void mc_ui_set_math_button(bool visible);

/* Convert UTF-8 to what the built-in (ASCII) font can draw: curly quotes and dashes become ASCII.
 * Returns false if the text contains letters of another script (it is then not fully shown). */
bool mc_ui_text_to_ascii(const char *in, char *out, size_t out_size);

#ifdef __cplusplus
}
#endif
