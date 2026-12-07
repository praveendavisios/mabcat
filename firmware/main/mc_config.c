#include "mc_config.h"

#include <string.h>
#include "esp_log.h"
#include "nvs.h"

static const char *TAG = "mc_config";
static const char *NS = "mabcat";

static mc_config_t s_cfg;

static void set_defaults(mc_config_t *c)
{
    memset(c, 0, sizeof(*c));
    c->server_port = 8000;
    c->server_tls = false;
    strcpy(c->language, "auto");
    c->volume = 70;
    c->mic_gain_db = 30;
    c->listen_mode = MC_LISTEN_ALWAYS;
    c->barge_in = false; /* off until tuned on this board: it mistook her own echo for the child (tap stops her) */
}

mc_config_t *mc_config(void)
{
    return &s_cfg;
}

static void load_str(nvs_handle_t h, const char *key, char *out, size_t size)
{
    size_t len = size;
    if (nvs_get_str(h, key, out, &len) != ESP_OK) {
        /* keep default */
    }
}

esp_err_t mc_config_load(void)
{
    set_defaults(&s_cfg);
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "no saved settings yet");
        return ESP_OK;
    }
    if (err != ESP_OK) {
        return err;
    }
    load_str(h, "ssid", s_cfg.wifi_ssid, sizeof(s_cfg.wifi_ssid));
    load_str(h, "pass", s_cfg.wifi_pass, sizeof(s_cfg.wifi_pass));
    load_str(h, "host", s_cfg.server_host, sizeof(s_cfg.server_host));
    load_str(h, "dev_id", s_cfg.device_id, sizeof(s_cfg.device_id));
    load_str(h, "dev_token", s_cfg.device_token, sizeof(s_cfg.device_token));
    load_str(h, "student", s_cfg.student_id, sizeof(s_cfg.student_id));
    load_str(h, "lang", s_cfg.language, sizeof(s_cfg.language));
    uint16_t u16;
    uint8_t u8;
    if (nvs_get_u16(h, "port", &u16) == ESP_OK) {
        s_cfg.server_port = u16;
    }
    if (nvs_get_u8(h, "tls", &u8) == ESP_OK) {
        s_cfg.server_tls = u8 != 0;
    }
    if (nvs_get_u8(h, "volume", &u8) == ESP_OK) {
        s_cfg.volume = u8 > 100 ? 100 : u8;
    }
    if (nvs_get_u8(h, "mic_gain", &u8) == ESP_OK) {
        s_cfg.mic_gain_db = u8 > 37 ? 37 : u8;
    }
    if (nvs_get_u8(h, "listen", &u8) == ESP_OK) {
        s_cfg.listen_mode = u8 > MC_LISTEN_ALWAYS ? MC_LISTEN_ALWAYS : u8;
    } else if (nvs_get_u8(h, "autolisten", &u8) == ESP_OK && u8 == 0) {
        s_cfg.listen_mode = MC_LISTEN_OFF; /* older firmware's "autolisten off" */
    }
    if (nvs_get_u8(h, "barge3", &u8) == ESP_OK) { /* older "bargein"/"barge2" values are ignored: off again */
        s_cfg.barge_in = u8 != 0;
    }
    nvs_close(h);
    return ESP_OK;
}

esp_err_t mc_config_save(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err |= nvs_set_str(h, "ssid", s_cfg.wifi_ssid);
    err |= nvs_set_str(h, "pass", s_cfg.wifi_pass);
    err |= nvs_set_str(h, "host", s_cfg.server_host);
    err |= nvs_set_str(h, "dev_id", s_cfg.device_id);
    err |= nvs_set_str(h, "dev_token", s_cfg.device_token);
    err |= nvs_set_str(h, "student", s_cfg.student_id);
    err |= nvs_set_str(h, "lang", s_cfg.language);
    err |= nvs_set_u16(h, "port", s_cfg.server_port);
    err |= nvs_set_u8(h, "tls", s_cfg.server_tls ? 1 : 0);
    err |= nvs_set_u8(h, "volume", s_cfg.volume);
    err |= nvs_set_u8(h, "mic_gain", s_cfg.mic_gain_db);
    err |= nvs_set_u8(h, "listen", s_cfg.listen_mode);
    err |= nvs_set_u8(h, "barge3", s_cfg.barge_in ? 1 : 0);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "saving settings failed: %s", esp_err_to_name(err));
    }
    return err;
}

esp_err_t mc_config_erase(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_erase_all(h);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    set_defaults(&s_cfg);
    return err;
}

bool mc_config_is_complete(const char **missing)
{
    const char *m = NULL;
    if (!s_cfg.wifi_ssid[0]) {
        m = "wifi";
    } else if (!s_cfg.server_host[0]) {
        m = "server";
    } else if (!s_cfg.device_id[0] || !s_cfg.device_token[0]) {
        m = "device";
    }
    if (missing) {
        *missing = m;
    }
    return m == NULL;
}
