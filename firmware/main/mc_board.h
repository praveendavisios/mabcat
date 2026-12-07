/*
 * Mab Cat's board. For math practice the face changes into a whiteboard with a small face in the
 * top bar. Mab Cat writes the problem ("4 + 3 =") stroke by stroke, and the child writes the answer
 * with a finger in the answer box. The server reads the handwriting and decides what is right.
 *
 * Messages (aivideo docs/mabcat/WEBSOCKET_PROTOCOL.md, section 7):
 *   in : board_show, board_result, board_hint, board_rough, board_close
 *        -> mc_board_show/result/hint/rough/close
 *   out: board_answer (mc_board_answer_json), board_confirm, board_next, board_close (the app sends them)
 *
 * Board units are screen pixels: the board is 800 x 380, below a 100 px top bar.
 * Every function takes the LVGL lock itself (call from any task) except mc_board_init.
 * Callbacks run in the LVGL task: keep them short (post an event to the app task).
 */
#pragma once

#include <stdbool.h>
#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void (*on_submit)(void *ctx);            /* the child finished writing (Done, or a pause) */
    void (*on_confirm)(void *ctx, bool yes); /* "Did you write 7?" answered */
    void (*on_close)(void *ctx);             /* the child pressed X */
    void (*on_face_tap)(void *ctx);          /* the small face tapped: talk to Mab Cat */
    void *ctx;
} mc_board_callbacks_t;

/* Build the (hidden) board on the active screen. Call once, after mc_ui_init. */
void mc_board_init(const mc_board_callbacks_t *cb);

/* board_show: open the board (if closed) with a new problem and start writing it. */
void mc_board_show(const cJSON *msg);

/* board_result: tick/cross, extra steps (answer in green, model digit), clear, confirm question.
 * Returns true when the message says to go on (`next`): the app sends board_next after Mab Cat
 * has finished speaking. */
bool mc_board_result(const cJSON *msg);

/* board_hint: counting dots under the problem. */
void mc_board_hint(const cJSON *msg);

/* board_rough: Mab Cat's rough sheet over the left of the board, a smaller sum from the curriculum
 * worked out line by line, then "Your turn: 7 + 5 = ?" and a My turn button (it hides the sheet).
 * With "walk": the child's own sum worked out together, one small step at a time: the paper is updated
 * after each step (lines before "new_from" stay as they are), with no My turn button. */
void mc_board_rough(const cJSON *m);

/* board_close: show the stars for a moment (when there is a summary), then the face again. */
void mc_board_close(const cJSON *msg);

/* Close at once, e.g. when the connection drops. */
void mc_board_reset(void);

/* The board was built (false if there was no memory for it: math then works by voice only). */
bool mc_board_ready(void);

bool mc_board_active(void);

/* The open problem's board_id ("" when closed). Copies into buf. */
void mc_board_id(char *buf, size_t size);

/* The board_answer message for the child's ink, as a JSON string (free() it), or NULL when
 * there is nothing to send. */
char *mc_board_answer_json(void);

/* Microphone level in the top bar, 0-100 (peak); -1 hides it (not listening). */
void mc_board_set_level(int level);

/* A short line at the bottom of the board (NULL hides it). */
void mc_board_note(const char *text);

/* The answer could not be sent or no result came: let the child write again, with a note. */
void mc_board_retry(const char *note);

#ifdef __cplusplus
}
#endif
