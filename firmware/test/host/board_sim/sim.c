/*
 * Host simulator for Mab Cat's board: the real mc_board.c and mc_face.c on LVGL 9.2, an 800 x 480
 * RGB565 screen in memory, a scripted touch panel and a clock we move by hand.
 * Driven line by line on stdin (run_board_sim.py does that with the real server code):
 *
 *   show FILE | result FILE | hint FILE | close FILE|-    feed a server message (JSON file)
 *   rough FILE     board_rough: Mab Cat's rough sheet over the board
 *   stroke FILE    a finger stroke list [[[x, y], ...], ...] in board units, drawn at finger speed
 *   tap X Y        tap the screen (screen pixels)
 *   run MS         let MS milliseconds pass
 *   answer FILE    write the board_answer JSON (or "null")
 *   shot FILE      save the screen as a binary PPM
 *   check          redraw everything and compare with the screen (finds missed partial redraws)
 *   expr NAME      change Mab Cat's expression
 *   level N        microphone level 0-100 in the top bar (-1 hides it)
 *   lesson FILE    teach_show: a lesson step on the lesson board (main/mc_lesson.c)
 *   lquiz FILE     quiz_question while the lesson board is open
 *   lqhelp FILE    quiz_help: a hint, the lesson step again, or the answer together
 *   lmark 1|0      answer_evaluation: tick or cross
 *   lclose         teach_close
 *   lstate         the lesson board's state
 *   lstroke FILE   a finger stroke list [[[x, y], ...], ...] in screen pixels (drawing on the lesson picture)
 *   ltmark FILE    teach_mark: a "find it" tap or a drawing marked
 *   ldrawing FILE  write the child's lesson drawing (mc_lesson_drawing) as JSON
 *
 * Every command answers one line "OK ..." (or "ERR ..."); callbacks print "EVENT ..." lines first.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "lvgl.h"
#include "mc_board.h"
#include "mc_face.h"
#include "mc_lesson.h"

#define W 800
#define H 480

static uint32_t s_now;
static uint16_t *s_fb;
static bool s_pressed;
static int32_t s_px, s_py;

static uint32_t tick_cb(void)
{
    return s_now;
}

static void flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    (void)a;
    (void)px;
    lv_display_flush_ready(d); /* direct mode: LVGL drew straight into s_fb */
}

static void read_cb(lv_indev_t *in, lv_indev_data_t *data)
{
    (void)in;
    data->point.x = s_px;
    data->point.y = s_py;
    data->state = s_pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static void run(uint32_t ms)
{
    for (uint32_t t = 0; t < ms; t += 2) {
        s_now += 2;
        lv_timer_handler();
    }
}

static void on_submit(void *ctx)
{
    (void)ctx;
    printf("EVENT submit\n");
}

static void on_confirm(void *ctx, bool yes)
{
    (void)ctx;
    printf("EVENT confirm %d\n", yes);
}

static void on_close(void *ctx)
{
    (void)ctx;
    printf("EVENT close\n");
}

static void on_face(void *ctx)
{
    (void)ctx;
    printf("EVENT face_tap\n");
}

static void on_lesson_action(void *ctx, mc_lesson_action_t a)
{
    (void)ctx;
    static const char *names[] = {"next", "back", "repeat", "close"};
    printf("EVENT lesson_%s\n", names[a]);
}

static void on_lesson_tap(void *ctx, const char *part)
{
    (void)ctx;
    printf("EVENT lesson_tap %s\n", part);
}

static void on_lesson_drawing(void *ctx)
{
    (void)ctx;
    printf("EVENT lesson_drawing\n");
}

static void on_lesson_option(void *ctx, int i)
{
    (void)ctx;
    printf("EVENT lesson_option %d\n", i);
}

static cJSON *load(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = malloc((size_t)n + 1);
    size_t got = fread(buf, 1, (size_t)n, f);
    buf[got] = '\0';
    fclose(f);
    cJSON *j = cJSON_Parse(buf);
    free(buf);
    return j;
}

static int shot(const char *path, const uint16_t *fb)
{
    FILE *f = fopen(path, "wb");
    if (!f) {
        return -1;
    }
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    for (int i = 0; i < W * H; i++) {
        uint16_t c = fb[i];
        unsigned char rgb[3] = {(unsigned char)(((c >> 11) & 0x1F) * 255 / 31),
                                (unsigned char)(((c >> 5) & 0x3F) * 255 / 63), (unsigned char)((c & 0x1F) * 255 / 31)};
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
    return 0;
}

/* A child's finger: about 2 px per ms, one touch reading every 10 ms like the robot. */
static void stroke(const cJSON *strokes, int32_t y_off)
{
    const cJSON *s;
    cJSON_ArrayForEach(s, strokes)
    {
        const cJSON *p;
        bool first = true;
        cJSON_ArrayForEach(p, s)
        {
            int32_t x = (int32_t)cJSON_GetArrayItem(p, 0)->valuedouble;
            int32_t y = (int32_t)cJSON_GetArrayItem(p, 1)->valuedouble + y_off;
            if (first) {
                s_px = x;
                s_py = y;
                s_pressed = true;
                run(20);
                first = false;
                continue;
            }
            int32_t dx = x - s_px, dy = y - s_py;
            int steps = (int)(sqrt((double)(dx * dx + dy * dy)) / 20) + 1; /* 20 px per 10 ms reading */
            int32_t x0 = s_px, y0 = s_py;
            for (int k = 1; k <= steps; k++) {
                s_px = x0 + dx * k / steps;
                s_py = y0 + dy * k / steps;
                run(10);
            }
        }
        s_pressed = false;
        run(150); /* lift the finger between strokes */
    }
}

int main(void)
{
    lv_init();
    lv_tick_set_cb(tick_cb);
    s_fb = calloc(W * H, sizeof(uint16_t));
    lv_display_t *disp = lv_display_create(W, H);
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(disp, s_fb, NULL, W * H * 2, LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(disp, flush_cb);
    lv_indev_t *in = lv_indev_create();
    lv_indev_set_type(in, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(in, read_cb);

    /* the robot's screen: face first, mc_ui's notice last (the board goes just below it) */
    lv_obj_t *scr = lv_screen_active();
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0b0d2b), 0);
    mc_face_create(scr);
    lv_obj_t *notice = lv_obj_create(scr);
    lv_obj_add_flag(notice, LV_OBJ_FLAG_HIDDEN);
    const mc_board_callbacks_t cb = {
        .on_submit = on_submit, .on_confirm = on_confirm, .on_close = on_close, .on_face_tap = on_face};
    mc_board_init(&cb);
    const mc_lesson_callbacks_t lcb = {.on_action = on_lesson_action, .on_option = on_lesson_option, .on_face_tap = on_face,
                                       .on_tap = on_lesson_tap, .on_drawing = on_lesson_drawing};
    mc_lesson_init(&lcb);
    run(100);
    printf("OK ready\n");
    fflush(stdout);

    char line[1024], arg[900];
    while (fgets(line, sizeof(line), stdin)) {
        line[strcspn(line, "\r\n")] = '\0';
        char cmd[32] = "";
        arg[0] = '\0';
        sscanf(line, "%31s %899[^\n]", cmd, arg);
        cJSON *j = NULL;
        if (!strcmp(cmd, "show") || !strcmp(cmd, "result") || !strcmp(cmd, "hint") || !strcmp(cmd, "rough") ||
            (!strcmp(cmd, "close") && strcmp(arg, "-")) || !strcmp(cmd, "stroke") || !strcmp(cmd, "lesson") ||
            !strcmp(cmd, "lquiz") || !strcmp(cmd, "lqhelp") || !strcmp(cmd, "lstroke") || !strcmp(cmd, "ltmark")) {
            j = load(arg);
            if (!j) {
                printf("ERR cannot read %s\n", arg);
                fflush(stdout);
                continue;
            }
        }
        if (!strcmp(cmd, "show")) {
            mc_board_show(j);
            printf("OK active=%d\n", mc_board_active());
        } else if (!strcmp(cmd, "result")) {
            printf("OK next=%d\n", mc_board_result(j));
        } else if (!strcmp(cmd, "hint")) {
            mc_board_hint(j);
            printf("OK\n");
        } else if (!strcmp(cmd, "rough")) {
            mc_board_rough(j);
            printf("OK\n");
        } else if (!strcmp(cmd, "close")) {
            mc_board_close(j);
            printf("OK\n");
        } else if (!strcmp(cmd, "stroke")) {
            stroke(j, 100);
            printf("OK\n");
        } else if (!strcmp(cmd, "tap")) {
            int x = 0, y = 0;
            sscanf(arg, "%d %d", &x, &y);
            s_px = x;
            s_py = y;
            s_pressed = true;
            run(60);
            s_pressed = false;
            run(60);
            printf("OK\n");
        } else if (!strcmp(cmd, "run")) {
            run((uint32_t)atoi(arg));
            printf("OK\n");
        } else if (!strcmp(cmd, "answer")) {
            char *a = mc_board_answer_json();
            FILE *f = fopen(arg, "wb");
            fputs(a ? a : "null", f);
            fclose(f);
            printf("OK bytes=%zu\n", a ? strlen(a) : 0);
            free(a);
        } else if (!strcmp(cmd, "shot")) {
            printf(shot(arg, s_fb) ? "ERR\n" : "OK\n");
        } else if (!strcmp(cmd, "check")) {
            /* what partial redraws left on screen must equal a full redraw */
            lv_refr_now(NULL); /* first what is waiting to be drawn (a frame asked for since the last refresh) */
            uint16_t *before = malloc(W * H * 2);
            memcpy(before, s_fb, W * H * 2);
            lv_obj_invalidate(lv_screen_active());
            lv_refr_now(NULL);
            int diff = 0, x1 = W, y1 = H, x2 = -1, y2 = -1;
            for (int i = 0; i < W * H; i++) {
                if (before[i] != s_fb[i]) {
                    diff++;
                    x1 = LV_MIN(x1, i % W);
                    x2 = LV_MAX(x2, i % W);
                    y1 = LV_MIN(y1, i / W);
                    y2 = LV_MAX(y2, i / W);
                }
            }
            free(before);
            if (diff) {
                printf("OK diff=%d at=%d,%d-%d,%d\n", diff, x1, y1, x2, y2);
            } else {
                printf("OK diff=0\n");
            }
        } else if (!strcmp(cmd, "level")) {
            mc_board_set_level(atoi(arg));
            run(40);
            printf("OK\n");
        } else if (!strcmp(cmd, "expr")) {
            mc_face_set(mc_face_expr_from_name(arg));
            run(40);
            printf("OK\n");
        } else if (!strcmp(cmd, "lesson")) {
            mc_lesson_show(j);
            printf("OK active=%d step=%d auto=%d done=%d read_ms=%d\n", mc_lesson_active(), mc_lesson_step(),
                   mc_lesson_auto_next(), mc_lesson_done_screen(), mc_lesson_read_ms());
        } else if (!strcmp(cmd, "lquiz")) {
            const cJSON *opts = cJSON_GetObjectItemCaseSensitive(j, "options");
            const char *list[4] = {0};
            int n = 0;
            const cJSON *it;
            cJSON_ArrayForEach(it, opts)
            {
                if (n < 4 && cJSON_IsString(it)) {
                    list[n++] = it->valuestring;
                }
            }
            const cJSON *q = cJSON_GetObjectItemCaseSensitive(j, "text");
            mc_lesson_quiz(cJSON_IsString(q) ? q->valuestring : "", list, n, cJSON_GetObjectItemCaseSensitive(j, "picture"));
            printf("OK options=%d auto=%d\n", n, mc_lesson_auto_next());
        } else if (!strcmp(cmd, "lqhelp")) {
            mc_lesson_quiz_help(j);
            printf("OK\n");
        } else if (!strcmp(cmd, "lmark")) {
            mc_lesson_mark(atoi(arg) != 0);
            printf("OK\n");
        } else if (!strcmp(cmd, "lstroke")) {
            stroke(j, 0);
            printf("OK\n");
        } else if (!strcmp(cmd, "ltmark")) {
            mc_lesson_teach_mark(j);
            printf("OK auto=%d\n", mc_lesson_auto_next());
        } else if (!strcmp(cmd, "ldrawing")) {
            cJSON *d = mc_lesson_drawing();
            char *txt = cJSON_PrintUnformatted(d);
            FILE *f = fopen(arg, "wb");
            fputs(txt ? txt : "[]", f);
            fclose(f);
            printf("OK strokes=%d bytes=%zu draw=%d\n", cJSON_GetArraySize(d), txt ? strlen(txt) : 0,
                   mc_lesson_draw_step());
            free(txt);
            cJSON_Delete(d);
        } else if (!strcmp(cmd, "lclose")) {
            mc_lesson_close();
            run(40);
            printf("OK active=%d\n", mc_lesson_active());
        } else if (!strcmp(cmd, "lstate")) {
            printf("OK active=%d step=%d auto=%d done=%d\n", mc_lesson_active(), mc_lesson_step(), mc_lesson_auto_next(),
                   mc_lesson_done_screen());
        } else if (!strcmp(cmd, "state")) {
            char id[32];
            mc_board_id(id, sizeof(id));
            printf("OK active=%d id=%s\n", mc_board_active(), id);
        } else {
            printf("ERR unknown command %s\n", cmd);
        }
        cJSON_Delete(j);
        fflush(stdout);
    }
    return 0;
}
