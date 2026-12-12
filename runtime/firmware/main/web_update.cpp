/* Firmware updates from the website; see web_update.h and UPDATES.md
 * "Updates from the website". */
#include "web_update.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include "flight_data.h"        /* ArduinoJson */
#include "https_get.h"
#include "big_buffer.h"
extern "C" {
#include "owner_sha256.h"
#include "owner_pack.h"
#include "owner_release.h"
}
#include "pages_root.h"         /* ISRG Root X1 + Root YR: mrsco.github.io */
#include "update_key.h"         /* the project's update key, public half */
#include "owner_update.h"
#include "owner_descriptor.h"
#include "settings_store.h"
#include "feed.h"
#include "memory_probe.h"
#include "cJSON.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "freertos/semphr.h"

using namespace flightwall;

namespace {

constexpr const char *Host = "mrsco.github.io";
constexpr const char *ManifestPath = "/freebirdwall/firmware/latest.json";
constexpr const char *PathPrefix = "/freebirdwall/firmware/";
constexpr uint32_t Piece = 128 * 1024;
constexpr uint32_t FirstCheckMs = 3 * 60000;
constexpr uint32_t EveryMs = 6u * 3600 * 1000;
constexpr uint32_t RetryMs = 30 * 60000;
constexpr uint32_t FailedAgainMs = 24u * 3600 * 1000;   /* an image that failed is tried by itself again a day later */
constexpr int PieceTries = 4;
constexpr uint32_t SlotBytes = 0x2c0000;

struct Manifest {
    char version[33], built[20], path[96], sha256[65];
    uint32_t size, desc_at;
    uint8_t sig[80];
    size_t sig_len;
};

SemaphoreHandle_t s_lock;           /* s_m and s_have, read by the dashboard */
Manifest s_m;
bool s_have;                        /* s_m is a verified manifest */
const char *volatile s_state = "idle";
const char *volatile s_error = "";
volatile bool s_want_check, s_want_install;
volatile uint32_t s_checked, s_done, s_total;
uint32_t s_next_ms;
bool s_scheduled;
char s_failed_sha[65];              /* the image whose install last failed, and when */
uint32_t s_failed_ms;
OwnerPack s_pack;

uint32_t now_ms(){ return (uint32_t)(esp_timer_get_time() / 1000); }

void report(const char *what, const char *detail){
    char extra[160];
    std::snprintf(extra, sizeof extra, "\"what\":\"%s\",\"detail\":\"%.48s\",\"available\":\"%.32s\",\"done\":%u",
                  what, detail, s_have ? s_m.version : "", (unsigned)s_done);
    fw_mem_report("web_update", extra);
}

void lock(){ if (!s_lock) s_lock = xSemaphoreCreateMutex(); if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY); }
void unlock(){ if (s_lock) xSemaphoreGive(s_lock); }

/* "Dec 12 2026" + "12:12:53" -> "2026-12-12T12:12:53": what latest.json's
 * "built" holds (installer/tools/release_update.py), comparable as text. */
void stamp(const char *date, const char *time, char out[20]){
    static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    char mon[4] = {0};
    int day = 0, year = 0, m = 0;
    out[0] = 0;
    if (std::sscanf(date, "%3s %d %d", mon, &day, &year) != 3) return;
    for (int i = 0; i < 12; ++i) if (!std::strncmp(months + 3 * i, mon, 3)) m = i + 1;
    if (!m || year < 2000 || year > 9999 || day < 1 || day > 31 || std::strlen(time) != 8) return;
    char t[48];
    std::snprintf(t, sizeof t, "%04d-%02d-%02dT%s", year, m, day, time);
    std::memcpy(out, t, 19);
    out[19] = 0;
}

void running(char version[33], char built[20]){
    const esp_app_desc_t *d = esp_ota_get_app_description();
    std::snprintf(version, 33, "%s", d->version);
    stamp(d->date, d->time, built);
}

bool newer_locked(){
    char v[33], b[20];
    running(v, b);
    return s_have && b[0] && std::strcmp(s_m.built, b) > 0;
}

bool auto_update_on(){
    uint32_t rev;
    char *doc = fw_store_settings(&rev);
    bool on = true;                                 /* default: on */
    if (doc) {
        cJSON *root = cJSON_Parse(doc);
        cJSON *owned = root ? cJSON_GetObjectItemCaseSensitive(root, "owned_config") : nullptr;
        on = !cJSON_IsFalse(owned ? cJSON_GetObjectItemCaseSensitive(owned, "auto_update") : nullptr);
        cJSON_Delete(root);
        std::free(doc);
    }
    return on;
}

int b64(char c){
    return c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52
         : c == '+' ? 62 : c == '/' ? 63 : -1;
}
size_t base64(const char *in, uint8_t *out, size_t cap){
    uint32_t acc = 0;
    int bits = 0;
    size_t n = 0;
    for (; *in && *in != '='; ++in) {
        int v = b64(*in);
        if (v < 0) return 0;
        acc = acc << 6 | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (n == cap) return 0;
            out[n++] = (uint8_t)(acc >> bits);
        }
    }
    return n;
}

bool hex64(const char *s){
    if (std::strlen(s) != 64) return false;
    for (int i = 0; i < 64; ++i)
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return false;
    return true;
}

bool unhex32(const char *s, uint8_t out[32]){
    for (int i = 0; i < 32; ++i) {
        unsigned v;
        if (std::sscanf(s + 2 * i, "%2x", &v) != 1) return false;
        out[i] = (uint8_t)v;
    }
    return true;
}

/* latest.json's body, bounded, into ArduinoJson (which copies what it keeps). */
struct BodyStream {
    HttpBody *body;
    size_t n = 0;
    bool over = false;
    int read(){
        if (n >= 2048) { over = true; return -1; }
        int c = body->read();
        if (c >= 0) ++n;
        return c;
    }
    size_t readBytes(char *out, size_t len){
        size_t i = 0;
        for (int c; i < len && (c = read()) >= 0; ++i) out[i] = (char)c;
        return i;
    }
};

/* Fetches latest.json and keeps it in s_m only when its signature verifies. */
bool check(){
    DynamicJsonDocument doc(1536);
    unsigned status;
    uint32_t retry;
    bool parsed = false;
    s_state = "checking";
    s_error = "";
    int stage = fw_https_get(Host, ManifestPath, nullptr, reinterpret_cast<const uint8_t *>(owner_pages_roots),
                             sizeof owner_pages_roots, &status, &retry, [&](HttpBody &b){
        if (b.status() != 200) { while (b.read() >= 0) {} return true; }
        BodyStream in{&b};
        parsed = !deserializeJson(doc, in) && !in.over;
        while (b.read() >= 0) {}
        return true;
    });
    if (stage || status != 200) { s_error = "could not reach the website"; return false; }
    if (!parsed) { s_error = "the update list is unreadable"; return false; }

    Manifest *m = static_cast<Manifest *>(std::calloc(1, sizeof(Manifest)));
    if (!m) { s_error = "out of memory"; return false; }
    std::snprintf(m->version, sizeof m->version, "%s", doc["version"] | "");
    std::snprintf(m->built, sizeof m->built, "%s", doc["built"] | "");
    std::snprintf(m->path, sizeof m->path, "%s", doc["path"] | "");
    std::snprintf(m->sha256, sizeof m->sha256, "%s", doc["sha256"] | "");
    m->size = doc["size"] | 0u;
    m->desc_at = doc["desc_at"] | 0u;
    m->sig_len = base64(doc["sig"] | "", m->sig, sizeof m->sig);
    const char *project = doc["project"] | "";
    int v = doc["v"] | 0;
    bool ok = false;
    if (v != 1 || std::strcmp(project, "freebirdwall")) s_error = "the update list is not for this firmware";
    else if (!m->version[0] || std::strlen(m->built) != 19 || !hex64(m->sha256) || !m->sig_len ||
             m->size < 1024 || m->size > SlotBytes || m->desc_at + 44 + 33 > m->size ||
             std::strncmp(m->path, PathPrefix, std::strlen(PathPrefix)) || std::strchr(m->path, ' '))
        s_error = "the update list is incomplete";
    else {
        /* exactly the text release_update.py signs (shared/owner_release.c) */
        char text[320];
        uint8_t digest[32];
        size_t n = owner_release_text(text, sizeof text, m->version, m->built, m->size, m->sha256, m->desc_at, m->path);
        OwnerSha256 h;
        owner_sha256_init(&h);
        owner_sha256_update(&h, text, n);
        owner_sha256_final(&h, digest);
        uint8_t *arena = n ? fw_big_take(5000) : nullptr;
        if (!n) s_error = "the update list is incomplete";
        else if (!arena) s_error = "busy; try again";
        else {
            vTaskDelay(1);
            ok = fw_tls_ecdsa_p256_verify(arena, fw_big_bytes, fw_update_public_key, sizeof fw_update_public_key,
                                          digest, m->sig, m->sig_len);
            fw_big_give();
            vTaskDelay(1);
            if (!ok) s_error = "the update is not signed by this project";
        }
    }
    if (ok) {
        lock();
        s_m = *m;
        s_have = true;
        unlock();
        s_checked = (uint32_t)std::time(nullptr);
    }
    std::free(m);
    report(ok ? "checked" : "check_failed", ok ? s_m.built : s_error);
    return ok;
}

int write_out(void *, const unsigned char *bytes, size_t n){
    return fw_owner_update_local_write(bytes, n) ? 0 : 1;
}

/* One range, from where the packer is, fed through it into the slot. */
bool piece(int *pack_rc){
    uint32_t from = s_pack.at, to = s_m.size - from < Piece ? s_m.size : from + Piece;
    char range[48];
    unsigned status;
    uint32_t retry;
    std::snprintf(range, sizeof range, "Range: bytes=%u-%u\r\n", (unsigned)from, (unsigned)(to - 1));
    int stage = fw_https_get(Host, s_m.path, range, reinterpret_cast<const uint8_t *>(owner_pages_roots),
                             sizeof owner_pages_roots, &status, &retry, [&](HttpBody &b){
        if (b.status() != 206) { while (b.read() >= 0) {} return true; }
        uint8_t buf[512];
        size_t fill = 0;
        for (int c; *pack_rc == OP_OK && (c = b.read()) >= 0;) {
            if (s_pack.at + fill >= to) { *pack_rc = OP_INVALID; break; }    /* more than asked for */
            buf[fill++] = (uint8_t)c;
            if (fill == sizeof buf) { *pack_rc = owner_pack_feed(&s_pack, buf, fill, write_out, nullptr); fill = 0; }
        }
        if (fill && *pack_rc == OP_OK) *pack_rc = owner_pack_feed(&s_pack, buf, fill, write_out, nullptr);
        s_done = s_pack.at;
        return true;
    });
    return !stage && status == 206 && *pack_rc == OP_OK && s_pack.at == to;
}

void install_failed(const char *why){
    s_error = why;
    s_state = "failed";
    std::snprintf(s_failed_sha, sizeof s_failed_sha, "%s", s_m.sha256);
    s_failed_ms = now_ms();
    report("install_failed", why);
}

/* Downloads, packs, checks and installs s_m; on success the wall restarts. */
void install(){
    uint8_t key[32], any = 0, raw[32], packed[32], want[32];
    int rc = OP_OK;
    if (!s_have || !unhex32(s_m.sha256, want)) { install_failed("check for updates first"); return; }
    fw_owner_descriptor_key(key);
    for (uint8_t b : key) any |= b;
    if (!any) { install_failed("this firmware has no update key: update it once with the USB installer"); return; }
    if (!fw_owner_update_local_begin(s_m.size)) {
        std::memset(key, 0, sizeof key);
        install_failed("the wall is busy, or its last update is not kept yet; try again in a few minutes");
        return;
    }
    rc = owner_pack_start(&s_pack, s_m.size, s_m.desc_at, key);
    std::memset(key, 0, sizeof key);
    s_state = "downloading";
    s_error = "";
    s_done = 0;
    s_total = s_m.size;
    report("download_start", s_m.version);
    for (int tries = 0; rc == OP_OK && s_pack.at < s_m.size;) {
        uint32_t before = s_pack.at;
        if (piece(&rc)) { tries = 0; continue; }
        if (rc != OP_OK) break;
        if (s_pack.at == before && ++tries >= PieceTries) break;
        vTaskDelay(pdMS_TO_TICKS(3000));
    }
    if (rc == OP_OK && s_pack.at == s_m.size) rc = owner_pack_finish(&s_pack, write_out, nullptr, raw, packed);
    else if (rc == OP_OK) rc = OP_STATE;
    if (rc != OP_OK) {
        fw_owner_update_local_abort();
        install_failed(rc == OP_DESCRIPTOR ? "the image is not a FreeBirdWall build"
                       : rc == OP_OUT ? "writing the image failed" : "the download kept failing");
        return;
    }
    if (std::memcmp(raw, want, 32)) {
        fw_owner_update_local_abort();
        install_failed("the download does not match the signed image");
        return;
    }
    s_state = "installing";
    report("installing", s_m.version);
    if (!fw_owner_update_local_finish(packed)) { install_failed("the new firmware did not verify"); return; }
    report("restarting", s_m.version);   /* the wall restarts in 0.3 s */
}

bool recently_failed(){
    return s_failed_sha[0] && !std::strcmp(s_failed_sha, s_m.sha256) && now_ms() - s_failed_ms < FailedAgainMs;
}

} // namespace

extern "C" bool fw_web_update_step(void){
    uint32_t now = now_ms();
    if (!s_scheduled) { s_next_ms = now + FirstCheckMs; s_scheduled = true; }
    if (std::time(nullptr) < 1700000000) return false;                 /* TLS needs the clock */
    if (s_want_install) {
        s_want_install = false;
        install();
        return true;
    }
    if (!s_want_check && (int32_t)(now - s_next_ms) < 0) return false;
    bool asked = s_want_check;
    s_want_check = false;
    bool ok = check();
    s_next_ms = now_ms() + (ok ? EveryMs : RetryMs);
    if (ok) {
        lock();
        bool newer = newer_locked();
        unlock();
        s_state = "idle";
        if (newer && !asked && auto_update_on() && !recently_failed()) install();
    } else {
        s_state = "failed";
    }
    return true;
}

extern "C" bool fw_web_update_check(void){
    const char *st = s_state;
    if (!std::strcmp(st, "downloading") || !std::strcmp(st, "installing")) return false;
    s_want_check = true;
    fw_feed_settings_changed();          /* wakes the feed task */
    return true;
}

extern "C" bool fw_web_update_install(void){
    const char *st = s_state;
    bool newer;
    if (!std::strcmp(st, "downloading") || !std::strcmp(st, "installing") || fw_owner_update_busy()) return false;
    lock();
    newer = newer_locked();
    unlock();
    if (!newer) return false;
    s_failed_sha[0] = 0;                 /* asked for: try even an image that failed before */
    s_want_install = true;
    fw_feed_settings_changed();
    return true;
}

extern "C" void fw_web_update_status(FwWebUpdateStatus *out){
    std::memset(out, 0, sizeof *out);
    out->state = s_state;
    out->error = s_error;
    running(out->running, out->running_built);
    lock();
    if (s_have) {
        std::snprintf(out->available, sizeof out->available, "%s", s_m.version);
        std::snprintf(out->available_built, sizeof out->available_built, "%s", s_m.built);
    }
    out->newer = newer_locked();
    unlock();
    out->keyed = fw_owner_descriptor_keyed();
    out->checked = s_checked;
    out->done = s_done;
    out->total = s_total;
}
