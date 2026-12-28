/* A new flight's logo must be there with its card, not a second or two later.
 *
 * The live screens (main/display.cpp) and the feed task (main/feed.c), both
 * the wall's own code, on a simulated panel, clock, server and shared block.
 * The feed's position lookup for the progress bar holds the block for its TLS
 * right after a new list; the logo has to be decoded before it.
 *   test_logo_ahead <dir with AAA.png .. HHH.png>
 * (made by test_logo_ahead.py, one colour each). Times that are assumed, not
 * measured: the constants below and main()'s connect times. */
#include <ucontext.h>
extern "C" bool fw_assets_mount_partition(void);       /* fw_assets.h has it for the device only */
#include "../main/display.cpp"
#include "app_settings.h"
#include "esp32_transport.h"
#include "explore.h"
#include "position_fix.h"
#include "settings_store.h"
#include "stats.h"
#include "vendor_images.h"
#include "web_update.h"
#include <string>

constexpr uint32_t LookupMs = 5;      /* one file looked up in the assets */
constexpr uint32_t DecodeMs = 100;    /* one logo (FLIGHT-SCREENS.md) */
constexpr uint32_t TlsMs = 1500;      /* one position lookup holds the block */

/* ---------------------------------------------------------------- the clock and the two tasks */

static uint32_t s_ms = 1000, s_wake;
static ucontext_t s_main, s_feed_ctx;
static bool s_on_feed;
static void (*s_task_fn)(void *);

static void feed_entry(){ s_task_fn(nullptr); }

/* Time passes: for the feed task until it is due again, for the screens in
 * 1 ms steps, with the feed task running whenever it is due. */
static void pass(uint32_t ms){
    if (s_on_feed) {
        s_wake = s_ms + ms;
        s_on_feed = false;
        swapcontext(&s_feed_ctx, &s_main);
        return;
    }
    while (ms--) {
        ++s_ms;
        while (s_task_fn && (int32_t)(s_ms - s_wake) >= 0) { s_on_feed = true; swapcontext(&s_main, &s_feed_ctx); }
    }
}

static std::string s_dir;
static uint32_t s_connect_ms;
static bool s_bar;
static int s_list_kind, s_polls, s_shown_flight, s_fixes_done;   /* what the server answers next */
static uint32_t s_store_no = 1;
static std::string s_answer;
static size_t s_answer_at;
static bool s_mine, s_want_flag;
alignas(8) static uint8_t s_block[CONFIG_FW_TLS_ARENA_BYTES];
static const char *const Codes[] = {"AAA", "BBB", "CCC", "DDD", "EEE", "FFF", "GGG", "HHH"};

static void str(std::string &o, const char *s){ o += (char)(0xa0 | std::strlen(s)); o += s; }
static void pair(std::string &o, const char *k, const char *v){ str(o, k); str(o, v); }
static void flight(std::string &o, int k){
    char icao[8], cs[12];
    std::snprintf(icao, sizeof icao, "44000%d", k);
    std::snprintf(cs, sizeof cs, "%s1", Codes[k]);
    o += (char)0x87;
    pair(o, "icao", icao); pair(o, "cs", cs); pair(o, "al_code", Codes[k]); pair(o, "orig_iata", "VIE");
    pair(o, "orig_icao", "LOWW"); pair(o, "dest_iata", "FRA"); pair(o, "dest_icao", "EDDF");
}

/* Kind 0: a quiet sky, then one new flight for two polls, and so on. Kind 1:
 * a flight stays, and every third poll another one comes in front of it. */
static void next_answer(){
    std::string b;
    int n = s_polls++, k = n / 4 % 8, count = s_list_kind ? 2 : n % 4 >= 2;
    b += (char)0x82;
    str(b, "v"); b += (char)1;
    str(b, "f"); b += (char)(0x90 | count);
    if (count > 0) flight(b, k);
    if (count > 1) flight(b, (k + 1) % 8);
    s_shown_flight = count ? k : -1;
    s_answer = "HTTP/1.1 200 OK\r\nContent-Type: application/x-msgpack\r\nContent-Length: " + std::to_string(b.size()) + "\r\n\r\n" + b;
    s_answer_at = 0;
}

extern "C" {
int64_t esp_timer_get_time(void){ return (int64_t)s_ms * 1000; }
time_t time(time_t *p){ time_t v = 1800000000 + s_ms / 1000; if (p) *p = v; return v; }
void vTaskDelay(uint32_t ms){ pass(ms); }
uint32_t ulTaskNotifyTake(int, uint32_t ms){ pass(ms); return 0; }
int xTaskCreate(void (*fn)(void *), const char *, unsigned, void *, unsigned, TaskHandle_t *){
    static char stack[1 << 18];
    s_task_fn = fn;
    s_wake = s_ms;
    getcontext(&s_feed_ctx);
    s_feed_ctx.uc_stack.ss_sp = stack;
    s_feed_ctx.uc_stack.ss_size = sizeof stack;
    makecontext(&s_feed_ctx, feed_entry, 0);
    return pdPASS;
}

const size_t fw_big_bytes = sizeof s_block;
uint8_t *fw_big_take(uint32_t wait){
    for (; s_mine && wait; --wait) pass(1);
    if (s_mine) return nullptr;
    s_mine = true;
    return s_block;
}
void fw_big_give(void){ s_mine = false; }
bool fw_big_busy(void){ return s_mine; }
void fw_big_want(bool w){ s_want_flag = w; }
bool fw_big_wanted(void){ return s_want_flag; }

/* As fw_https_get takes the block (https_get.h). */
int fw_position_fix(const char *, double *lat, double *lon, bool *ground, unsigned *status){
    pass(s_connect_ms);
    for (int i = 0; fw_big_wanted() && i < 25; ++i) vTaskDelay(20);
    if (!fw_big_take(3000)) return 6;
    pass(TlsMs);
    fw_big_give();
    ++s_fixes_done;
    *status = 200; *lat = 48.5; *lon = 14.0; *ground = false;
    return 0;
}

void fw_esp_transport_init(FwEspTransport *){}
bool fw_esp_transport_connect(FwEspTransport *, const char *, const char *, uint32_t){ next_answer(); return true; }
void fw_esp_transport_close(FwEspTransport *){}
int fw_esp_transport_send(void *, const uint8_t *, size_t n, uint32_t){ return (int)n; }
int fw_esp_transport_receive(void *, uint8_t *out, size_t n, uint32_t){
    if (!s_answer_at) pass(200 + (uint32_t)s_polls * 7 % 40);      /* so the answer meets the screens' 40 ms at any point */
    size_t left = s_answer.size() - s_answer_at;
    if (left > n) left = n;
    std::memcpy(out, s_answer.data() + s_answer_at, left);
    s_answer_at += left;
    return (int)left;
}

static bool file_path(const char *path, std::string *out){
    *out = s_dir + std::strrchr(path, '/');
    FILE *f = std::fopen(out->c_str(), "rb");
    if (f) std::fclose(f);
    return f != nullptr;
}
bool fw_assets_mount_partition(void){ return true; }
bool fw_assets_held(void){ return false; }
bool fw_assets_exists(const char *path){ std::string p; pass(LookupMs); return file_path(path, &p); }
int fw_assets_read_file(const char *path, uint8_t *buf, size_t cap){
    std::string p;
    if (!file_path(path, &p)) return -1;
    FILE *f = std::fopen(p.c_str(), "rb");
    int n = (int)std::fread(buf, 1, cap, f);
    std::fclose(f);
    pass(DecodeMs);
    return n;
}

char *fw_store_settings(uint32_t *rev){
    *rev = 1;
    return strdup((std::string("{\"display_config\":{\"loading_template\":\"CLOCK\",\"flight_display_speed\":\"slow\","
                               "\"flight_display_seconds\":30,\"layout_template\":\"TECHNICAL\",\"max_flights_behavior\":\"text\"},"
                               "\"request_config\":{\"radius_requests\":[{\"latitude\":48.2,\"longitude\":16.4,\"radius_km\":20}]},"
                               "\"owned_config\":{\"progress_bar\":") + (s_bar ? "true}}" : "false}}")).c_str());
}
uint32_t fw_store_serial(void){ return s_store_no; }
bool fw_wifi_link_wait_online(uint32_t){ return true; }
unsigned fw_wifi_link_connections(void){ return 1; }
void fw_mem_report(const char *, const char *){}
void fw_mem_snapshot(FwMemSnapshot *o){ std::memset(o, 0, sizeof *o); }        /* no room: the feed's extras wait */

/* not used by the live screens and this feed */
bool fw_web_update_step(void){ return false; }
void fw_app_settings_init(void){}
void fw_app_settings_hash(const char *){}
bool fw_app_settings_step(const char *, bool, bool, unsigned){ return false; }
void fw_weather_store_init(void){}
void fw_weather_store_vendor(const FwWeather *, bool){}
uint32_t fw_weather_store_copy(FwWeather *w){ std::memset(w, 0, sizeof *w); return 1; }
void fw_weather_step(const FwWeatherWant *){}
void fw_vendor_images_step(bool){}
void fw_explore_step(void){}
void fw_stats_set_area(double, double, double){}
void fw_stats_set_bounds(double, double, double, double){}
void fw_stats_set_sync_url(const char *){}
bool fw_stats_begin(void){ return false; }
void fw_stats_flight_ex(const char *, const char *, const char *, const char *, const char *, const char *, const char *, bool, double, double){}
void fw_stats_position(const char *, const char *, const char *, double, double){}
void fw_stats_covered(void){}
void fw_stats_sync_step(void){}
bool fw_community_configure(const char *, FwCommunityInfo *){ return false; }
uint32_t fw_community_step(FwFeedFrame *, bool *){ return 1000; }
bool fw_community_live(const char *, FwFlight *){ return false; }
bool fw_aliases_lookup(void *, const char *, const char *, char *, size_t){ return false; }
bool fw_dashboard_pair_code(char *, int *){ return false; }
bool fw_dashboard_url(char *, size_t){ return false; }
bool fw_games_active(void){ return false; }
bool fw_games_frame(const FwSurface *, uint32_t){ return false; }
bool fw_games_in_rotation(void){ return false; }
FwQrKind fw_games_qr_kind(void){ return FW_QR_PLAY; }
uint32_t fw_games_qr_request(uint32_t){ return 0; }
bool fw_games_url(char *, size_t){ return false; }
bool fw_setup_https(void){ return false; }
const FwSetupInfo *fw_setup_info_get(void){ return nullptr; }
bool fw_setup_message(char *, size_t, char *, size_t){ return false; }
bool fw_sync_store_enabled(void){ return false; }
bool fw_sync_store_list_view(void){ return false; }
bool fw_sync_store_message_view(void){ return false; }
uint32_t fw_sync_store_serial(void){ return 0; }
bool fw_sync_store_show_upcoming(void){ return false; }
bool fw_sync_store_tracking(uint32_t, FwSyncLeg *){ return false; }
void fw_sync_store_view(uint32_t, FwSchedView *){}
void fw_wifi_link_view(FwLinkView *v){ std::memset(v, 0, sizeof *v); }
}

/* ---------------------------------------------------------------- the check */

int main(int argc, char **argv){
    int checks = 0, failed = 0;
    if (argc != 2) return 2;
    s_dir = argv[1];
    HUB75_I2S_CFG cfg(PanelWidth, PanelHeight, ChainLength, Pins, HUB75_I2S_CFG::FM6126A, HUB75_I2S_CFG::TYPE138, false,
                      HUB75_I2S_CFG::HZ_8M, 2, false, 60, 8);
    s_panel = new MatrixPanel_I2S_DMA(cfg);
    const FwSurface surface{s_panel, Width, Height, panel_pixel, panel_fill};
    uint8_t colour[8][3];
    const FwElement &box = fw_layout_mini_default[0];
    for (int k = 0; k < 8; ++k) {                    /* what each logo looks like, from the decoder itself */
        load_logo(logo_key(Codes[k], nullptr, nullptr));
        if (!shown_logo()) { std::printf("FAIL: %s does not decode\n", Codes[k]); return 1; }
        fw_logo_draw(&surface, box.x, box.y, box.w, box.h, shown_logo());
        std::memcpy(colour[k], s_panel->px[20][20], 3);
    }
    fw_feed_start();
    for (int kind = 0; kind < 2; ++kind) for (int bar = 1; bar >= 0; --bar) for (uint32_t connect : {5u, 15u, 30u, 60u, 120u}) {
        int cards = 0, late = 0, fixes = s_fixes_done, last = -1;
        uint32_t worst = 0, card = 0, end = s_ms + 600000;
        bool waiting = false;
        s_list_kind = kind;
        s_bar = bar;
        s_connect_ms = connect;
        ++s_store_no;                                /* the feed reads the settings again */
        while ((int32_t)(s_ms - end) < 0) {
            if (end - s_ms > 580000) fixes = s_fixes_done;   /* a lookup begun under the last settings may still end */
            uint32_t drawn = s_card_at;
            bool now_drawn = false;                  /* card and logo in one go; the step may decode ahead after it */
            live_step(&surface, false);
            const FwRotation &r = s_live_rotation;
            int k = s_live_mode == LiveRotation && r.index < r.count ? r.list[r.index].icao[5] - '0' : -1;
            if (k >= 0 && k != last && s_card_at != drawn) { waiting = now_drawn = true; card = s_card_at; ++cards; }
            if (k < 0 || s_card_at != drawn) last = k;
            if (waiting && k >= 0 && !std::memcmp(s_panel->px[20][20], colour[k], 3)) {
                waiting = false;
                if (!now_drawn) { ++late; if (s_ms - card > worst) worst = s_ms - card; }
            }
            pass(40);
        }
        fixes = s_fixes_done - fixes;
        bool ok = cards >= 10 && !late && !waiting && (bar ? fixes > 0 : !fixes);
        ++checks;
        failed += !ok;
        std::printf("%s %-22s progress bar %-3s connect %3u ms: %2d cards, %2d with the logo late, at most %4u ms (%d lookups)\n",
                    ok ? "ok  " : "FAIL", kind ? "more flights join" : "clock, then a flight", bar ? "on" : "off", (unsigned)connect,
                    cards, late, (unsigned)worst, fixes);
    }
    std::printf("%s: %d logo-timing checks, %d failed\n", failed ? "FAIL" : "PASS", checks, failed);
    return failed != 0;
}
