/* The owned dashboard's settings API (SETTINGS.md "API"). Signing in pairs a
 * browser with a code shown on the wall; every settings route then needs
 * "Authorization: Bearer <key>" (the paired browser's key, or the device key
 * the desk uses). Never logs keys, codes or settings values. */
#include "dashboard_api.h"
#include <stdbool.h>
#include "weather.h"
#include "vendor_images.h"
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <stdarg.h>
#include <string.h>
#include <time.h>
#include "esp_random.h"
#include "esp_timer.h"
#include "cJSON.h"
#include "aliases.h"
#include "feed.h"
#include "fw_pair.h"
#include "fw_settings.h"
#include "memory_probe.h"
#include "owner_alias.h"
#include "owner_descriptor.h"
#include "settings_store.h"
#include "stats.h"
#include "fw_analytics.h"
#include "explore.h"
#include "big_buffer.h"
#include "wall_log.h"
#include "sync_store.h"
#include "app_settings.h"
#include "aero_key.h"
#include "community.h"
#include "fw_assets.h"
#include "fw_logo.h"
#include "games_server.h"
#include "factory_reset.h"
#include "web_update.h"

#define BODY_MAX 8192
#define PAIR_START_GAP_MS 5000

static uint32_t now_ms(void){ return (uint32_t)(esp_timer_get_time() / 1000); }

static esp_err_t reply(httpd_req_t *req, const char *status, const char *body){
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, body);
}

static esp_err_t error(httpd_req_t *req, const char *status, const char *why){
    char body[160];
    snprintf(body, sizeof body, "{\"error\":\"%s\"}", why);
    return reply(req, status, body);
}

/* Reads the body (at most BODY_MAX). Returns NULL on failure (reply sent). */
static char *body(httpd_req_t *req){
    char *b;
    int got = 0;
    if (req->content_len > BODY_MAX) { error(req, "413 Payload Too Large", "too large"); return NULL; }
    b = malloc(req->content_len + 1);
    if (!b) { error(req, "500 Internal Server Error", "out of memory"); return NULL; }
    while (got < (int)req->content_len) {
        int r = httpd_req_recv(req, b + got, req->content_len - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (r <= 0) { free(b); return NULL; }
        got += r;
    }
    b[got] = 0;
    return b;
}

/* The browser's key, or the device key (desk). */
static bool signed_in(httpd_req_t *req){
    static const char hex[] = "0123456789abcdef";
    char auth[80];
    bool ok;
    if (httpd_req_get_hdr_value_len(req, "Authorization") != 71 ||
        httpd_req_get_hdr_value_str(req, "Authorization", auth, sizeof auth) != ESP_OK ||
        strncmp(auth, "Bearer ", 7))
        return false;
    {
        FwPair *p = fw_store_pair_lock();
        ok = p && fw_pair_check(p, auth + 7);
        fw_store_pair_unlock(false);
    }
    if (!ok) {
        uint8_t key[32], any = 0, diff = 0;
        fw_owner_descriptor_key(key);
        for (int i = 0; i < 32; ++i) {
            any |= key[i];
            diff |= (uint8_t)(auth[7 + 2 * i] ^ hex[key[i] >> 4]);
            diff |= (uint8_t)(auth[8 + 2 * i] ^ hex[key[i] & 15]);
        }
        ok = any && !diff;
        memset(key, 0, sizeof key);
    }
    memset(auth, 0, sizeof auth);
    return ok;
}

static bool gate(httpd_req_t *req){
    FwPair *p;
    if (signed_in(req)) return true;
    /* Just after start the sign-ins may not be loaded yet: "try again", not
     * "signed out" (a 401 makes the page forget its key). */
    if (!(p = fw_store_pair_lock())) { error(req, "503 Service Unavailable", "starting up; try again"); return false; }
    fw_store_pair_unlock(false);
    error(req, "401 Unauthorized", "sign in on the dashboard first");
    return false;
}

static bool if_match(httpd_req_t *req, uint32_t *rev){
    char v[24], *end;
    unsigned long n;
    if (httpd_req_get_hdr_value_str(req, "If-Match", v, sizeof v) != ESP_OK) return false;
    n = strtoul(v[0] == '"' ? v + 1 : v, &end, 10);
    *rev = (uint32_t)n;
    return end != v;
}

/* ------------------------------------------------------------ signing in */

static esp_err_t session_get(httpd_req_t *req){
    char b[96];
    FwPair *p = fw_store_pair_lock();
    int left = 0;
    bool showing = p && fw_pair_code(p, now_ms(), &left) != NULL;
    fw_store_pair_unlock(false);
    snprintf(b, sizeof b, "{\"signed_in\":%s,\"code_showing\":%s,\"seconds_left\":%d}", signed_in(req) ? "true" : "false",
             showing ? "true" : "false", showing ? left : 0);
    return reply(req, "200 OK", b);
}

static esp_err_t pair_start(httpd_req_t *req){
    static uint32_t last;
    uint32_t now = now_ms();
    FwPair *p;
    if (last && now - last < PAIR_START_GAP_MS) return error(req, "429 Too Many Requests", "wait a few seconds");
    if (!(p = fw_store_pair_lock())) return error(req, "503 Service Unavailable", "starting up; try again");
    last = now;
    fw_pair_start(p, now, esp_random());
    fw_store_pair_unlock(false);
    fw_mem_report("pair_code_shown", NULL);
    return reply(req, "200 OK", "{\"seconds\":120}");
}

static esp_err_t pair_finish(httpd_req_t *req){
    char *b = body(req), key_hex[65], out[96];
    cJSON *j;
    const cJSON *code;
    uint8_t key[32];
    FwPair *p;
    int rc, tries;
    if (!b) return ESP_OK;
    j = cJSON_Parse(b);
    free(b);
    code = cJSON_GetObjectItemCaseSensitive(j, "code");
    if (!cJSON_IsString(code)) { cJSON_Delete(j); return error(req, "400 Bad Request", "code required"); }
    if (!(p = fw_store_pair_lock())) { cJSON_Delete(j); return error(req, "503 Service Unavailable", "starting up; try again"); }
    esp_fill_random(key, sizeof key);
    rc = fw_pair_finish(p, code->valuestring, now_ms(), key, key_hex);
    tries = FW_PAIR_TRIES - p->tries;
    fw_store_pair_unlock(rc == FW_PAIR_OK);
    cJSON_Delete(j);
    memset(key, 0, sizeof key);
    {
        char extra[48];
        snprintf(extra, sizeof extra, "\"ok\":%s", rc == FW_PAIR_OK ? "true" : "false");
        fw_mem_report("pair_finish", extra);
    }
    if (rc == FW_PAIR_NO_CODE) return error(req, "409 Conflict", "no code on the wall; ask for a new one");
    if (rc == FW_PAIR_WRONG) {
        snprintf(out, sizeof out, "{\"error\":\"wrong code\",\"tries_left\":%d}", tries > 0 && tries < FW_PAIR_TRIES ? tries : 0);
        return reply(req, "403 Forbidden", out);
    }
    snprintf(out, sizeof out, "{\"key\":\"%s\"}", key_hex);
    memset(key_hex, 0, sizeof key_hex);
    return reply(req, "200 OK", out);
}

static esp_err_t pair_forget(httpd_req_t *req){
    FwPair *p;
    if (!gate(req)) return ESP_OK;
    if (!(p = fw_store_pair_lock())) return error(req, "503 Service Unavailable", "starting up; try again");
    fw_pair_forget_all(p);
    fw_store_pair_unlock(true);
    fw_mem_report("pair_forgot_all", NULL);
    return reply(req, "200 OK", "{\"signed_in\":false}");
}

/* Factory reset for a new owner (factory_reset.h). Needs the body
 * {"confirm":"reset"} as well as a sign-in, so nothing erases by accident.
 * Answers first, then erases and restarts into setup mode. */
#define RESET_DELAY_MS 1500
static esp_err_t factory_reset_post(httpd_req_t *req){
    char *b;
    cJSON *json, *c;
    bool ok;
    esp_err_t e;
    if (!gate(req)) return ESP_OK;
    if (!(b = body(req))) return ESP_OK;
    json = cJSON_Parse(b);
    free(b);
    c = json ? cJSON_GetObjectItemCaseSensitive(json, "confirm") : NULL;
    ok = cJSON_IsString(c) && strcmp(c->valuestring, "reset") == 0;
    cJSON_Delete(json);
    if (!ok) return error(req, "400 Bad Request", "send {\"confirm\":\"reset\"} to reset");
    e = fw_factory_reset_schedule(RESET_DELAY_MS);
    if (e == ESP_ERR_INVALID_STATE) return error(req, "409 Conflict", "a reset is already on its way");
    if (e != ESP_OK) return error(req, "500 Internal Server Error", "could not start the reset");
    fw_mem_report("factory_reset_requested", NULL);
    return reply(req, "200 OK", "{\"status\":\"ok\",\"action\":\"reset_and_restart\",\"restart_in_seconds\":2}");
}

/* Firmware updates from the website (web_update.h). */
static esp_err_t firmware_send(httpd_req_t *req, const char *status){
    FwWebUpdateStatus u;
    char b[640];
    fw_web_update_status(&u);
    snprintf(b, sizeof b,
             "{\"state\":\"%s\",\"error\":\"%s\",\"running\":\"%s\",\"running_built\":\"%s\","
             "\"available\":\"%s\",\"available_built\":\"%s\",\"newer\":%s,\"keyed\":%s,\"checked\":%u,"
             "\"done\":%u,\"total\":%u}",
             u.state, u.error, u.running, u.running_built, u.available, u.available_built, u.newer ? "true" : "false",
             u.keyed ? "true" : "false", (unsigned)u.checked, (unsigned)u.done, (unsigned)u.total);
    return reply(req, status, b);
}

static esp_err_t firmware_get(httpd_req_t *req){
    if (!gate(req)) return ESP_OK;
    return firmware_send(req, "200 OK");
}

static esp_err_t firmware_check(httpd_req_t *req){
    if (!gate(req)) return ESP_OK;
    if (!fw_web_update_check()) return error(req, "409 Conflict", "an update is being installed");
    return firmware_send(req, "202 Accepted");
}

static esp_err_t firmware_install(httpd_req_t *req){
    if (!gate(req)) return ESP_OK;
    if (!fw_web_update_install()) return error(req, "409 Conflict", "no newer firmware to install, or busy");
    fw_mem_report("web_update_requested", NULL);
    return firmware_send(req, "202 Accepted");
}

/* ------------------------------------------------------------ work buffers */

/* Where a reply is built: the shared block (big_buffer.h) when it is free
 * within WORK_WAIT_MS, else the heap when it can spare `bytes` and 16 KiB
 * more, else NULL (the caller answers busy). The block is often held, by a
 * game's frames (all game long) or the feed's TLS (seconds), and this runs on
 * the server task, which also carries the phones' game input: waiting 5 s for
 * it here froze both paddles whenever a dashboard opened during a game. */
#define WORK_WAIT_MS 300
typedef struct { char *b; size_t cap; bool big; } Work;

static bool work_take(Work *w, size_t bytes){
    FwMemSnapshot m;
    w->big = true;
    w->cap = fw_big_bytes;
    if ((w->b = (char *)fw_big_take(fw_games_active() ? 0 : WORK_WAIT_MS))) return true;
    w->big = false;
    w->cap = bytes;
    fw_mem_snapshot(&m);
    if (m.free_internal >= bytes + 16384 && m.largest_internal >= bytes + 1024) w->b = malloc(bytes);
    return w->b != NULL;
}

/* Wipes the first `wipe` bytes, then gives the buffer back. */
static void work_give(Work *w, size_t wipe){
    memset(w->b, 0, wipe < w->cap ? wipe : w->cap);
    if (w->big) fw_big_give();
    else free(w->b);
    w->b = NULL;
}

/* ------------------------------------------------------------ settings */

/* Sent in pieces through one 4 KiB work buffer: the settings (up to 4 KiB),
 * then the airport names (up to 4 KiB) into the same buffer, then the status.
 * One block of 4 KiB is nearly always to be had; the 16 KiB this used to
 * need in one piece seldom was, on a wall up for a while, and a save that went
 * through then answered "busy" (the page kept the old revision, and the next
 * save was refused as changed elsewhere). Wiped before it is given back. */
static esp_err_t send_settings(httpd_req_t *req, const char *status){
    enum { PART = 4096 };
    uint32_t rev = 0;
    Work w;
    char head[96], tail[400];
    int n;
    esp_err_t e = ESP_OK;
    if (!work_take(&w, PART)) return error(req, "503 Service Unavailable", "busy, try again");
    n = fw_store_settings_copy(w.b, PART, &rev);
    if (n < 0) { work_give(&w, PART); return error(req, "500 Internal Server Error", "settings too large"); }
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    snprintf(head, sizeof head, "{\"revision\":%u,\"settings\":", (unsigned)rev);
    if (httpd_resp_send_chunk(req, head, HTTPD_RESP_USE_STRLEN) != ESP_OK ||
        httpd_resp_send_chunk(req, n ? w.b : "null", HTTPD_RESP_USE_STRLEN) != ESP_OK ||
        httpd_resp_send_chunk(req, ",\"aliases\":", HTTPD_RESP_USE_STRLEN) != ESP_OK) e = ESP_FAIL;
    memset(w.b, 0, PART);
    if (e == ESP_OK) {
        if (fw_aliases_json(w.b, PART) < 0) snprintf(w.b, PART, "{\"revision\":0,\"aliases\":[]}");
        if (httpd_resp_send_chunk(req, w.b, HTTPD_RESP_USE_STRLEN) != ESP_OK) e = ESP_FAIL;
    }
    work_give(&w, PART);
    if (e != ESP_OK) return e;
    {   /* 4.2: where the weather comes from, and the vendor's images (weather.h, vendor_images.h) */
        char src[20], stn[8];
        unsigned wx_status = 0, wx_requests = 0, wx_failures = 0;
        FwVendorImagesStatus im;
        fw_weather_status(src, sizeof src, stn, sizeof stn, &wx_status, &wx_requests, &wx_failures);
        fw_vendor_images_status(&im);
        snprintf(tail, sizeof tail, ",\"feed\":%d,"
                 "\"weather\":{\"source\":\"%s\",\"station\":\"%s\",\"status\":%u,\"requests\":%u,\"failures\":%u},"
                 "\"images\":{\"state\":\"%s\",\"installed\":\"%s\",\"available\":\"%s\",\"error\":\"%s\",\"done\":%u,\"total\":%u}}",
                 (int)fw_feed_state(), src, stn, wx_status, wx_requests, wx_failures, im.state, im.installed,
                 im.available, im.error, (unsigned)im.done, (unsigned)im.total);
    }
    if (httpd_resp_send_chunk(req, tail, HTTPD_RESP_USE_STRLEN) != ESP_OK) return ESP_FAIL;
    return httpd_resp_send_chunk(req, NULL, 0);
}

/* Flight stats for the dashboard's Stats tab (ANALYTICS.md). Streamed in
 * 512-byte chunks directly from fw_analytics: zero heap and never contends
 * for the shared block. */
static bool stats_chunk(void *ctx, const char *data, size_t len){
    return httpd_resp_send_chunk((httpd_req_t *)ctx, data, (ssize_t)len) == ESP_OK;
}

static esp_err_t stats_get(httpd_req_t *req){
    if (!gate(req)) return ESP_OK;
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (!fw_stats_stream(stats_chunk, req)) return ESP_FAIL;
    return httpd_resp_send_chunk(req, NULL, 0);
}

/* GET /api/stats/checkpoint: download binary CRC-32 backup of all stats. */
static esp_err_t stats_checkpoint_get(httpd_req_t *req){
    Work w;
    size_t n;
    esp_err_t e;
    if (!gate(req)) return ESP_OK;
    if (!work_take(&w, FW_AN_BLOB_MAX)) return error(req, "503 Service Unavailable", "busy, try again");
    n = fw_stats_checkpoint_save((uint8_t *)w.b, w.cap);
    if (!n) {
        work_give(&w, 0);
        return error(req, "500 Internal Server Error", "could not save backup");
    }
    httpd_resp_set_type(req, "application/octet-stream");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"freebirdwall-stats.fwan\"");
    e = httpd_resp_send(req, w.b, (ssize_t)n);
    work_give(&w, 0);
    return e;
}

/* POST /api/stats/checkpoint: restore binary CRC-32 backup uploaded from browser. */
static esp_err_t stats_checkpoint_post(httpd_req_t *req){
    Work w;
    int got = 0;
    bool ok;
    if (!gate(req)) return ESP_OK;
    if (req->content_len < 16 || req->content_len > FW_AN_BLOB_MAX)
        return error(req, "400 Bad Request", "invalid backup size");
    if (!work_take(&w, FW_AN_BLOB_MAX)) return error(req, "503 Service Unavailable", "busy, try again");
    while (got < (int)req->content_len) {
        int r = httpd_req_recv(req, w.b + got, req->content_len - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (r <= 0) { work_give(&w, 0); return ESP_FAIL; }
        got += r;
    }
    ok = fw_stats_checkpoint_load((const uint8_t *)w.b, (size_t)got);
    work_give(&w, 0);
    if (!ok) return error(req, "400 Bad Request", "invalid or corrupted backup file");
    return reply(req, "200 OK", "{\"ok\":true}");
}

/* POST /api/stats/sync: trigger immediate backup to the configured LAN/NAS URL. */
static esp_err_t stats_sync_post(httpd_req_t *req){
    FwStatsSyncStatus st;
    char out[160];
    if (!gate(req)) return ESP_OK;
    fw_stats_sync_request();
    fw_stats_sync_status(&st);
    if (!st.configured) return error(req, "400 Bad Request", "no backup server URL configured");
    snprintf(out, sizeof out, "{\"configured\":true,\"pending\":%s,\"ok\":%s,\"status\":%d,\"at\":%u}",
             st.pending ? "true" : "false", st.ok ? "true" : "false", st.status, (unsigned)st.last_at);
    return reply(req, "202 Accepted", out);
}

/* GET /api/explore: latest on-demand worldwide airspace snapshot. */
static esp_err_t explore_get(httpd_req_t *req){
    size_t cap = 8192, n;
    Work w;
    esp_err_t e;
    if (!gate(req)) return ESP_OK;
    if (!work_take(&w, cap)) return error(req, "503 Service Unavailable", "busy, try again");
    n = fw_explore_json(w.b, w.cap);
    e = n < w.cap ? reply(req, "200 OK", w.b) : error(req, "500 Internal Server Error", "explore too large");
    work_give(&w, 0);
    return e;
}

/* POST /api/explore: {"lat":40.64,"lon":-73.78,"dist":25} -> queue live adsb.fi lookup. */
static esp_err_t explore_post(httpd_req_t *req){
    char *b;
    cJSON *j;
    const cJSON *lat, *lon, *dist;
    bool ok;
    if (!gate(req)) return ESP_OK;
    if (!(b = body(req))) return ESP_OK;
    j = cJSON_Parse(b);
    free(b);
    lat = cJSON_GetObjectItemCaseSensitive(j, "lat");
    lon = cJSON_GetObjectItemCaseSensitive(j, "lon");
    dist = cJSON_GetObjectItemCaseSensitive(j, "dist");
    if (!cJSON_IsNumber(lat) || !cJSON_IsNumber(lon)) {
        cJSON_Delete(j);
        return error(req, "400 Bad Request", "lat and lon required");
    }
    ok = fw_explore_request(lat->valuedouble, lon->valuedouble, cJSON_IsNumber(dist) ? (int)dist->valuedouble : 25);
    cJSON_Delete(j);
    if (!ok) return error(req, "429 Too Many Requests", "wait a few seconds between explore requests");
    return reply(req, "202 Accepted", "{\"pending\":true}");
}

/* The wall's recent status lines (wall_log.h) for the dashboard's Console:
 * streamed from RTC memory in 512-byte pieces, no heap. */
static esp_err_t log_get(httpd_req_t *req){
    char chunk[512];
    size_t at = 0, n;
    if (!gate(req)) return ESP_OK;
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    while ((n = fw_log_read(at, chunk, sizeof chunk)) > 0) {
        if (httpd_resp_send_chunk(req, chunk, (ssize_t)n) != ESP_OK) return ESP_FAIL;
        at += n;
    }
    return httpd_resp_send_chunk(req, NULL, 0);
}

/* The owned Sync schedule (SYNC.md "Owned Sync"), built in a work buffer. */
static esp_err_t send_sync(httpd_req_t *req){
    Work w;
    size_t n;
    esp_err_t e;
    if (!work_take(&w, 8192)) return error(req, "503 Service Unavailable", "busy, try again");
    n = fw_sync_store_json(w.b, 8192);
    e = n < 8192 ? reply(req, "200 OK", w.b) : error(req, "500 Internal Server Error", "schedule too large");
    work_give(&w, 0);
    return e;
}

static esp_err_t sync_get(httpd_req_t *req){
    if (!gate(req)) return ESP_OK;
    return send_sync(req);
}

/* The whole schedule each time; flash is written only when it changed. */
static esp_err_t sync_put(httpd_req_t *req){
    char *b, why[80], out[160];
    if (!gate(req)) return ESP_OK;
    if (!(b = body(req))) return ESP_OK;
    if (!fw_sync_store_put(b, why, sizeof why)) {
        free(b);
        snprintf(out, sizeof out, "{\"error\":\"%s\"}", why);
        return reply(req, "400 Bad Request", out);
    }
    free(b);
    return send_sync(req);
}

static esp_err_t settings_get(httpd_req_t *req){
    if (!gate(req)) return ESP_OK;
    return send_settings(req, "200 OK");
}

static void now_iso(char *out, size_t cap){
    time_t t = time(NULL);
    struct tm tm;
    if (t < 1700000000) { snprintf(out, cap, "%s", ""); return; }
    gmtime_r(&t, &tm);
    strftime(out, cap, "%Y-%m-%dT%H:%M:%SZ", &tm);
}

static esp_err_t settings_put(httpd_req_t *req){
    char *edit, *cur, *next = NULL, iso[24], out[200], stats_url[100];
    uint32_t rev, have;
    FwSettingsError err;
    int rc;
    esp_err_t e;
    if (!gate(req)) return ESP_OK;
    if (!if_match(req, &rev)) return error(req, "428 Precondition Required", "If-Match revision required");
    if (!(edit = body(req))) return ESP_OK;
    cur = fw_store_settings(&have);
    if (rev != have) { free(edit); free(cur); return error(req, "409 Conflict", "changed elsewhere; reload"); }
    now_iso(iso, sizeof iso);
    rc = fw_settings_apply(cur ? cur : fw_settings_default(), edit, iso, &next, &err);
    free(edit);
    free(cur);
    if (rc == FW_SETTINGS_INVALID) {
        snprintf(out, sizeof out, "{\"error\":\"%s\",\"field\":\"%s\"}", err.why, err.field);
        return reply(req, "400 Bad Request", out);
    }
    if (rc != FW_SETTINGS_OK) return error(req, "400 Bad Request", rc == FW_SETTINGS_TOO_LARGE ? "settings too large" : "stored settings unreadable");
    e = fw_store_save(next, &rev);
    if (e == ESP_OK) fw_feed_stats_url(next, stats_url, sizeof stats_url);
    free(next);
    if (e == ESP_ERR_INVALID_STATE) return error(req, "409 Conflict", "changed elsewhere; reload");
    if (e != ESP_OK) return error(req, "500 Internal Server Error", "not saved");
    fw_stats_set_sync_url(stats_url);       /* now, not on the feed task's next pass: the page asks about it at once */
    fw_feed_settings_changed();
    return send_settings(req, "200 OK");
}

/* Changes made in the FlightWall app (app_settings.h): how the last check
 * went, and whether a full copy is queued. */
static esp_err_t send_app(httpd_req_t *req, const char *status){
    static const char *const RESULT[] = {"never", "ok", "network", "refused", "not_saved"};
    FwAppStatus a;
    char out[192];
    fw_app_settings_status(&a);
    snprintf(out, sizeof out,
             "{\"pending\":%s,\"result\":\"%s\",\"checked\":%u,\"changed_at\":%u,\"changed\":%d,\"status\":%u}",
             a.pending ? "true" : "false", RESULT[a.result <= FW_APP_NOT_SAVED ? a.result : 0], (unsigned)a.checked,
             (unsigned)a.changed_at, a.changed, a.status);
    return reply(req, status, out);
}

static esp_err_t settings_import_get(httpd_req_t *req){
    char q[16];
    if (!gate(req)) return ESP_OK;
    if (httpd_req_get_url_query_str(req, q, sizeof q) == ESP_OK && strstr(q, "check=1")) fw_app_settings_ask();
    return send_app(req, "200 OK");
}

/* Copy everything from the app: queued for the feed task, which asks the
 * vendor for the app's settings; the page watches GET for the result. */
static esp_err_t settings_import(httpd_req_t *req){
    if (!gate(req)) return ESP_OK;
    fw_app_settings_import();
    return send_app(req, "202 Accepted");
}

/* Tracked flights' times from the owner's FlightAware AeroAPI key: whether a
 * key is saved (its last four characters only) and what it has been used for
 * since start. The key itself never leaves the wall. */
static esp_err_t send_tracking(httpd_req_t *req, const char *status){
    char key[FW_AERO_KEY_MAX + 1], out[256];
    FwAeroStatus a;
    bool set = fw_aero_key_load(key, sizeof key);
    size_t n = strlen(key);
    fw_community_aero_status(&a);
    snprintf(out, sizeof out,
             "{\"key_set\":%s,\"key_end\":\"%s\",\"in_use\":%s,\"rejected\":%s,\"flights_calls\":%u,"
             "\"position_calls\":%u,\"last_status\":%u}",
             set ? "true" : "false", set && n >= 4 ? key + n - 4 : "", a.in_use ? "true" : "false",
             a.rejected ? "true" : "false", a.flights_calls, a.position_calls, a.last_status);
    memset(key, 0, sizeof key);
    return reply(req, status, out);
}

static esp_err_t tracking_get(httpd_req_t *req){
    if (!gate(req)) return ESP_OK;
    return send_tracking(req, "200 OK");
}

/* {"aeroapi_key":"..."} saves it, {"aeroapi_key":null} removes it. Flash is
 * written only here, when the owner saves or removes a key. */
static esp_err_t tracking_put(httpd_req_t *req){
    char *b;
    cJSON *j;
    const cJSON *k;
    esp_err_t e;
    if (!gate(req)) return ESP_OK;
    if (!(b = body(req))) return ESP_OK;
    j = cJSON_Parse(b);
    memset(b, 0, strlen(b));
    free(b);
    k = cJSON_GetObjectItemCaseSensitive(j, "aeroapi_key");
    if (!cJSON_IsObject(j) || !(cJSON_IsNull(k) || cJSON_IsString(k))) {
        cJSON_Delete(j);
        return error(req, "400 Bad Request", "send {\"aeroapi_key\": \"...\"} or null");
    }
    e = fw_aero_key_save(cJSON_IsString(k) ? k->valuestring : NULL);
    if (cJSON_IsString(k)) memset(k->valuestring, 0, strlen(k->valuestring));
    cJSON_Delete(j);
    if (e == ESP_ERR_INVALID_ARG) return error(req, "400 Bad Request", "a key is 8 to 64 letters, digits, - or _");
    if (e != ESP_OK) return error(req, "500 Internal Server Error", "not saved");
    fw_feed_settings_changed();                       /* the feed task picks the key up at once */
    return send_tracking(req, "200 OK");
}

/* {"revision":n,"aliases":[...]} */
static esp_err_t aliases_put(httpd_req_t *req){
    char *b, *arr;
    cJSON *j;
    const cJSON *rev, *list;
    uint32_t next = 0;
    int rc;
    if (!gate(req)) return ESP_OK;
    if (!(b = body(req))) return ESP_OK;
    j = cJSON_Parse(b);
    free(b);
    rev = cJSON_GetObjectItemCaseSensitive(j, "revision");
    list = cJSON_GetObjectItemCaseSensitive(j, "aliases");
    if (!cJSON_IsNumber(rev) || !cJSON_IsArray(list) || cJSON_GetArraySize(list) > OA_MAX_ALIASES) {
        cJSON_Delete(j);
        return error(req, "400 Bad Request", "revision and at most 16 aliases required");
    }
    arr = cJSON_PrintUnformatted(list);
    rc = arr ? fw_aliases_save(arr, (uint32_t)rev->valuedouble, &next) : OA_STORAGE;
    cJSON_free(arr);
    cJSON_Delete(j);
    if (rc == OA_STALE) return error(req, "409 Conflict", "changed elsewhere; reload");
    if (rc == OA_INVALID) return error(req, "400 Bad Request", "check each alias: codes are 3 or 4 capital letters, text up to 31 plain characters, no duplicates");
    if (rc != OA_OK) return error(req, "500 Internal Server Error", "not saved");
    fw_feed_settings_changed();
    return send_settings(req, "200 OK");
}

/* ------------------------------------------------------------ the display preview */

/* JSON pieces into a fixed buffer (j->at stops growing once it is full). */
typedef struct { char buf[1024]; size_t at; } Json;
static void put(Json *j, const char *fmt, ...){
    va_list ap;
    int n;
    if (j->at >= sizeof j->buf) return;
    va_start(ap, fmt);
    n = vsnprintf(j->buf + j->at, sizeof j->buf - j->at, fmt, ap);
    va_end(ap);
    j->at = n < 0 ? sizeof j->buf : j->at + (size_t)n;
}
static void put_str(Json *j, const char *k, const char *v){
    if (!v[0]) return;
    put(j, ",\"%s\":\"", k);
    for (; *v && j->at + 8 < sizeof j->buf; ++v) {
        unsigned char c = (unsigned char)*v;
        if (c == '"' || c == '\\') put(j, "\\%c", c);
        else if (c < 0x20) put(j, "\\u%04x", c);
        else j->buf[j->at++] = (char)c;
    }
    put(j, "\"");
}
static void put_num(Json *j, const char *k, double v){ if (!isnan(v) && !isinf(v)) put(j, ",\"%s\":%.6g", k, v); }
static void put_flag(Json *j, const char *k, bool v){ if (v) put(j, ",\"%s\":true", k); }

/* The flights the wall has now, for the dashboard's preview (DASHBOARD.md
 * "Preview"): {"state":n,"tracked":b,"overflow":n,"flights":[{FwFlight's
 * fields by name; empty and unknown ones left out}]}. One flight at a time
 * through a 1 KiB buffer on the stack, sent in pieces: no heap, since the
 * page asks every 20 s while the wall may be in the middle of a TLS request. */
static esp_err_t flights_get(httpd_req_t *req){
    FwFlight f;
    Json j;
    int count = 0, overflow = 0;
    bool tracked = false;
    if (!gate(req)) return ESP_OK;
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    for (int i = 0; ; ++i) {
        bool have = fw_feed_flight(i, &f, &count, &tracked, &overflow);
        j.at = 0;
        if (i == 0) put(&j, "{\"state\":%d,\"tracked\":%s,\"overflow\":%d,\"flights\":[", (int)fw_feed_state(),
                        tracked ? "true" : "false", overflow);
        if (have) {
            char sts[2] = {f.sts, 0};
            put(&j, "%s{\"i\":%d", i ? "," : "", i);
            put_str(&j, "icao", f.icao); put_str(&j, "cs", f.cs); put_str(&j, "reg", f.reg);
            put_num(&j, "alt_b", f.alt_b); put_num(&j, "alt_g", f.alt_g); put_num(&j, "vel", f.vel);
            put_num(&j, "trk", f.trk); put_num(&j, "vr", f.vr); put_flag(&j, "gnd", f.gnd);
            put_str(&j, "sqk", f.sqk);
            put_str(&j, "orig_icao", f.orig_icao); put_str(&j, "orig_iata", f.orig_iata);
            put_str(&j, "dest_icao", f.dest_icao); put_str(&j, "dest_iata", f.dest_iata);
            put_str(&j, "orig", f.orig); put_str(&j, "dest", f.dest);
            put_str(&j, "al_code", f.al_code); put_str(&j, "al_paint", f.al_paint); put_str(&j, "al_op", f.al_op);
            put_str(&j, "al_name", f.al_name);
            put_str(&j, "ac_type", f.ac_type); put_str(&j, "ac_name", f.ac_name); put_str(&j, "ac_class", f.ac_class);
            put_flag(&j, "has_trk", f.has_trk); put_str(&j, "sts", sts);
            if (f.sexp) put(&j, ",\"sexp\":%lld", (long long)f.sexp);
            put_num(&j, "prog", f.prog); put_num(&j, "dist", f.dist);
            put_str(&j, "conf", f.conf); put_str(&j, "dep", f.dep); put_str(&j, "arr", f.arr);
            put_str(&j, "over", f.over); put_str(&j, "tft", f.tft);
            put_flag(&j, "trk_gnd", f.trk_gnd); put_flag(&j, "trk_metrics", f.trk_metrics);
            put(&j, "}");
        } else {
            put(&j, "]}");
        }
        if (j.at >= sizeof j.buf) return httpd_resp_send_chunk(req, NULL, 0);   /* cannot happen: ~600 bytes a flight */
        if (httpd_resp_send_chunk(req, j.buf, (ssize_t)j.at) != ESP_OK) return ESP_FAIL;
        if (!have) break;
    }
    return httpd_resp_send_chunk(req, NULL, 0);
}

/* %XX and + in a query value, in place. */
static void url_decode(char *s){
    char *o = s;
    for (; *s; ++s) {
        if (*s == '+') *o++ = ' ';
        else if (*s == '%' && s[1] && s[2]) {
            char hex[3] = {s[1], s[2], 0};
            *o++ = (char)strtol(hex, NULL, 16);
            s += 2;
        } else *o++ = *s;
    }
    *o = 0;
}

static bool logo_exists(void *ctx, const char *path){ (void)ctx; return fw_assets_exists(path); }

/* GET /api/logo?al=<airline code>&ac=<aircraft class>&t=<ICAO type>: the
 * picture file the wall itself would draw for that flight (LOGOS.md), resolved
 * and read from the asset partition like display.cpp's decode_logo; 404 when
 * there is none, so the wall draws its own silhouette (the preview does too). */
static esp_err_t logo_get(httpd_req_t *req){
    char q[112], al[8] = "", ac[32] = "", t[8] = "", path_buf[FW_LOGO_PATH_MAX];
    const char *path;
    uint8_t *buf;
    esp_err_t r;
    int n;
    if (!gate(req)) return ESP_OK;
    if (httpd_req_get_url_query_str(req, q, sizeof q) == ESP_OK) {
        if (httpd_query_key_value(q, "al", al, sizeof al) != ESP_OK) al[0] = 0;
        if (httpd_query_key_value(q, "ac", ac, sizeof ac) != ESP_OK) ac[0] = 0;
        if (httpd_query_key_value(q, "t", t, sizeof t) != ESP_OK) t[0] = 0;
        url_decode(al);
        url_decode(ac);
        url_decode(t);
    }
    if (!fw_assets_mount_partition()) return error(req, "404 Not Found", "no logos");
    path = fw_logo_resolve_42(al, t, ac, logo_exists, NULL, path_buf, sizeof path_buf);
    if (!path || path[0] == '@') return error(req, "404 Not Found", "no logo");
    n = fw_assets_file_size(path);                  /* most logos are under 1 KB, the largest 2,907 bytes */
    if (n <= 0 || n > 8192) return error(req, "404 Not Found", "no logo");
    if (!(buf = malloc((size_t)n))) return error(req, "503 Service Unavailable", "busy; try again");
    n = fw_assets_read_file(path, buf, (size_t)n);
    if (n <= 0) { free(buf); return error(req, "404 Not Found", "no logo"); }
    httpd_resp_set_type(req, "image/png");
    httpd_resp_set_hdr(req, "Cache-Control", "private, max-age=86400");
    r = httpd_resp_send(req, (const char *)buf, n);
    free(buf);
    return r;
}

/* GET /api/weather: the weather record the wall holds (weather.h), with the
 * feed's keys, for the preview; {} when there is none. */
static esp_err_t weather_get(httpd_req_t *req){
    static const char *const cats[] = {"", "VFR", "MVFR", "IFR", "LIFR"};
    static const char *const conds[] = {"", "clear", "partly_cloudy", "cloudy", "overcast", "fog", "rain", "snow", "thunder"};
    FwWeather w;
    Json j;
    if (!gate(req)) return ESP_OK;
    fw_weather_store_copy(&w);
    j.at = 0;
    put(&j, "{\"v\":1");
    if (fw_weather_valid(&w)) {
        put_str(&j, "stn", w.stn); put_str(&j, "name", w.name); put_str(&j, "raw", w.raw);
        put_str(&j, "cat", cats[w.cat <= 4 ? w.cat : 0]); put_str(&j, "cond", conds[w.cond <= 8 ? w.cond : 0]);
        put(&j, ",\"obs\":%u", (unsigned)w.obs);
        if (w.utc_at) put(&j, ",\"utc_at\":%u", (unsigned)w.utc_at);
        if (w.has_wdir) put(&j, ",\"wdir\":%u", (unsigned)w.wdir);
        if (w.has_wspd) put(&j, ",\"wspd\":%u", (unsigned)w.wspd);
        if (w.has_wgst) put(&j, ",\"wgst\":%u", (unsigned)w.wgst);
        if (w.has_vis) put(&j, ",\"vis_m\":%u", (unsigned)w.vis_m);
        if (w.has_ceil) put(&j, ",\"ceil_ft\":%u", (unsigned)w.ceil_ft);
        if (w.has_temp) put(&j, ",\"temp_c\":%d", w.temp_c);
        if (w.has_utc_off) put(&j, ",\"utc_off\":%d", w.utc_off);
        if (w.has_utc_next) put(&j, ",\"utc_next\":%d", w.utc_next);
        put_flag(&j, "auto", w.is_auto); put_flag(&j, "night", w.night); put_flag(&j, "wvar", w.wvar);
        put_flag(&j, "vis_plus", w.vis_plus);
    }
    put(&j, "}");
    if (j.at >= sizeof j.buf) return error(req, "500 Internal Server Error", "weather too long");
    j.buf[j.at] = 0;
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return reply(req, "200 OK", j.buf);
}

/* The wall's memory now (memory_probe.h), for the dashboard's Device tab. */
static esp_err_t memory_get(httpd_req_t *req){
    FwMemSnapshot m;
    char body[120];
    if (!gate(req)) return ESP_OK;
    fw_mem_snapshot(&m);
    snprintf(body, sizeof body, "{\"free\":%u,\"min_free\":%u,\"largest\":%u}", (unsigned)m.free_internal,
             (unsigned)m.min_free_internal, (unsigned)m.largest_internal);
    return reply(req, "200 OK", body);
}

void fw_dashboard_api_register(httpd_handle_t h){
    static const httpd_uri_t routes[] = {
        {.uri = "/api/session", .method = HTTP_GET, .handler = session_get},
        {.uri = "/api/pair/start", .method = HTTP_POST, .handler = pair_start},
        {.uri = "/api/pair/finish", .method = HTTP_POST, .handler = pair_finish},
        {.uri = "/api/pair/forget", .method = HTTP_POST, .handler = pair_forget},
        {.uri = "/api/factory-reset", .method = HTTP_POST, .handler = factory_reset_post},
        {.uri = "/api/firmware", .method = HTTP_GET, .handler = firmware_get},
        {.uri = "/api/firmware/check", .method = HTTP_POST, .handler = firmware_check},
        {.uri = "/api/firmware/install", .method = HTTP_POST, .handler = firmware_install},
        {.uri = "/api/settings", .method = HTTP_GET, .handler = settings_get},
        {.uri = "/api/settings", .method = HTTP_PUT, .handler = settings_put},
        {.uri = "/api/settings/import", .method = HTTP_POST, .handler = settings_import},
        {.uri = "/api/settings/import", .method = HTTP_GET, .handler = settings_import_get},
        {.uri = "/api/aliases", .method = HTTP_PUT, .handler = aliases_put},
        {.uri = "/api/stats", .method = HTTP_GET, .handler = stats_get},
        {.uri = "/api/stats/checkpoint", .method = HTTP_GET, .handler = stats_checkpoint_get},
        {.uri = "/api/stats/checkpoint", .method = HTTP_POST, .handler = stats_checkpoint_post},
        {.uri = "/api/stats/sync", .method = HTTP_POST, .handler = stats_sync_post},
        {.uri = "/api/explore", .method = HTTP_GET, .handler = explore_get},
        {.uri = "/api/explore", .method = HTTP_POST, .handler = explore_post},
        {.uri = "/api/log", .method = HTTP_GET, .handler = log_get},
        {.uri = "/api/sync", .method = HTTP_GET, .handler = sync_get},
        {.uri = "/api/sync", .method = HTTP_PUT, .handler = sync_put},
        {.uri = "/api/tracking", .method = HTTP_GET, .handler = tracking_get},
        {.uri = "/api/tracking", .method = HTTP_PUT, .handler = tracking_put},
        {.uri = "/api/flights", .method = HTTP_GET, .handler = flights_get},
        {.uri = "/api/logo", .method = HTTP_GET, .handler = logo_get},
        {.uri = "/api/weather", .method = HTTP_GET, .handler = weather_get},
        {.uri = "/api/memory", .method = HTTP_GET, .handler = memory_get},
    };
    for (size_t i = 0; i < sizeof routes / sizeof routes[0]; ++i) httpd_register_uri_handler(h, &routes[i]);
}

bool fw_dashboard_pair_code(char code[7], int *seconds_left){
    FwPair *p = fw_store_pair_lock();
    const char *c = p ? fw_pair_code(p, now_ms(), seconds_left) : NULL;
    if (c) memcpy(code, c, 7);
    fw_store_pair_unlock(false);
    return c != NULL;
}
