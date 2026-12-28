#pragma once
/* NVS with one entry: the feed key (api/key), made up. */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
typedef int esp_err_t;
typedef uint32_t nvs_handle_t;
#define ESP_OK 0
#define NVS_READONLY 0
static inline esp_err_t nvs_open(const char *ns, int mode, nvs_handle_t *h){ (void)mode; *h = 1; return strcmp(ns, "api") ? -1 : 0; }
static inline esp_err_t nvs_get_str(nvs_handle_t h, const char *key, char *out, size_t *n){
    (void)h;
    if (strcmp(key, "key") || *n < 5) return -1;
    memcpy(out, "test", 5);
    *n = 5;
    return ESP_OK;
}
static inline void nvs_close(nvs_handle_t h){ (void)h; }
