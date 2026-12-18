/* Persists the core state (profiles + config) as one NVS blob. */
#include <string.h>

#include "app.h"
#include "esp_log.h"
#include "nvs.h"

static const char *TAG = "store";
#define NS "blekbd" /* the project's old name; kept so existing pairings survive */
#define KEY "state"

bool store_load(kbd_persist_t *st)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    size_t len = sizeof(*st);
    esp_err_t err = nvs_get_blob(h, KEY, st, &len);
    nvs_close(h);
    if (err != ESP_OK || len != sizeof(*st)) {
        ESP_LOGW(TAG, "no valid stored state (%s, %u bytes)", esp_err_to_name(err),
                 (unsigned)len);
        return false;
    }
    return true;
}

bool store_save(const kbd_persist_t *st)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, KEY, st, sizeof(*st));
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "save failed: %s", esp_err_to_name(err));
    }
    return err == ESP_OK;
}
