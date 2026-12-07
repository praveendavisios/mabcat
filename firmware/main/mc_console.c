#include "mc_console.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_console.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "sdkconfig.h"
#include "mc_config.h"

static const char *TAG = "mc_console";
static mc_console_hooks_t s_hooks;

static void copy_str(char *dst, size_t size, const char *src)
{
    strncpy(dst, src, size - 1);
    dst[size - 1] = '\0';
}

static int saved(void)
{
    if (mc_config_save() != ESP_OK) {
        printf("ERROR: could not save settings\n");
        return 1;
    }
    printf("Saved. Type `reboot` to apply.\n");
    return 0;
}

static int parse_on_off(const char *s, bool *out)
{
    if (!strcmp(s, "on") || !strcmp(s, "1") || !strcmp(s, "yes")) {
        *out = true;
        return 0;
    }
    if (!strcmp(s, "off") || !strcmp(s, "0") || !strcmp(s, "no")) {
        *out = false;
        return 0;
    }
    return 1;
}

static int cmd_wifi(int argc, char **argv)
{
    if (argc < 2 || argc > 3) {
        printf("usage: wifi <ssid> [password]   (quote names with spaces: wifi \"My WiFi\" secret)\n");
        return 1;
    }
    if (strlen(argv[1]) > 32 || (argc == 3 && strlen(argv[2]) > 64)) {
        printf("ERROR: SSID max 32 characters, password max 64\n");
        return 1;
    }
    mc_config_t *c = mc_config();
    copy_str(c->wifi_ssid, sizeof(c->wifi_ssid), argv[1]);
    copy_str(c->wifi_pass, sizeof(c->wifi_pass), argc == 3 ? argv[2] : "");
    return saved();
}

static int cmd_server(int argc, char **argv)
{
    if (argc < 2 || argc > 3) {
        printf("usage: server <host-or-LAN-IP> [port]   e.g. server 192.168.1.20 8000\n");
        return 1;
    }
    if (!strcmp(argv[1], "127.0.0.1") || !strcmp(argv[1], "localhost") || !strcmp(argv[1], "0.0.0.0")) {
        printf("ERROR: use the server PC's LAN IP (run `hostname -I` on it), not %s\n", argv[1]);
        return 1;
    }
    mc_config_t *c = mc_config();
    if (strlen(argv[1]) >= sizeof(c->server_host)) {
        printf("ERROR: host name too long\n");
        return 1;
    }
    int port = argc == 3 ? atoi(argv[2]) : 8000;
    if (port <= 0 || port > 65535) {
        printf("ERROR: bad port\n");
        return 1;
    }
    copy_str(c->server_host, sizeof(c->server_host), argv[1]);
    c->server_port = (uint16_t)port;
    return saved();
}

static int cmd_tls(int argc, char **argv)
{
    bool on;
    if (argc != 2 || parse_on_off(argv[1], &on)) {
        printf("usage: tls <on|off>   on = wss:// (production, behind Caddy/nginx), off = ws:// (LAN testing)\n");
        return 1;
    }
    mc_config()->server_tls = on;
    return saved();
}

static int cmd_device(int argc, char **argv)
{
    if (argc != 3) {
        printf("usage: device <device_id> <device_token>\n"
               "  Register the robot in the MabixAI dashboard (Robot devices) to get both.\n");
        return 1;
    }
    mc_config_t *c = mc_config();
    if (strlen(argv[1]) >= sizeof(c->device_id) || strlen(argv[2]) >= sizeof(c->device_token)) {
        printf("ERROR: device id or token too long\n");
        return 1;
    }
    copy_str(c->device_id, sizeof(c->device_id), argv[1]);
    copy_str(c->device_token, sizeof(c->device_token), argv[2]);
    return saved();
}

static int cmd_student(int argc, char **argv)
{
    if (argc != 2) {
        printf("usage: student <student_id|linked>   linked = use the student linked to this device in the dashboard\n");
        return 1;
    }
    mc_config_t *c = mc_config();
    if (!strcmp(argv[1], "linked")) {
        c->student_id[0] = '\0';
    } else if (strlen(argv[1]) < sizeof(c->student_id)) {
        copy_str(c->student_id, sizeof(c->student_id), argv[1]);
    } else {
        printf("ERROR: id too long\n");
        return 1;
    }
    return saved();
}

static int cmd_lang(int argc, char **argv)
{
    if (argc != 2 || strlen(argv[1]) >= sizeof(mc_config()->language)) {
        printf("usage: lang <auto|en|ml|hi|ta|kn|te|ml-en|hi-en|...>   speech language hint for the server\n");
        return 1;
    }
    copy_str(mc_config()->language, sizeof(mc_config()->language), argv[1]);
    return saved();
}

static int cmd_volume(int argc, char **argv)
{
    int v = argc == 2 ? atoi(argv[1]) : -1;
    if (v < 0 || v > 100) {
        printf("usage: volume <0-100>\n");
        return 1;
    }
    mc_config()->volume = (uint8_t)v;
    if (s_hooks.on_volume) {
        s_hooks.on_volume(v);
    }
    if (mc_config_save() != ESP_OK) {
        printf("ERROR: could not save\n");
        return 1;
    }
    printf("Volume %d (applied now)\n", v);
    return 0;
}

static int cmd_micgain(int argc, char **argv)
{
    int v = argc == 2 ? atoi(argv[1]) : -1;
    if (v < 0 || v > 37) {
        printf("usage: micgain <0-37>   microphone gain in dB (default 30)\n");
        return 1;
    }
    mc_config()->mic_gain_db = (uint8_t)v;
    return saved();
}

static const char *const LISTEN_NAMES[] = {"off", "question", "always"};

static int cmd_autolisten(int argc, char **argv)
{
    int mode = -1;
    for (int i = 0; argc == 2 && i < 3; i++) {
        if (!strcmp(argv[1], LISTEN_NAMES[i])) {
            mode = i;
        }
    }
    if (argc == 2 && !strcmp(argv[1], "on")) {
        mode = MC_LISTEN_ALWAYS;
    }
    if (mode < 0) {
        printf("usage: autolisten <always|question|off>\n"
               "  always   : hands-free, listen after every reply and while the board is open (default)\n"
               "  question : listen after Mab Cat asks a question\n"
               "  off      : tap Mab Cat to talk\n");
        return 1;
    }
    mc_config()->listen_mode = (uint8_t)mode;
    return saved();
}

static int cmd_bargein(int argc, char **argv)
{
    bool on;
    if (argc != 2 || parse_on_off(argv[1], &on)) {
        printf("usage: bargein <on|off>   talking over Mab Cat stops her (off by default; tapping always does)\n"
               "  An echo canceller removes her own voice from the microphones first, so the child can be\n"
               "  quieter than her. Turn it off if she still stops by herself (and tell us: `status` shows\n"
               "  the echo canceller's numbers).\n");
        return 1;
    }
    mc_config()->barge_in = on;
    return saved();
}

static int cmd_config(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    const mc_config_t *c = mc_config();
    size_t tl = strlen(c->device_token);
    printf("wifi        : %s (password %s)\n", c->wifi_ssid[0] ? c->wifi_ssid : "(not set)", c->wifi_pass[0] ? "set" : "none");
    printf("server      : %s://%s:%u\n", c->server_tls ? "wss" : "ws", c->server_host[0] ? c->server_host : "(not set)",
           c->server_port);
    printf("device      : %s\n", c->device_id[0] ? c->device_id : "(not set)");
    printf("token       : %s%.*s\n", tl ? "****" : "(not set)", tl > 4 ? 4 : 0, tl > 4 ? c->device_token + tl - 4 : "");
    printf("student     : %s\n", c->student_id[0] ? c->student_id : "(linked in dashboard)");
    printf("language    : %s\n", c->language);
    printf("volume      : %u   micgain: %u dB   autolisten: %s   bargein: %s\n", c->volume, c->mic_gain_db,
           LISTEN_NAMES[c->listen_mode > 2 ? 2 : c->listen_mode], c->barge_in ? "on" : "off");
    const char *missing = NULL;
    if (!mc_config_is_complete(&missing)) {
        printf("NOT READY   : set `%s` next (see `help`)\n", missing);
    }
    return 0;
}

static int cmd_status(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    char buf[512] = "status not available";
    if (s_hooks.status) {
        s_hooks.status(buf, sizeof(buf));
    }
    printf("%s\n", buf);
    return 0;
}

static int cmd_mem(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    static const struct {
        const char *name;
        uint32_t caps;
    } kinds[] = {{"internal", MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT}, {"dma", MALLOC_CAP_DMA}, {"psram", MALLOC_CAP_SPIRAM}};
    printf("%-9s %10s %10s %10s %10s\n", "memory", "total", "free", "min free", "largest");
    for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
        printf("%-9s %10u %10u %10u %10u\n", kinds[i].name, (unsigned)heap_caps_get_total_size(kinds[i].caps),
               (unsigned)heap_caps_get_free_size(kinds[i].caps), (unsigned)heap_caps_get_minimum_free_size(kinds[i].caps),
               (unsigned)heap_caps_get_largest_free_block(kinds[i].caps));
    }
    printf("(bytes; \"min free\" is the lowest since boot. Keep internal min free above ~30000.)\n");
    return 0;
}

static int cmd_reboot(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    printf("Rebooting...\n");
    fflush(stdout);
    esp_restart();
    return 0;
}

static int cmd_factory_reset(int argc, char **argv)
{
    if (argc != 2 || strcmp(argv[1], "yes")) {
        printf("usage: factory-reset yes   (erases Wi-Fi, server and device token)\n");
        return 1;
    }
    if (mc_config_erase() != ESP_OK) {
        printf("ERROR: erase failed\n");
        return 1;
    }
    printf("Settings erased. Type `reboot`.\n");
    return 0;
}

static void reg(const char *name, const char *help, esp_console_cmd_func_t fn)
{
    const esp_console_cmd_t cmd = {.command = name, .help = help, .hint = NULL, .func = fn};
    ESP_ERROR_CHECK(esp_console_cmd_register(&cmd));
}

esp_err_t mc_console_start(const mc_console_hooks_t *hooks)
{
    if (hooks) {
        s_hooks = *hooks;
    }
    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t repl_config = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    repl_config.prompt = "mabcat>";
    repl_config.max_cmdline_length = 256;
    repl_config.task_stack_size = 6144;

#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    esp_console_dev_usb_serial_jtag_config_t hw_config = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    esp_err_t err = esp_console_new_repl_usb_serial_jtag(&hw_config, &repl_config, &repl);
#elif CONFIG_ESP_CONSOLE_UART
    esp_console_dev_uart_config_t hw_config = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
    esp_err_t err = esp_console_new_repl_uart(&hw_config, &repl_config, &repl);
#else
    esp_err_t err = ESP_ERR_NOT_SUPPORTED;
#endif
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "console not started: %s", esp_err_to_name(err));
        return err;
    }
    esp_console_register_help_command();
    reg("wifi", "Set Wi-Fi (2.4 GHz only): wifi <ssid> [password]", cmd_wifi);
    reg("server", "Set the MabixAI server: server <LAN-IP-or-host> [port]", cmd_server);
    reg("tls", "Use wss:// (on) or ws:// (off): tls <on|off>", cmd_tls);
    reg("device", "Set device id and token from the dashboard: device <id> <token>", cmd_device);
    reg("student", "Choose the student: student <student_id|linked>", cmd_student);
    reg("lang", "Speech language hint: lang <auto|en|ml|hi|ta|kn|te|...>", cmd_lang);
    reg("volume", "Speaker volume: volume <0-100>", cmd_volume);
    reg("micgain", "Microphone gain: micgain <0-37>", cmd_micgain);
    reg("autolisten", "When to listen: autolisten <always|question|off>", cmd_autolisten);
    reg("bargein", "Voice stops Mab Cat (experimental): bargein <on|off>", cmd_bargein);
    reg("config", "Show saved settings", cmd_config);
    reg("status", "Show Wi-Fi, server and session state", cmd_status);
    reg("mem", "Show free memory (internal RAM and PSRAM)", cmd_mem);
    reg("reboot", "Restart the robot", cmd_reboot);
    reg("factory-reset", "Erase MabCat settings: factory-reset yes", cmd_factory_reset);
    return esp_console_start_repl(repl);
}
