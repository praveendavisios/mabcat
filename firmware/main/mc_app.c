#include "mc_app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "mc_audio.h"
#include "mc_board.h"
#include "mc_config.h"
#include "mc_console.h"
#include "mc_lesson.h"
#include "mc_proto.h"
#include "mc_ui.h"
#include "mc_wifi.h"
#include "mc_ws.h"

static const char *TAG = "mc_app";

#define MIC_STREAM_ID        1
#define LISTEN_NO_SPEECH_MS  8000    /* stop listening if nobody speaks (autolisten question/off) */
#define LISTEN_IDLE_MS       120000  /* hands-free: rest after 2 minutes with nobody talking */
#define LISTEN_MAX_MS        20000   /* longest utterance we stream */
#define CLOSE_AUTH_FAILED    4401    /* server close code for a rejected token */
#define BOARD_REPLY_MS       15000   /* no board_result this long after an answer: let the child retry */
#define BOARD_NEXT_WAIT_MS   12000   /* go on even if Mab Cat's voice never comes */
#define BOARD_CLOSE_WAIT_MS  3000    /* X pressed and the server did not answer: close anyway */
#define TEACH_AFTER_VOICE_MS 1200    /* lesson board: next step this long after Mab Cat has said one */
#define TEACH_DONE_MS        3500    /* ...the done screen stays a little longer (teaching every lesson) */
#define TEACH_VOICE_WAIT_MS  45000   /* go on even if Mab Cat's voice never comes (a slow voice server) */
#define TEACH_ASK_MS         8000    /* ...after a step that asks the child something: time to answer */
#define TEACH_AFTER_TALK_MS  3000    /* ...after Mab Cat has answered the child */
#define TEACH_REPLY_MS       30000   /* the child spoke: wait this long at most for Mab Cat's answer */
#define STANDBY_LISTEN_MS    7000    /* standby: a voice opened the microphone; give up if no words come */

/* ------------------------------------------------------------------ state */

typedef enum {
    ST_SETUP,       /* settings missing: run the USB console commands */
    ST_WIFI,        /* joining Wi-Fi */
    ST_SERVER,      /* connecting to the MabixAI server */
    ST_AUTH,        /* sent auth, waiting for "connected" */
    ST_NO_STUDENT,  /* no student linked to this robot */
    ST_READY,       /* session running, waiting for the child */
    ST_LISTENING,   /* streaming the microphone */
    ST_THINKING,    /* waiting for the teacher's reply */
    ST_SPEAKING,    /* playing the teacher's voice */
    ST_ENDED,       /* session ended: tap to start again */
    ST_LIMIT,       /* daily learning time used up */
    ST_BLOCKED,     /* token rejected or consent missing: needs a grown-up */
} app_state_t;

static const char *const STATE_NAMES[] = {
    "setup", "wifi", "server", "auth", "no-student", "ready", "listening", "thinking", "speaking", "ended", "limit",
    "blocked",
};

typedef enum {
    EV_WIFI_UP,
    EV_WIFI_DOWN,
    EV_WS_OPEN,
    EV_WS_CLOSED,
    EV_WS_MSG,
    EV_TAP,
    EV_OPTION,
    EV_PLAY_STARTED,
    EV_PLAY_FINISHED,
    EV_BOARD_SUBMIT,   /* the child finished writing */
    EV_BOARD_CONFIRM,  /* arg: 1 yes, 0 no */
    EV_BOARD_CLOSE,    /* X on the board */
    EV_BARGE_IN,       /* the child talked over Mab Cat (voice barge-in) */
    EV_LESSON,         /* a button on the lesson board; arg: mc_lesson_action_t */
    EV_VOICE,          /* standby: someone started talking */
    EV_LESSON_TAP,     /* a part of the lesson picture tapped; ptr: its name (char*) */
    EV_LESSON_DRAWING, /* "draw it": Done tapped */
} ev_type_t;

typedef struct {
    ev_type_t type;
    int arg;
    uint32_t u32;
    void *ptr; /* cJSON* for EV_WS_MSG, char* (IP) for EV_WIFI_UP; freed by the app task */
} app_ev_t;

static QueueHandle_t s_q;
/* The app task's stack is reserved when the firmware is built: a stack taken from the heap at start-up
 * could fail when Wi-Fi, the screen and audio have used the internal RAM (the robot then restarted). */
#define APP_STACK_BYTES 8192
static StackType_t s_app_stack[APP_STACK_BYTES];
static StaticTask_t s_app_tcb;
static app_state_t s_state = ST_SETUP;
static const mc_config_t *s_cfg;
static bool s_ws_started;
static char s_ip[16];

/* session */
static bool s_authed;
static bool s_session;
static char s_student_id[48];
static char s_student_name[64];
static int s_hb_interval_s = 25;
static int64_t s_last_hb_sent_us;
static int64_t s_last_hb_ack_us;
static int64_t s_last_rssi_us;

/* voice */
static bool s_audio_ready;       /* server answered audio_start */
static bool s_audio_requested;
static bool s_audio_blocked;     /* no voice consent */
static bool s_listen_pending;    /* start streaming as soon as audio_ready arrives */
static volatile bool s_streaming;
static uint32_t s_mic_seq;
static bool s_speech_detected;
static int64_t s_listen_deadline_us;
static uint32_t s_tts_stream;
static bool s_expect_answer;     /* the last thing Mab Cat said was a question */
static char s_speech_lang[12] = "en";
static bool s_standby;           /* resting: the server answers only "Hey Mab Cat" */
static bool s_lesson_paused;     /* the child said "wait": the lesson waits for "continue" */
static int s_wake_misses;        /* voices in standby that were not the wake phrase */
static int64_t s_voice_mute_until_us; /* standby: many voices without the wake phrase (a TV): rest longer */

/* quiz */
static cJSON *s_quiz_options;

/* board (math practice) */
static bool s_board_next;              /* a result said "next": send board_next once Mab Cat has spoken */
static uint32_t s_board_next_after;    /* ...the praise is a TTS stream newer than this one */
static int64_t s_board_next_at_us;     /* when to send it (0: wait for the voice) */
static int64_t s_board_next_deadline_us;
static int64_t s_board_reply_deadline_us; /* waiting for board_result */
static int64_t s_board_close_deadline_us; /* waiting for board_close */

/* lesson board */
static bool s_teach_wait;              /* go on to the next step once Mab Cat has said this one */
static uint32_t s_teach_after;         /* ...her voice for it is a TTS stream newer than this one */
static int64_t s_teach_heard_us;       /* the child spoke during this step (0: not yet) */
static int64_t s_teach_at_us;          /* when to ask for the next step (0: wait for the voice) */
static int64_t s_teach_deadline_us;

static void teach_forget(void);

/* ------------------------------------------------------------------ helpers */

static int64_t now_us(void)
{
    return esp_timer_get_time();
}

static void post(ev_type_t type, int arg, uint32_t u32, void *ptr)
{
    app_ev_t ev = {.type = type, .arg = arg, .u32 = u32, .ptr = ptr};
    if (xQueueSend(s_q, &ev, pdMS_TO_TICKS(50)) != pdTRUE) {
        ESP_LOGW(TAG, "event queue full, dropping event %d", type);
        if (type == EV_WS_MSG) {
            cJSON_Delete(ptr);
        } else {
            free(ptr);
        }
    }
}

static void set_state(app_state_t st)
{
    if (st != s_state) {
        ESP_LOGI(TAG, "state %s -> %s", STATE_NAMES[s_state], STATE_NAMES[st]);
        s_state = st;
    }
}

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

static void send_json(cJSON *o)
{
    char *s = cJSON_PrintUnformatted(o);
    if (s) {
        if (mc_ws_send_text(s, 1000) < 0) {
            ESP_LOGW(TAG, "send failed: %.60s", s);
        }
        cJSON_free(s);
    }
    cJSON_Delete(o);
}

static void send_type(const char *type)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "type", type);
    send_json(o);
}

/* The child stopped Mab Cat: by voice or touch, and how much of her reply they heard (the server keeps the
 * rest, to say it if this was a false alarm, and holds the lesson step). */
static void send_interrupt(const char *reason)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "type", "interrupt");
    cJSON_AddStringToObject(o, "reason", reason);
    cJSON_AddNumberToObject(o, "played_ms", mc_audio_played_ms());
    send_json(o);
}

/* Resting: only "Hey Mab Cat" (or a tap) wakes her. The robot opens the microphone when a voice starts. */
static void set_standby(bool on)
{
    if (s_standby == on) {
        return;
    }
    s_standby = on;
    s_wake_misses = 0;
    mc_audio_standby(on);
    if (s_authed) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "type", "standby");
        cJSON_AddBoolToObject(o, "on", on);
        send_json(o);
    }
}

static const char *lang_name(const char *code)
{
    static const char *const map[][2] = {
        {"en", "English"}, {"ml", "Malayalam"}, {"hi", "Hindi"},   {"ta", "Tamil"},   {"kn", "Kannada"},
        {"te", "Telugu"},  {"bn", "Bengali"},   {"gu", "Gujarati"}, {"mr", "Marathi"}, {"pa", "Punjabi"},
        {"or", "Odia"},    {"ur", "Urdu"},      {"as", "Assamese"},
    };
    for (size_t i = 0; code && i < sizeof(map) / sizeof(map[0]); i++) {
        if (!strncmp(code, map[i][0], 2)) {
            return map[i][1];
        }
    }
    return "another language";
}

static void caption(const char *text)
{
    char fb[64];
    snprintf(fb, sizeof(fb), "(Mab Cat is speaking %s)", lang_name(s_speech_lang));
    mc_ui_set_caption(text, fb);
}

static bool ends_with_question(const char *t)
{
    size_t n = t ? strlen(t) : 0;
    while (n && (t[n - 1] == ' ' || t[n - 1] == '"' || t[n - 1] == '\'' || t[n - 1] == ')')) {
        n--;
    }
    return n && t[n - 1] == '?';
}

/* ------------------------------------------------------------------ protocol actions */

static void send_auth(void)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "type", "auth");
    cJSON_AddStringToObject(o, "token", s_cfg->device_token);
    cJSON_AddStringToObject(o, "firmware", esp_app_get_description()->version);
    send_json(o);
}

static void send_session_start(void)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "type", "session_start");
    cJSON_AddStringToObject(o, "student_id", s_student_id);
    cJSON_AddBoolToObject(o, "tts", true);
    cJSON_AddNumberToObject(o, "tts_sample_rate", MC_AUDIO_SAMPLE_RATE);
    const char *features[2];
    int nf = 0;
    if (mc_board_ready()) {
        features[nf++] = "board"; /* this robot can show Mab Cat's math board */
    }
    if (mc_lesson_ready()) {
        features[nf++] = "teach"; /* ...and lessons step by step on the lesson board */
    }
    if (nf) {
        cJSON_AddItemToObject(o, "features", cJSON_CreateStringArray(features, nf));
    }
    if (strcmp(s_cfg->language, "auto")) {
        char base[4];
        snprintf(base, sizeof(base), "%.2s", s_cfg->language); /* "ml-en" -> "ml": the teacher's reply language */
        cJSON_AddStringToObject(o, "language", base);
    }
    send_json(o);
    mc_ui_set_status("Starting a lesson...");
}

static void stop_listening(bool tell_server)
{
    bool was = s_streaming || s_listen_pending;
    s_streaming = false;
    s_listen_pending = false;
    mc_audio_mic_stream(false);
    mc_ui_set_level(-1);
    mc_board_set_level(-1);
    mc_lesson_set_level(-1);
    if (was && tell_server && s_audio_ready) {
        send_type("speech_ended"); /* the child finished (push-to-talk released) */
    }
}

static bool hands_free(void)
{
    return s_cfg->listen_mode == MC_LISTEN_ALWAYS;
}

/* Open the microphone by itself after Mab Cat has spoken? Hands-free: always, also while the board is
 * open (the server ignores the child reading the problem aloud). "question": after questions, not on
 * the board. */
static bool listen_after_reply(void)
{
    if (s_audio_blocked || !s_session) {
        return false;
    }
    if (hands_free()) {
        return true;
    }
    return s_cfg->listen_mode == MC_LISTEN_QUESTION && s_expect_answer && !mc_board_active();
}

/* A finished utterance (transcript in, or the child is done): hands-free keeps the microphone open for
 * the next one; otherwise wait for Mab Cat's reply. */
static void utterance_done(bool tell_server)
{
    if (hands_free() && s_streaming) {
        if (tell_server && s_audio_ready) {
            send_type("speech_ended");
        }
        s_speech_detected = false;
        s_listen_deadline_us = now_us() + (int64_t)LISTEN_IDLE_MS * 1000;
        mc_ui_set_status("Listening...");
        return;
    }
    stop_listening(tell_server);
    set_state(ST_THINKING);
    mc_ui_set_expression(MC_EXPR_THINKING);
    mc_ui_set_status("Thinking...");
}

static void go_ready(const char *status)
{
    set_state(ST_READY);
    mc_ui_set_expression(MC_EXPR_NEUTRAL);
    mc_ui_set_status(status ? status : "Tap me to talk");
}

static void go_standby(void)
{
    set_standby(true);
    set_state(ST_READY);
    mc_ui_set_expression(MC_EXPR_SLEEPING);
    mc_ui_set_status("Resting - say \"Hey Mab Cat\" or tap me");
}

static void start_listening(void)
{
    if (!s_session) {
        return;
    }
    if (s_audio_blocked) {
        mc_ui_set_status("Voice is off - ask a grown-up to allow it");
        return;
    }
    s_speech_detected = false;
    s_listen_deadline_us = now_us() + (int64_t)(hands_free() ? LISTEN_IDLE_MS : LISTEN_NO_SPEECH_MS) * 1000;
    set_state(ST_LISTENING);
    mc_ui_set_expression(MC_EXPR_LISTENING);
    mc_ui_set_status(hands_free() ? "Listening... (tap me to pause)" : "Listening...");
    mc_ui_set_level(0);
    mc_board_set_level(0);
    mc_lesson_set_level(0);
    if (s_audio_ready) {
        s_streaming = true;
        mc_audio_mic_stream(true);
        return;
    }
    s_listen_pending = true;
    if (!s_audio_requested) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "type", "audio_start");
        cJSON_AddNumberToObject(o, "sample_rate", MC_AUDIO_SAMPLE_RATE);
        cJSON_AddNumberToObject(o, "channels", 1);
        cJSON_AddStringToObject(o, "audio_format", "pcm_s16le");
        cJSON_AddStringToObject(o, "language", s_cfg->language);
        cJSON_AddNumberToObject(o, "stream_id", MIC_STREAM_ID);
        send_json(o);
        s_audio_requested = true;
    }
}

/* ------------------------------------------------------------------ board (math practice) */

static void board_forget(void)
{
    s_board_next = false;
    s_board_next_at_us = 0;
    s_board_reply_deadline_us = 0;
    s_board_close_deadline_us = 0;
}

static void board_send_simple(const char *type, int yes)
{
    char id[32];
    mc_board_id(id, sizeof(id));
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "type", type);
    if (id[0]) {
        cJSON_AddStringToObject(o, "board_id", id);
    }
    if (yes >= 0) {
        cJSON_AddBoolToObject(o, "yes", yes);
    }
    send_json(o);
}

/* The child finished writing: send the strokes. */
static void board_submit(void)
{
    char *json = mc_board_answer_json();
    if (!json) {
        return;
    }
    if (s_state == ST_SPEAKING) { /* answering while Mab Cat still talks: stop talking */
        mc_audio_play_stop();
        send_interrupt("touch");
    }
    stop_listening(false);
    int sent = s_authed && s_session ? mc_ws_send_text(json, 2000) : -1;
    ESP_LOGI(TAG, "board answer: %u bytes %s", (unsigned)strlen(json), sent < 0 ? "NOT sent" : "sent");
    free(json);
    if (sent < 0) {
        mc_board_retry("Mab Cat can't reach the server. Try again.");
        return;
    }
    s_board_reply_deadline_us = now_us() + (int64_t)BOARD_REPLY_MS * 1000;
    set_state(ST_THINKING);
    mc_ui_set_expression(MC_EXPR_THINKING);
}

/* After a result with "next": go on once the praise (a TTS stream newer than now) has been played. */
static void board_wait_for_voice(void)
{
    s_board_next = true;
    s_board_next_after = s_tts_stream;
    s_board_next_at_us = 0;
    s_board_next_deadline_us = now_us() + (int64_t)BOARD_NEXT_WAIT_MS * 1000;
}

static void board_next_soon(int ms)
{
    if (s_board_next && !s_board_next_at_us) {
        s_board_next_at_us = now_us() + (int64_t)ms * 1000;
    }
}

static void board_tick(int64_t now)
{
    bool waited = now >= s_board_next_deadline_us && !mc_audio_playing(); /* no voice came: go on anyway */
    if (s_board_next && ((s_board_next_at_us && now >= s_board_next_at_us) || waited)) {
        s_board_next = false;
        board_send_simple("board_next", -1);
    }
    if (s_board_reply_deadline_us && now >= s_board_reply_deadline_us) {
        s_board_reply_deadline_us = 0;
        mc_board_retry("Let's try that again.");
        go_ready(NULL);
    }
    if (s_board_close_deadline_us && now >= s_board_close_deadline_us) {
        s_board_close_deadline_us = 0;
        mc_board_reset();
    }
}

static void reset_session(void)
{
    stop_listening(false);
    mc_audio_play_stop();
    s_standby = false;
    mc_audio_standby(false);
    s_lesson_paused = false;
    s_authed = false;
    s_session = false;
    s_audio_ready = false;
    s_audio_requested = false;
    s_expect_answer = false;
    cJSON_Delete(s_quiz_options);
    s_quiz_options = NULL;
    mc_ui_hide_quiz();
    mc_ui_set_caption(NULL, NULL);
    board_forget();
    mc_board_reset();
    teach_forget();
    mc_lesson_close();
}

/* ------------------------------------------------------------------ lesson board */

static void teach_forget(void)
{
    s_teach_wait = false;
    s_teach_at_us = 0;
    s_teach_heard_us = 0;
}

/* A step is on the board: go on by itself after Mab Cat has said it (if the step asks for that). */
static void teach_arm(void)
{
    teach_forget();
    if (!mc_lesson_auto_next()) {
        return;
    }
    s_teach_wait = true;
    s_teach_after = s_tts_stream;
    int wait = mc_lesson_read_ms();
    s_teach_deadline_us = now_us() + (int64_t)(wait > TEACH_VOICE_WAIT_MS ? wait : TEACH_VOICE_WAIT_MS) * 1000;
}

static void teach_next_soon(int ms)
{
    if (s_teach_wait && !s_teach_at_us) {
        s_teach_at_us = now_us() + (int64_t)ms * 1000;
    }
}

/* auto: the step timer, not a tap. The server holds it while the lesson waits (paused, interrupted, or
 * asking "shall we go on?") and answers teach_held. */
static void teach_send(const char *type, bool auto_next)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "type", type);
    cJSON_AddNumberToObject(o, "step", mc_lesson_step()); /* a late "next" for a step already left is ignored */
    if (auto_next) {
        cJSON_AddBoolToObject(o, "auto", true);
    }
    send_json(o);
}

static void teach_tick(int64_t now)
{
    if (!s_teach_wait) {
        return;
    }
    /* The board never moves on before the reply: while the child talks, or Mab Cat thinks about what they
     * said, the step waits; after her answer they get a moment more. */
    if ((s_state == ST_LISTENING && s_speech_detected) || s_state == ST_THINKING) {
        s_teach_at_us = 0;
        s_teach_heard_us = now;
        return;
    }
    if (s_state == ST_SPEAKING || mc_audio_playing()) {
        return; /* her voice: the timer starts when it ends (EV_PLAY_FINISHED) */
    }
    if (s_teach_heard_us && !s_teach_at_us) {
        if (now - s_teach_heard_us < (int64_t)TEACH_REPLY_MS * 1000) {
            return; /* her answer has not come yet (tts_error / no voice set the timer) */
        }
        s_teach_at_us = now; /* it never came: go on */
    }
    bool due = (s_teach_at_us && now >= s_teach_at_us) || (!s_teach_heard_us && now >= s_teach_deadline_us);
    if (!due) {
        return;
    }
    teach_forget();
    if (mc_lesson_auto_next() && s_session && !s_lesson_paused) {
        teach_send("teach_next", true);
    }
}

/* A part of the picture tapped: Mab Cat names it, or marks a "find it" answer. Her voice stops first. */
static void lesson_tap(const char *part)
{
    if (!s_authed || !s_session || !mc_lesson_active()) {
        return;
    }
    teach_forget(); /* the child is exploring: the step waits */
    if (s_state == ST_SPEAKING) {
        mc_audio_play_stop(); /* the server stops her voice too */
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "type", "teach_tap");
    cJSON_AddNumberToObject(o, "step", mc_lesson_step());
    cJSON_AddStringToObject(o, "part", part);
    send_json(o);
}

static void lesson_drawing(void)
{
    if (!s_authed || !s_session || !mc_lesson_draw_step()) {
        return;
    }
    teach_forget();
    if (s_state == ST_SPEAKING) {
        mc_audio_play_stop();
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "type", "teach_drawing");
    cJSON_AddNumberToObject(o, "step", mc_lesson_step());
    cJSON_AddItemToObject(o, "strokes", mc_lesson_drawing());
    send_json(o);
    set_state(ST_THINKING);
}

static void lesson_action(mc_lesson_action_t a)
{
    teach_forget();
    if (!s_authed || !s_session) {
        mc_lesson_close();
        return;
    }
    if (s_state == ST_SPEAKING) {
        mc_audio_play_stop(); /* the server stops her voice too */
    }
    stop_listening(false);
    static const char *const TYPES[] = {"teach_next", "teach_back", "teach_repeat", "teach_close"};
    s_lesson_paused = false; /* a tap on the board goes on */
    teach_send(TYPES[a], false);
    if (a == MC_LESSON_CLOSE) {
        mc_lesson_close();
    }
    set_state(ST_THINKING);
}

static void blocked(const char *title, const char *body)
{
    reset_session();
    set_state(ST_BLOCKED);
    mc_ui_set_expression(MC_EXPR_CONCERNED);
    mc_ui_set_status(title);
    mc_ui_show_notice(title, body, false);
}

/* ------------------------------------------------------------------ server messages */

static void on_error_msg(const cJSON *m)
{
    const char *code = jstr(m, "code");
    const char *msg = jstr(m, "message");
    ESP_LOGW(TAG, "server error %s: %s", code ? code : "?", msg ? msg : "");
    if (!code) {
        return;
    }
    if (!strcmp(code, "auth_failed") || !strcmp(code, "auth_timeout") || !strcmp(code, "auth_required")) {
        mc_ws_set_reconnect_delay_ms(60000);
        blocked("Robot not accepted",
                "The server rejected this robot's device token.\n\n"
                "1. In the MabixAI dashboard open Robot devices and rotate the token.\n"
                "2. On the USB console run:  device <device_id> <new token>\n"
                "3. Then run:  reboot");
    } else if (!strcmp(code, "consent_required")) {
        blocked("Parent consent needed",
                "A parent must give learning consent for this student in the MabixAI dashboard "
                "(Students page). Then tap Mab Cat or restart it.");
        set_state(ST_ENDED); /* a tap retries session_start */
    } else if (!strcmp(code, "student_not_found")) {
        blocked("No student for this robot",
                "This robot is not allowed to teach that student.\n\n"
                "Link a student to this robot in the dashboard (Robot devices), "
                "or on the USB console run:  student linked   and   reboot");
    } else if (!strcmp(code, "audio_consent_required")) {
        s_audio_blocked = true;
        stop_listening(false);
        mc_ui_show_notice("Voice is turned off",
                          "A parent has not allowed voice for this student, so Mab Cat cannot listen.\n\n"
                          "You can still answer quizzes by tapping. A parent can allow voice in the MabixAI "
                          "dashboard (Students page).\n\nTap to close.",
                          true);
        go_ready("Tap the answers on screen");
    } else if (!strcmp(code, "usage_limit_reached")) {
        /* handled by the usage_limit_reached message */
    } else if (!strcmp(code, "no_session") || !strcmp(code, "session_not_active")) {
        s_session = false;
        if (s_authed && s_student_id[0]) {
            send_session_start();
        }
    } else if (!strcmp(code, "board_not_open")) {
        board_forget();
        mc_board_reset(); /* the server has no open problem: back to the face */
        go_ready(NULL);
    } else if (!strcmp(code, "bad_strokes")) {
        s_board_reply_deadline_us = 0;
        mc_board_retry("Let's try that again.");
        go_ready(NULL);
    } else if (!strcmp(code, "audio_not_started")) {
        s_audio_ready = false;
        s_audio_requested = false;
        stop_listening(false);
    } else {
        mc_ui_set_status(msg ? msg : code);
    }
}

static void on_connected(const cJSON *m)
{
    s_authed = true;
    s_last_hb_ack_us = now_us();
    mc_ws_set_reconnect_delay_ms(3000);
    int hb = (int)jnum(m, "heartbeat_s", 30);
    s_hb_interval_s = hb > 10 ? hb - 5 : 5;
    const char *linked = jstr(m, "student_id");
    snprintf(s_student_id, sizeof(s_student_id), "%s", s_cfg->student_id[0] ? s_cfg->student_id : (linked ? linked : ""));
    ESP_LOGI(TAG, "authenticated as %s, student %s", s_cfg->device_id, s_student_id[0] ? s_student_id : "(none)");
    if (!s_student_id[0]) {
        set_state(ST_NO_STUDENT);
        mc_ui_set_expression(MC_EXPR_CONCERNED);
        mc_ui_set_status("No student linked");
        mc_ui_show_notice("Who am I teaching?",
                          "No student is linked to this robot.\n\n"
                          "In the MabixAI dashboard open Robot devices and link a student to this robot, "
                          "then restart Mab Cat.\n\nOr on the USB console run:  student <student_id>",
                          false);
        return;
    }
    mc_ui_hide_notice();
    send_session_start();
}

static void on_quiz(const cJSON *m)
{
    const char *q = jstr(m, "text");
    const cJSON *opts = cJSON_GetObjectItemCaseSensitive(m, "options");
    s_expect_answer = true;
    cJSON_Delete(s_quiz_options);
    s_quiz_options = NULL;
    if (cJSON_IsArray(opts) && cJSON_GetArraySize(opts) > 0) {
        s_quiz_options = cJSON_Duplicate(opts, true);
        const char *list[4] = {0};
        int n = 0;
        const cJSON *it;
        cJSON_ArrayForEach(it, opts)
        {
            if (n < 4) {
                list[n++] = cJSON_IsString(it) ? it->valuestring : "?";
            }
        }
        if (mc_lesson_active()) {
            mc_lesson_quiz(q, list, n, cJSON_GetObjectItemCaseSensitive(m, "picture"));
        } else {
            mc_ui_show_quiz(q, list, n);
        }
    } else {
        mc_ui_hide_quiz();
        if (mc_lesson_active()) {
            mc_lesson_quiz(q, NULL, 0, cJSON_GetObjectItemCaseSensitive(m, "picture"));
        }
        caption(q);
    }
    teach_forget(); /* questions wait for the answer */
}

static void handle_msg(const cJSON *m)
{
    const char *t = jstr(m, "type");
    if (!t) {
        return;
    }
    ESP_LOGD(TAG, "<- %s", t);

    if (!strcmp(t, "connected")) {
        on_connected(m);
    } else if (!strcmp(t, "session_started")) {
        s_session = true;
        s_standby = false; /* a new session starts awake (the server's voice pipeline is new too) */
        mc_audio_standby(false);
        s_lesson_paused = false;
        const char *name = jstr(m, "student");
        snprintf(s_student_name, sizeof(s_student_name), "%s", name ? name : "");
        set_state(ST_THINKING); /* the greeting follows */
        char st[96];
        snprintf(st, sizeof(st), "Hi %s!", s_student_name);
        mc_ui_set_status(st);
        const char *lang = jstr(m, "language");
        if (lang) {
            snprintf(s_speech_lang, sizeof(s_speech_lang), "%s", lang);
            mc_ui_set_language(lang);
        }
    } else if (!strcmp(t, "teach_show")) {
        board_forget();
        mc_board_reset();
        mc_ui_hide_quiz();
        mc_lesson_show(m);
        teach_arm(); /* auto_next is false while the step's question waits: nothing moves on by itself */
        if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(m, "waiting_for_student"))) {
            mc_ui_set_status("Your turn - answer Mab Cat");
        }
    } else if (!strcmp(t, "teach_mark")) { /* a "find it" tap or a drawing marked; maybe go on after the praise */
        mc_lesson_teach_mark(m);
        teach_arm();
    } else if (!strcmp(t, "teach_close")) {
        teach_forget();
        s_lesson_paused = false;
        mc_lesson_close();
    } else if (!strcmp(t, "teach_held")) {
        teach_forget(); /* the lesson waits for the child (an answer, "continue", or a tap on the board) */
    } else if (!strcmp(t, "lesson_paused")) {
        teach_forget();
        s_lesson_paused = true;
        mc_ui_set_status("Paused - say \"continue\" when you're ready");
    } else if (!strcmp(t, "lesson_resumed")) {
        s_lesson_paused = false; /* the step comes again (teach_show) */
    } else if (!strcmp(t, "language_changed")) {
        const char *lang = jstr(m, "language");
        const char *name = jstr(m, "name");
        if (lang) {
            snprintf(s_speech_lang, sizeof(s_speech_lang), "%s", lang);
            mc_ui_set_language(lang);
        }
        char st[96];
        snprintf(st, sizeof(st), "Now speaking %s", name ? name : (lang ? lang : ""));
        mc_ui_set_status(st);
        ESP_LOGI(TAG, "language -> %s (%s)", lang ? lang : "?", jstr(m, "reason") ? jstr(m, "reason") : "");
    } else if (!strcmp(t, "wake")) {
        /* "Hey Mab Cat": awake again, and still listening (she answers what came after the wake phrase) */
        s_standby = false;
        s_wake_misses = 0;
        mc_audio_standby(false);
        mc_ui_set_expression(MC_EXPR_HAPPY);
        mc_ui_set_status("Yes? I'm listening...");
        if (s_state == ST_LISTENING) {
            s_listen_deadline_us = now_us() + (int64_t)LISTEN_IDLE_MS * 1000;
        }
    } else if (!strcmp(t, "standby_ignored")) {
        /* a voice, but not the wake phrase: rest again */
        if (s_standby && s_state == ST_LISTENING) {
            stop_listening(false);
            if (++s_wake_misses >= 4) { /* talk that is not for her (TV, grown-ups): stop opening the mic for a while */
                s_wake_misses = 0;
                s_voice_mute_until_us = now_us() + 30 * 1000000LL;
            }
            go_standby();
        }
    } else if (!strcmp(t, "standby")) {
        ESP_LOGI(TAG, "server: standby %s", cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(m, "on")) ? "on" : "off");
    } else if (!strcmp(t, "speech_resumed")) {
        mc_ui_set_status("Let me go on..."); /* nothing was said after the interruption */
    } else if (!strcmp(t, "interrupt_ack")) {
        ESP_LOGI(TAG, "interrupted (%s): %d sentence(s) kept", jstr(m, "reason") ? jstr(m, "reason") : "",
                 (int)jnum(m, "unsaid_sentences", 0));
    } else if (!strcmp(t, "curriculum_changed")) {
        ESP_LOGI(TAG, "lessons %s: %s", jstr(m, "action") ? jstr(m, "action") : "changed",
                 jstr(m, "curriculum_id") ? jstr(m, "curriculum_id") : "");
    } else if (!strcmp(t, "board_show")) {
        board_forget();
        teach_forget();
        mc_lesson_close();
        mc_ui_hide_quiz();
        mc_board_show(m);
    } else if (!strcmp(t, "board_result")) {
        s_board_reply_deadline_us = 0;
        if (mc_board_result(m)) {
            board_wait_for_voice();
        }
    } else if (!strcmp(t, "board_rough")) {
        mc_board_rough(m);
    } else if (!strcmp(t, "board_hint")) {
        mc_board_hint(m);
    } else if (!strcmp(t, "board_close")) {
        board_forget();
        mc_board_close(m);
    } else if (!strcmp(t, "teacher_response")) {
        const char *text = jstr(m, "text");
        caption(text);
        s_expect_answer = ends_with_question(text);
        const char *audio = jstr(m, "audio_status");
        if (audio && !strcmp(audio, "disabled")) { /* no voice coming: behave as if speech finished */
            board_next_soon(2500);                 /* time to read the board instead */
            teach_next_soon(mc_lesson_read_ms());
            if (s_state == ST_LISTENING && s_streaming) {
                /* hands-free and still listening: nothing to do */
            } else if (listen_after_reply()) {
                start_listening();
            } else {
                go_ready(NULL);
            }
        }
    } else if (!strcmp(t, "quiz_question")) {
        on_quiz(m);
    } else if (!strcmp(t, "quiz_help")) {
        mc_lesson_quiz_help(m); /* a hint, the lesson's step again, or the answer together */
    } else if (!strcmp(t, "answer_evaluation")) {
        mc_ui_hide_quiz();
        const cJSON *c = cJSON_GetObjectItemCaseSensitive(m, "correct");
        mc_lesson_mark(cJSON_IsTrue(c));
        mc_ui_set_status(cJSON_IsTrue(c) ? "Correct!" : "Not yet - let's try again");
    } else if (!strcmp(t, "lesson_update")) {
        const char *step = jstr(m, "step");
        const char *title = jstr(m, "title");
        char st[96];
        if (step && !strcmp(step, "completed")) {
            mc_ui_hide_quiz();
            snprintf(st, sizeof(st), "Lesson complete! %s", jstr(m, "score") ? jstr(m, "score") : "");
        } else {
            snprintf(st, sizeof(st), "Lesson: %s", title ? title : "");
        }
        mc_ui_set_status(st);
    } else if (!strcmp(t, "robot_expression")) {
        mc_ui_set_expression(mc_face_expr_from_name(jstr(m, "expression")));
        /* ear_left / ear_right: this board has no ear servos yet */
    } else if (!strcmp(t, "tts_audio_start")) {
        /* audio was already started in the network task (see ws_on_text) */
        s_tts_stream = (uint32_t)jnum(m, "stream_id", 0);
        stop_listening(false); /* half duplex: the microphone stream pauses; the echo canceller listens for barge-in */
        if (s_standby) {
            set_standby(false); /* she was woken (by the wake phrase or the dashboard) */
        }
        set_state(ST_SPEAKING);
    } else if (!strcmp(t, "tts_sentence")) {
        const char *lang = jstr(m, "language");
        snprintf(s_speech_lang, sizeof(s_speech_lang), "%s", lang ? lang : "en");
        caption(jstr(m, "text"));
    } else if (!strcmp(t, "tts_error")) {
        ESP_LOGW(TAG, "TTS error: %s", jstr(m, "message") ? jstr(m, "message") : "");
        board_next_soon(1500);
        teach_next_soon(mc_lesson_read_ms());
        if (s_state == ST_THINKING || s_state == ST_SPEAKING) {
            go_ready("(Mab Cat's voice is not available - read the screen)");
        }
    } else if (!strcmp(t, "stop_speaking")) {
        /* playback already stopped in the network task */
        if (s_session) {
            start_listening();
        }
    } else if (!strcmp(t, "audio_ready")) {
        s_audio_ready = true;
        if (s_listen_pending && s_state == ST_LISTENING) {
            s_listen_pending = false;
            s_streaming = true;
            mc_audio_mic_stream(true);
        }
    } else if (!strcmp(t, "speech_detected")) {
        if (s_state == ST_LISTENING) {
            s_speech_detected = true;
            s_listen_deadline_us = now_us() + (int64_t)LISTEN_MAX_MS * 1000;
        }
    } else if (!strcmp(t, "partial_transcript")) {
        const char *text = jstr(m, "text");
        if (text && s_state == ST_LISTENING) {
            char buf[200];
            snprintf(buf, sizeof(buf), "... %s", text);
            mc_ui_set_caption(buf, "...");
        }
    } else if (!strcmp(t, "processing_status")) {
        const char *st = jstr(m, "status");
        if (st && !strcmp(st, "no_teaching_session") && s_authed) {
            send_session_start();
        }
    } else if (!strcmp(t, "final_transcript") || !strcmp(t, "student_transcript")) {
        if (s_state == ST_LISTENING) {
            utterance_done(false);
        }
        if (!strcmp(t, "student_transcript")) {
            char buf[240];
            snprintf(buf, sizeof(buf), "You: %s", jstr(m, "text") ? jstr(m, "text") : "");
            mc_ui_set_caption(buf, "(you spoke)");
        }
    } else if (!strcmp(t, "transcription_error")) {
        if (hands_free() && s_state == ST_LISTENING && s_streaming) {
            s_speech_detected = false;
            mc_ui_set_status("Sorry, I didn't catch that. Say it again");
        } else {
            stop_listening(false);
            mc_ui_set_expression(MC_EXPR_CONCERNED);
            go_ready("Sorry, I didn't catch that. Tap me to try again");
            mc_ui_set_expression(MC_EXPR_CONCERNED);
        }
    } else if (!strcmp(t, "usage_limit_reached")) {
        reset_session();
        set_state(ST_LIMIT);
        mc_ui_set_expression(MC_EXPR_SLEEPING);
        mc_ui_set_status("See you tomorrow!");
        mc_ui_show_notice("That's all for today!", "You have used today's learning time. Great work - see you tomorrow!",
                          false);
    } else if (!strcmp(t, "session_ended")) {
        stop_listening(false);
        board_forget();
        mc_board_reset();
        teach_forget();
        mc_lesson_close();
        s_session = false;
        set_state(ST_ENDED);
        mc_ui_set_expression(MC_EXPR_SLEEPING);
        mc_ui_set_status("Session ended - tap me to start again");
    } else if (!strcmp(t, "heartbeat_ack")) {
        s_last_hb_ack_us = now_us();
    } else if (!strcmp(t, "error")) {
        on_error_msg(m);
    } else if (!strcmp(t, "media_ready")) {
        ESP_LOGI(TAG, "illustration ready (the robot draws its own pictures on the lesson board)");
    }
}

/* ------------------------------------------------------------------ input */

static void on_tap(void)
{
    switch (s_state) {
    case ST_READY:
        set_standby(false);
        start_listening();
        break;
    case ST_SPEAKING:
        /* barge-in by touch: stop talking and listen */
        mc_audio_play_stop();
        send_interrupt("touch");
        start_listening();
        break;
    case ST_LISTENING:
        if (s_standby) { /* a tap while it checks for the wake phrase: awake */
            set_standby(false);
            s_listen_deadline_us = now_us() + (int64_t)LISTEN_IDLE_MS * 1000;
            mc_ui_set_expression(MC_EXPR_LISTENING);
            mc_ui_set_status("Listening... (tap me to pause)");
        } else if (s_speech_detected) {
            utterance_done(true); /* "I'm done talking" */
        } else {
            stop_listening(false); /* pause listening; tap again to talk */
            go_ready(hands_free() ? "Paused - tap me to talk" : NULL);
        }
        break;
    case ST_ENDED:
        if (s_authed && s_student_id[0]) {
            mc_ui_hide_notice();
            send_session_start();
        }
        break;
    default:
        break; /* thinking, connecting, blocked: nothing to do */
    }
}

static void on_option(int idx)
{
    if (!s_quiz_options || idx < 0 || idx >= cJSON_GetArraySize(s_quiz_options)) {
        return;
    }
    if (s_state == ST_SPEAKING) {
        mc_audio_play_stop();
        send_interrupt("touch");
    }
    stop_listening(false);
    const cJSON *opt = cJSON_GetArrayItem(s_quiz_options, idx);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "type", "student_answer");
    cJSON_AddStringToObject(o, "text", cJSON_IsString(opt) ? opt->valuestring : "");
    cJSON_AddNumberToObject(o, "option_index", idx);
    cJSON_AddItemToObject(o, "options", cJSON_Duplicate(s_quiz_options, true));
    cJSON_AddStringToObject(o, "input", "touch");
    send_json(o);
    mc_ui_hide_quiz();
    set_state(ST_THINKING);
    mc_ui_set_expression(MC_EXPR_THINKING);
    mc_ui_set_status("Checking your answer...");
}

/* ------------------------------------------------------------------ periodic */

static void tick(void)
{
    int64_t now = now_us();
    if (s_state == ST_LISTENING) {
        int level = s_streaming ? mc_audio_mic_level() : 0;
        mc_ui_set_level(level);
        mc_board_set_level(level);
        mc_lesson_set_level(level);
        if (now > s_listen_deadline_us) {
            if (s_speech_detected) {
                utterance_done(true); /* a very long utterance: let the server answer it */
            } else {
                stop_listening(false);
                if (s_standby || (hands_free() && !s_audio_blocked)) {
                    go_standby(); /* nobody talked for a while: rest, wake on "Hey Mab Cat" */
                } else {
                    go_ready(NULL);
                }
            }
        }
    }
    if (s_authed) {
        if (now - s_last_hb_sent_us > (int64_t)s_hb_interval_s * 1000000) {
            s_last_hb_sent_us = now;
            send_type("heartbeat");
        }
        if (now - s_last_hb_ack_us > (int64_t)(s_hb_interval_s * 3 + 10) * 1000000) {
            ESP_LOGW(TAG, "no heartbeat_ack: reconnecting");
            s_last_hb_ack_us = now;
            mc_ws_force_reconnect();
        }
    }
    board_tick(now);
    teach_tick(now);
    if (now - s_last_rssi_us > 5000000) {
        s_last_rssi_us = now;
        mc_ui_set_wifi(mc_wifi_connected(), mc_wifi_rssi());
    }
}

/* ------------------------------------------------------------------ callbacks (other tasks) */

static void wifi_cb(bool up, const char *ip, void *ctx)
{
    (void)ctx;
    post(up ? EV_WIFI_UP : EV_WIFI_DOWN, 0, 0, up && ip ? strdup(ip) : NULL);
}

static void ws_on_open(void *ctx)
{
    (void)ctx;
    post(EV_WS_OPEN, 0, 0, NULL);
}

static void ws_on_close(void *ctx, int code)
{
    (void)ctx;
    post(EV_WS_CLOSED, code, 0, NULL);
}

/* Runs in the WebSocket task. Audio start/end/stop are applied here, in order with the binary
 * frames, so no TTS audio is lost; everything is then passed to the app task. */
static void ws_on_text(void *ctx, const char *text, size_t len)
{
    (void)ctx;
    cJSON *m = cJSON_ParseWithLength(text, len);
    if (!m) {
        ESP_LOGW(TAG, "bad JSON from server");
        return;
    }
    const char *t = jstr(m, "type");
    if (t && !strcmp(t, "tts_audio_start")) {
        mc_audio_play_begin((uint32_t)jnum(m, "stream_id", 0), (int)jnum(m, "sample_rate", MC_AUDIO_SAMPLE_RATE));
    } else if (t && !strcmp(t, "tts_audio_end")) {
        mc_audio_play_end((uint32_t)jnum(m, "stream_id", 0));
    } else if (t && !strcmp(t, "stop_speaking")) {
        mc_audio_play_stop();
    }
    post(EV_WS_MSG, 0, 0, m);
}

static void ws_on_binary(void *ctx, const uint8_t *data, size_t len)
{
    (void)ctx;
    mc_frame_t f;
    if (!mc_frame_parse(data, len, &f)) {
        ESP_LOGW(TAG, "bad binary frame (%u bytes)", (unsigned)len);
        return;
    }
    if (f.kind == MC_FRAME_KIND_TTS) {
        mc_audio_play_push(f.stream_id, f.payload, f.payload_len);
    }
}

static void audio_event_cb(mc_audio_event_t ev, uint32_t sid, void *ctx)
{
    (void)ctx;
    post(ev == MC_AUDIO_EV_PLAYBACK_STARTED    ? EV_PLAY_STARTED
         : ev == MC_AUDIO_EV_PLAYBACK_FINISHED ? EV_PLAY_FINISHED
         : ev == MC_AUDIO_EV_VOICE             ? EV_VOICE
                                               : EV_BARGE_IN,
         0, sid, NULL);
}

/* mic_tx task: one 100 ms frame -> one binary WebSocket message */
static void mic_frame_cb(const int16_t *mono, size_t samples, void *ctx)
{
    (void)ctx;
    static uint8_t buf[MC_FRAME_HEADER_SIZE + MC_MIC_FRAME_SAMPLES * 2];
    if (!s_streaming || samples != MC_MIC_FRAME_SAMPLES) {
        return;
    }
    mc_frame_write_header(buf, MC_FRAME_KIND_MIC, MIC_STREAM_ID, s_mic_seq++);
    memcpy(buf + MC_FRAME_HEADER_SIZE, mono, samples * 2); /* ESP32 is little-endian = pcm_s16le */
    mc_ws_send_bin(buf, sizeof(buf), 200);
}

static void ui_tap_cb(void *ctx)
{
    (void)ctx;
    post(EV_TAP, 0, 0, NULL);
}

static void ui_option_cb(void *ctx, int idx)
{
    (void)ctx;
    post(EV_OPTION, idx, 0, NULL);
}

static void lesson_action_cb(void *ctx, mc_lesson_action_t a)
{
    (void)ctx;
    post(EV_LESSON, (int)a, 0, NULL);
}

static void lesson_tap_cb(void *ctx, const char *part)
{
    (void)ctx;
    char *name = strdup(part ? part : "");
    if (name) {
        post(EV_LESSON_TAP, 0, 0, name);
    }
}

static void lesson_drawing_cb(void *ctx)
{
    (void)ctx;
    post(EV_LESSON_DRAWING, 0, 0, NULL);
}

static void board_submit_cb(void *ctx)
{
    (void)ctx;
    post(EV_BOARD_SUBMIT, 0, 0, NULL);
}

static void board_confirm_cb(void *ctx, bool yes)
{
    (void)ctx;
    post(EV_BOARD_CONFIRM, yes ? 1 : 0, 0, NULL);
}

static void board_close_cb(void *ctx)
{
    (void)ctx;
    post(EV_BOARD_CLOSE, 0, 0, NULL);
}

static void console_volume(int v)
{
    mc_audio_set_volume(v);
}

static void console_status(char *buf, size_t size)
{
    int aec_delay, aec_us;
    float aec_erle;
    mc_audio_aec_info(&aec_delay, &aec_erle, &aec_us);
    snprintf(buf, size,
             "state      : %s\nwifi       : %s%s (rssi %d)\nserver     : %s\nstudent    : %s %s\nsession    : %s\n"
             "voice      : %s\nboard      : %s\nlesson     : %s step %d%s\nstandby    : %s\n"
             "echo canc. : delay %d ms, %.1f dB removed, %d us per 100 ms frame",
             STATE_NAMES[s_state], mc_wifi_connected() ? "connected, IP " : "not connected", mc_wifi_connected() ? s_ip : "",
             mc_wifi_rssi(), mc_ws_connected() ? (s_authed ? "connected, signed in" : "connected") : "not connected",
             s_student_id[0] ? s_student_id : "-", s_student_name, s_session ? "active" : "none",
             s_audio_blocked ? "blocked (no parental voice consent)" : (s_audio_ready ? "ready" : "not started"),
             mc_board_active() ? "open (math practice)" : "closed", mc_lesson_active() ? "open" : "closed",
             mc_lesson_step(), s_lesson_paused ? " (paused)" : "", s_standby ? "on (say \"Hey Mab Cat\")" : "off",
             aec_delay, aec_erle, aec_us);
}

/* ------------------------------------------------------------------ app task */

static void app_task(void *arg)
{
    (void)arg;
    app_ev_t ev;
    for (;;) {
        if (xQueueReceive(s_q, &ev, pdMS_TO_TICKS(100)) == pdTRUE) {
            switch (ev.type) {
            case EV_WIFI_UP:
                snprintf(s_ip, sizeof(s_ip), "%s", ev.ptr ? (char *)ev.ptr : "");
                free(ev.ptr);
                mc_ui_set_wifi(true, mc_wifi_rssi());
                if (s_state <= ST_SERVER) {
                    set_state(ST_SERVER);
                    char st[128];
                    snprintf(st, sizeof(st), "Wi-Fi OK (%s). Connecting to %s...", s_ip, s_cfg->server_host);
                    mc_ui_set_status(st);
                }
                if (!s_ws_started) {
                    const mc_ws_callbacks_t cbs = {
                        .on_open = ws_on_open,
                        .on_close = ws_on_close,
                        .on_text = ws_on_text,
                        .on_binary = ws_on_binary,
                    };
                    s_ws_started = mc_ws_start(s_cfg, &cbs) == ESP_OK;
                }
                break;
            case EV_WIFI_DOWN:
                reset_session();
                mc_ui_set_wifi(false, 0);
                if (s_state != ST_BLOCKED && s_state != ST_LIMIT) {
                    set_state(ST_WIFI);
                    mc_ui_set_expression(MC_EXPR_SLEEPING);
                    mc_ui_set_status("Wi-Fi lost - reconnecting...");
                }
                break;
            case EV_WS_OPEN:
                if (s_state == ST_BLOCKED || s_state == ST_LIMIT) {
                    mc_ui_hide_notice(); /* fresh connection: try again */
                }
                set_state(ST_AUTH);
                mc_ui_set_status("Signing in...");
                send_auth();
                break;
            case EV_WS_CLOSED:
                reset_session();
                if (ev.arg == CLOSE_AUTH_FAILED) {
                    mc_ws_set_reconnect_delay_ms(60000);
                    if (s_state != ST_BLOCKED) {
                        blocked("Robot not accepted", "The server rejected this robot's device token.\n\n"
                                                      "1. In the MabixAI dashboard open Robot devices and rotate the token.\n"
                                                      "2. On the USB console run:  device <device_id> <new token>\n"
                                                      "3. Then run:  reboot");
                    }
                } else if (s_state != ST_BLOCKED && s_state != ST_LIMIT) {
                    set_state(ST_SERVER);
                    mc_ui_set_expression(MC_EXPR_SLEEPING);
                    mc_ui_set_status("Server disconnected - reconnecting...");
                }
                break;
            case EV_WS_MSG:
                handle_msg(ev.ptr);
                cJSON_Delete(ev.ptr);
                break;
            case EV_TAP:
                on_tap();
                break;
            case EV_OPTION:
                on_option(ev.arg);
                break;
            case EV_BOARD_SUBMIT:
                board_submit();
                break;
            case EV_BOARD_CONFIRM:
                board_send_simple("board_confirm", ev.arg);
                s_board_reply_deadline_us = now_us() + (int64_t)BOARD_REPLY_MS * 1000;
                break;
            case EV_BOARD_CLOSE:
                board_forget();
                if (s_authed && s_session) {
                    board_send_simple("board_close", -1); /* the server answers with board_close + stars */
                    s_board_close_deadline_us = now_us() + (int64_t)BOARD_CLOSE_WAIT_MS * 1000;
                } else {
                    mc_board_reset();
                }
                break;
            case EV_LESSON:
                lesson_action((mc_lesson_action_t)ev.arg);
                break;
            case EV_LESSON_TAP:
                lesson_tap(ev.ptr);
                free(ev.ptr);
                break;
            case EV_LESSON_DRAWING:
                lesson_drawing();
                break;
            case EV_PLAY_STARTED:
                s_tts_stream = ev.u32;
                send_type("playback_started");
                set_state(ST_SPEAKING);
                mc_audio_barge_in(s_cfg->barge_in && !s_audio_blocked);
                break;
            case EV_BARGE_IN:
                /* the child talked over Mab Cat (voice barge-in): stop, and send what they said */
                mc_audio_barge_in(false);
                if (s_state == ST_SPEAKING && s_session) {
                    send_interrupt("voice"); /* before the stop: played_ms is what she got to say */
                    mc_audio_play_stop();
                    start_listening();
                    mc_ui_set_status("Yes? I'm listening...");
                }
                break;
            case EV_VOICE:
                /* standby: a voice. Open the microphone (its first words were kept); the server checks for
                 * the wake phrase and answers wake or standby_ignored. */
                if (s_standby && s_state == ST_READY && s_session && !s_audio_blocked &&
                    now_us() >= s_voice_mute_until_us) {
                    start_listening();
                    s_listen_deadline_us = now_us() + (int64_t)STANDBY_LISTEN_MS * 1000;
                    mc_ui_set_status("...");
                }
                break;
            case EV_PLAY_FINISHED:
                if (ev.u32 != s_tts_stream) {
                    break; /* an interrupted older stream */
                }
                send_type("playback_finished");
                mc_audio_barge_in(false);
                {
                    int delay_ms, us;
                    float erle;
                    mc_audio_aec_info(&delay_ms, &erle, &us);
                    ESP_LOGI(TAG, "echo canceller: delay %d ms, %.1f dB removed, %d us per 100 ms", delay_ms, erle, us);
                }
                if (s_board_next && ev.u32 > s_board_next_after) {
                    board_next_soon(700); /* a moment to look at the tick or the answer */
                }
                if (s_teach_wait && ev.u32 > s_teach_after) { /* she has said the step: on to the next */
                    teach_next_soon(mc_lesson_done_screen() ? TEACH_DONE_MS
                                    : s_expect_answer                ? TEACH_ASK_MS
                                    : s_teach_heard_us               ? TEACH_AFTER_TALK_MS
                                                                     : TEACH_AFTER_VOICE_MS);
                }
                if (s_state == ST_SPEAKING) {
                    if (listen_after_reply()) {
                        vTaskDelay(pdMS_TO_TICKS(250)); /* let the speaker go quiet first */
                        start_listening();
                    } else {
                        go_ready(NULL);
                    }
                }
                break;
            }
        }
        tick();
    }
}

/* ------------------------------------------------------------------ start */

esp_err_t mc_app_start(void)
{
    s_cfg = mc_config();
    s_q = xQueueCreate(32, sizeof(app_ev_t));

    const mc_ui_callbacks_t ui_cb = {
        .on_tap = ui_tap_cb, .on_option = ui_option_cb};
    mc_ui_init(&ui_cb);
    const mc_board_callbacks_t board_cb = {
        .on_submit = board_submit_cb,
        .on_confirm = board_confirm_cb,
        .on_close = board_close_cb,
        .on_face_tap = ui_tap_cb, /* tap the small face to answer by voice */
    };
    mc_board_init(&board_cb);
    const mc_lesson_callbacks_t lesson_cb = {
        .on_action = lesson_action_cb,
        .on_option = ui_option_cb, /* quiz answers on the lesson board: like the quiz buttons */
        .on_face_tap = ui_tap_cb,
        .on_tap = lesson_tap_cb,
        .on_drawing = lesson_drawing_cb,
    };
    mc_lesson_init(&lesson_cb);
    mc_ui_set_expression(MC_EXPR_SLEEPING);

    esp_err_t err = mc_audio_init(s_cfg->volume, s_cfg->mic_gain_db, audio_event_cb, mic_frame_cb, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "audio init failed (%s): continuing without sound", esp_err_to_name(err));
    }

    const mc_console_hooks_t hooks = {.on_volume = console_volume, .status = console_status};
    mc_console_start(&hooks);

    const char *missing = NULL;
    if (!mc_config_is_complete(&missing)) {
        set_state(ST_SETUP);
        mc_ui_set_status("Setup needed");
        mc_ui_show_notice("Hi! I'm Mab Cat. Let's set me up.",
                          "Connect me to a computer by USB and run:  idf.py -p /dev/ttyACM0 monitor\n"
                          "Then type these commands:\n\n"
                          "  wifi \"<WiFi name>\" <password>\n"
                          "  server <server LAN IP> 8000\n"
                          "  device <device_id> <device_token>\n"
                          "  reboot\n\n"
                          "Get the device id and token from the MabixAI dashboard: Robot devices > Register.",
                          false);
        ESP_LOGW(TAG, "setup needed: `%s` is not set. Type `help` in this console.", missing);
    } else {
        set_state(ST_WIFI);
        char st[96];
        snprintf(st, sizeof(st), "Connecting to Wi-Fi \"%s\"...", s_cfg->wifi_ssid);
        mc_ui_set_status(st);
        mc_wifi_start(s_cfg->wifi_ssid, s_cfg->wifi_pass, wifi_cb, NULL);
    }

    TaskHandle_t task = xTaskCreateStaticPinnedToCore(app_task, "mc_app", APP_STACK_BYTES, NULL, 5, s_app_stack,
                                                      &s_app_tcb, 0);
    ESP_LOGI(TAG, "memory: internal %u KB free (largest block %u KB), PSRAM %u KB free (console: mem)",
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    return task ? ESP_OK : ESP_FAIL;
}
