/* Factory reset for a new owner; see factory_reset.h. */
#include "factory_reset.h"
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_wifi.h"
#include "nvs.h"
#include "memory_probe.h"
#include "wall_log.h"

static esp_err_t first(esp_err_t have, esp_err_t next){ return have != ESP_OK ? have : next; }

/* Erases the named keys of one namespace; missing keys and a missing
 * namespace are fine (nothing to erase). */
static esp_err_t erase_keys(const char *ns, const char *const *keys, int n, int *erased){
    nvs_handle_t h;
    esp_err_t e = nvs_open(ns, NVS_READWRITE, &h), r = ESP_OK;
    if (e == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (e != ESP_OK) return e;
    for (int i = 0; i < n; ++i) {
        e = nvs_erase_key(h, keys[i]);
        if (e == ESP_OK) ++*erased;
        else if (e != ESP_ERR_NVS_NOT_FOUND) r = first(r, e);
    }
    r = first(r, nvs_commit(h));
    nvs_close(h);
    return r;
}

static esp_err_t erase_owned(void){
    nvs_handle_t h;
    esp_err_t e = nvs_open("fw_owned", NVS_READWRITE, &h);
    if (e == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (e != ESP_OK) return e;
    e = nvs_erase_all(h);                 /* this namespace only: it is all ours */
    e = first(e, nvs_commit(h));
    nvs_close(h);
    return e;
}

/* An empty station config, stored as the Arduino core stores one (driver
 * NVS), so stock finds no network there either. */
static esp_err_t erase_station(void){
    wifi_config_t empty;
    esp_err_t e;
    memset(&empty, 0, sizeof empty);
    e = esp_wifi_set_storage(WIFI_STORAGE_FLASH);
    if (e == ESP_OK) e = esp_wifi_set_config(WIFI_IF_STA, &empty);
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    return e;
}

esp_err_t fw_factory_reset_erase(void){
    static const char *const wifi_keys[] = {"nets", "ssid", "pass", "open"};
    static const char *const usercfg_keys[] = {"json", "config_hash"};
    int nets = 0, cfg = 0;
    esp_err_t o = erase_owned();
    esp_err_t w = erase_keys("wifi", wifi_keys, 4, &nets);
    esp_err_t u = erase_keys("usercfg", usercfg_keys, 2, &cfg);
    esp_err_t s = erase_station();
    char extra[120];
    snprintf(extra, sizeof extra, "\"owned_err\":%d,\"wifi_err\":%d,\"wifi_keys\":%d,\"usercfg_err\":%d,"
             "\"usercfg_keys\":%d,\"station_err\":%d", (int)o, (int)w, nets, (int)u, cfg, (int)s);
    fw_mem_report("factory_reset", extra);
    return first(first(o, w), first(u, s));
}

static unsigned s_delay_ms;

/* Its own task, not the timer task: NVS and the Wi-Fi driver want stack. */
static void reset_task(void *arg){
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(s_delay_ms));
    fw_factory_reset_erase();
    fw_state("{\"event\":\"factory_reset_restart\"}");
    esp_restart();
}

esp_err_t fw_factory_reset_schedule(unsigned delay_ms){
    static bool started;
    if (started) return ESP_ERR_INVALID_STATE;
    s_delay_ms = delay_ms;
    if (xTaskCreate(reset_task, "fw_reset", 4096, NULL, 5, NULL) != pdPASS) return ESP_ERR_NO_MEM;
    started = true;
    return ESP_OK;
}
