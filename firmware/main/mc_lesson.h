/*
 * Mab Cat's lesson board: a lesson from the child's curriculum, one step at a time, on a whiteboard.
 * The face moves to a small face in the top bar. Each step shows a picture that Mab Cat draws shape by
 * shape (sun, plant, leaf, water, ...), a title and a few lines written in word by word, with the key
 * words marked by a highlighter. The lesson's questions come on the board as buttons, and the lesson
 * ends with stars and confetti.
 *
 * Messages (aivideo docs/mabcat/WEBSOCKET_PROTOCOL.md, section 8):
 *   in : teach_show -> mc_lesson_show, teach_close -> mc_lesson_close,
 *        quiz_question (while a lesson is open) -> mc_lesson_quiz, quiz_help -> mc_lesson_quiz_help,
 *        answer_evaluation -> mc_lesson_mark
 *   out: teach_next / teach_back / teach_repeat / teach_close with the step on screen (the app sends them)
 *        teach_tap {part} when a part of the picture is tapped, teach_drawing {strokes} for "draw it"
 *   in : teach_mark -> mc_lesson_teach_mark (a tick or cross for "find it" or a drawing)
 *
 * Pictures are scenes of up to three drawings that keep moving once drawn (bob, sway, pulse). A short tap
 * on a part names it; a press that moves draws with the finger (cleared on the next step).
 *
 * The built-in fonts are Latin only: text in other scripts is replaced by a short note ("Listen to
 * Mab Cat"), and the picture still shows what the step is about.
 * Every function takes the LVGL lock itself (call from any task) except mc_lesson_init.
 * Callbacks run in the LVGL task: keep them short (post an event to the app task).
 */
#pragma once

#include <stdbool.h>
#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MC_LESSON_NEXT = 0,
    MC_LESSON_BACK,
    MC_LESSON_REPEAT,
    MC_LESSON_CLOSE,
} mc_lesson_action_t;

typedef struct {
    void (*on_action)(void *ctx, mc_lesson_action_t action); /* Next / Back / Again / X tapped */
    void (*on_option)(void *ctx, int index);                 /* a quiz answer tapped */
    void (*on_face_tap)(void *ctx);                          /* the small face tapped: talk to Mab Cat */
    void (*on_tap)(void *ctx, const char *part);             /* a part of the picture tapped (copy the name) */
    void (*on_drawing)(void *ctx);                           /* "draw it": Done tapped (get mc_lesson_drawing) */
    void *ctx;
} mc_lesson_callbacks_t;

/* Build the (hidden) lesson board on the active screen. Call once, after mc_ui_init and mc_board_init. */
void mc_lesson_init(const mc_lesson_callbacks_t *cb);

/* The board was built (false if there was no memory: lessons are then spoken only). */
bool mc_lesson_ready(void);

/* teach_show: open the board (if closed) and show this step: picture, title, lines (or the done screen). */
void mc_lesson_show(const cJSON *msg);

/* A lesson question with up to 4 answers to tap (count 0: answer by voice). */
/* picture: the question's moving picture (NULL or no shapes: a big question mark). */
void mc_lesson_quiz(const char *question, const char *const *options, int count, const cJSON *picture);

/* Help under the question (quiz_help): a hint, the lesson's own step with its picture, or the answer
 * worked out together. The question and its answers stay. */
void mc_lesson_quiz_help(const cJSON *m);

/* answer_evaluation: a tick or a cross on the board. */
void mc_lesson_mark(bool correct);

/* teach_mark: a tick or a cross for a "find it" tap or a drawing; the step may now go on by itself. */
void mc_lesson_teach_mark(const cJSON *msg);

/* The child's drawing on the step on screen: [{"pts": [x0, y0, ...] in the 100 x 100 box, "color"}].
 * The caller deletes it. */
cJSON *mc_lesson_drawing(void);

/* The step on screen is a "draw it" step. */
bool mc_lesson_draw_step(void);

/* teach_close, the session ended or the connection dropped: back to the face. */
void mc_lesson_close(void);

bool mc_lesson_active(void);

/* The step on screen (1-based; 0 when closed). */
int mc_lesson_step(void);

/* The step asks to go on by itself once Mab Cat has said it (teach_show auto_next). */
bool mc_lesson_auto_next(void);

/* The done screen (stars) is showing. */
bool mc_lesson_done_screen(void);

/* Reading time for the step on screen, when there is no voice (ms). */
int mc_lesson_read_ms(void);

/* Microphone level in the top bar, 0-100 (peak); -1 hides it (not listening). */
void mc_lesson_set_level(int level);

#ifdef __cplusplus
}
#endif
