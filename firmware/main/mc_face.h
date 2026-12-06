/*
 * Mab Cat face on the 800x480 LCD, drawn with LVGL primitives.
 * A port of the web console's robot.js (aivideo: mabixai/web-console/robot.js) so the robot
 * and the dashboard simulator look the same. Same colours, same 9 expressions.
 */
#pragma once

#include <stdbool.h>
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MC_EXPR_NEUTRAL = 0,
    MC_EXPR_HAPPY,
    MC_EXPR_EXCITED,
    MC_EXPR_THINKING,
    MC_EXPR_LISTENING,
    MC_EXPR_SPEAKING,
    MC_EXPR_SLEEPING,
    MC_EXPR_CONCERNED,
    MC_EXPR_SURPRISED,
    MC_EXPR_COUNT
} mc_expr_t;

/* Protocol name ("happy", ...) to enum; unknown names give MC_EXPR_NEUTRAL. */
mc_expr_t mc_face_expr_from_name(const char *name);
const char *mc_face_expr_name(mc_expr_t e);

/* Create the face object (full size of parent). Call with the LVGL lock held. */
lv_obj_t *mc_face_create(lv_obj_t *parent);

/* A small copy of the face (same expression, same moving mouth), `width` px wide with the 5:3 shape
 * of the screen. Used in the top bar of the board. LVGL lock held. */
lv_obj_t *mc_face_create_mini(lv_obj_t *parent, int32_t width);

/* Hide the full-screen face while the board covers it (nothing is drawn for a hidden face). LVGL lock held. */
void mc_face_set_visible(bool visible);

/* Change expression (LVGL lock held). SPEAKING animates the mouth. */
void mc_face_set(mc_expr_t e);
mc_expr_t mc_face_get(void);

#ifdef __cplusplus
}
#endif
