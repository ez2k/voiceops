#include "settings.h"

#include <stddef.h>
#include <string.h>

#include "nvs.h"

#define NVS_NAMESPACE "cb_settings"

static const struct {
    const char *key;
    size_t offset;
    size_t size;
} FIELDS[] = {
    {"wifi_ssid", offsetof(settings_t, wifi_ssid), sizeof(((settings_t *)0)->wifi_ssid)},
    {"wifi_pass", offsetof(settings_t, wifi_pass), sizeof(((settings_t *)0)->wifi_pass)},
    {"server", offsetof(settings_t, server), sizeof(((settings_t *)0)->server)},
    {"key", offsetof(settings_t, key), sizeof(((settings_t *)0)->key)},
};

void settings_load(settings_t *s)
{
    memset(s, 0, sizeof(*s));
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        return;  /* 아직 아무것도 저장되지 않았다 */
    }
    for (size_t i = 0; i < sizeof(FIELDS) / sizeof(FIELDS[0]); i++) {
        char *out = (char *)s + FIELDS[i].offset;
        size_t len = FIELDS[i].size;
        if (nvs_get_str(h, FIELDS[i].key, out, &len) != ESP_OK) {
            out[0] = '\0';
        }
    }
    nvs_close(h);
}

esp_err_t settings_set(const char *key, const char *value)
{
    if (strcmp(key, "server") == 0 && strncmp(value, "https://", 8) != 0 && strncmp(value, "http://", 7) != 0) {
        return ESP_ERR_INVALID_ARG;
    }
    for (size_t i = 0; i < sizeof(FIELDS) / sizeof(FIELDS[0]); i++) {
        if (strcmp(key, FIELDS[i].key) != 0) {
            continue;
        }
        if (strlen(value) >= FIELDS[i].size) {
            return ESP_ERR_INVALID_SIZE;
        }
        nvs_handle_t h;
        esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h);
        if (err != ESP_OK) {
            return err;
        }
        err = nvs_set_str(h, key, value);
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
        return err;
    }
    return ESP_ERR_NOT_FOUND;
}
