/* The stats' backup on a home server must come back after a restart, and must
 * never be replaced by the few counts made since.
 *
 * main/stats.c itself, with a simulated clock, server and shared block. */
#include <time.h>
/* stats.c on the simulated clock. By another name: MinGW defines time() itself. */
static time_t sim_time(time_t *p);
#define time sim_time
#include "../main/stats.c"

static int s_checks, s_failed;
#define CHECK(c) do { ++s_checks; if (!(c)) { ++s_failed; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

/* ------------------------------------------------------------ the wall around it */

static uint32_t s_ms;
int64_t esp_timer_get_time(void){ return (int64_t)s_ms * 1000; }
static time_t sim_time(time_t *p){ time_t v = 1800000000 + (time_t)(s_ms / 1000); if (p) *p = v; return v; }
void fw_mem_report(const char *event, const char *extra){ (void)event; (void)extra; }
void fw_feed_settings_changed(void){}
uint32_t fw_feed_display_copy(FwFeedDisplay *out){ memset(out, 0, sizeof *out); return 1; }
bool fw_local_time(int64_t utc, FwZone zone, FwTime *out){ (void)utc; (void)zone; memset(out, 0, sizeof *out); return true; }

static uint8_t s_block[FW_AN_BLOB_MAX];
static bool s_lent;
const size_t fw_big_bytes = sizeof s_block;
uint8_t *fw_big_take(uint32_t wait_ms){ (void)wait_ms; if (s_lent) return NULL; s_lent = true; return s_block; }
void fw_big_give(void){ s_lent = false; }

/* ------------------------------------------------------------ the server */

static enum { UP, DOWN, CUT_OFF, BROKEN } s_server;
static uint8_t s_saved[FW_AN_BLOB_MAX], s_in[FW_AN_BLOB_MAX + 512], s_out[FW_AN_BLOB_MAX + 1024];
static size_t s_saved_len, s_in_len, s_out_len, s_out_at;
static int s_gets, s_puts, s_connects;
static const char *s_headers = "", *s_new_address;      /* saved in the dashboard while the server answers */

void fw_esp_transport_init(FwEspTransport *t){ memset(t, 0, sizeof *t); }
void fw_esp_transport_close(FwEspTransport *t){ (void)t; }
bool fw_esp_transport_connect(FwEspTransport *t, const char *host, const char *port, uint32_t ms){
    (void)t; (void)host; (void)port; (void)ms;
    ++s_connects;
    s_in_len = s_out_len = s_out_at = 0;
    return s_server != DOWN;
}
int fw_esp_transport_send(void *user, const uint8_t *b, size_t n, uint32_t ms){
    (void)user; (void)ms;
    memcpy(s_in + s_in_len, b, n);
    s_in_len += n;
    return (int)n;
}
static void answer(const char *status, const uint8_t *body, size_t n){
    s_out_len = (size_t)snprintf((char *)s_out, 800, "HTTP/1.0 %s\r\n%scontent-length: %u\r\n\r\n", status, s_headers, (unsigned)n);
    if (n) memcpy(s_out + s_out_len, body, n);
    s_out_len += n;
}
int fw_esp_transport_receive(void *user, uint8_t *b, size_t n, uint32_t ms){
    (void)user; (void)ms;
    if (s_new_address) { const char *a = s_new_address; s_new_address = NULL; fw_stats_set_sync_url(a); }
    if (!s_out_len) {
        if (!memcmp(s_in, "GET /checkpoint ", 16)) {
            ++s_gets;
            if (s_server == BROKEN) answer("500 Oops", NULL, 0);
            else if (s_saved_len) answer("200 OK", s_saved, s_saved_len);
            else answer("404 Not Found", (const uint8_t *)"{}", 2);
            if (s_server == CUT_OFF) s_out_len -= 100;
        } else {
            const char *body = strstr((const char *)s_in, "\r\n\r\n") + 4;
            ++s_puts;
            s_saved_len = s_in_len - (size_t)(body - (const char *)s_in);
            memcpy(s_saved, body, s_saved_len);
            answer("200 OK", (const uint8_t *)"{}", 2);
        }
    }
    if (n > s_out_len - s_out_at) n = s_out_len - s_out_at;
    memcpy(b, s_out + s_out_at, n);
    s_out_at += n;
    return (int)n;
}

/* ------------------------------------------------------------ the scenarios */

static uint32_t sightings(void){ return s_an->total_sightings; }

static void see(int flights){
    static unsigned id;
    for (int i = 0; i < flights; ++i) {
        char hex[8], cs[8];
        snprintf(hex, sizeof hex, "%06x", ++id & 0xffffffu);
        snprintf(cs, sizeof cs, "AAA%u", id % 1000);
        fw_stats_begin();
        fw_stats_flight(hex, cs, "", "AAA");
    }
}

/* A restart: RAM as at power-on, the server keeps what it has. */
static void restart(void){
    free(s_an);
    s_an = NULL;
    memset(s_sync_url, 0, sizeof s_sync_url);
    memset(&s_sync_st, 0, sizeof s_sync_st);
    s_sync_want = s_sync_restored = s_sync_settled = false;
    s_sync_saved_sightings = s_sync_last_ms = 0;
    s_sync_retry_ms = SYNC_RETRY_MS;
    s_server = UP;
    s_lent = false;
    s_ms = 8000;
    s_gets = s_puts = s_connects = 0;
    fw_stats_init();
    fw_stats_set_sync_url("http://server:8090");
}

/* The feed task's passes, ten seconds apart. */
static void run(unsigned seconds){
    for (unsigned i = 0; i < seconds; i += 10) { fw_stats_sync_step(); s_ms += 10000; }
}

int main(void){
    static uint8_t own[FW_AN_BLOB_MAX];
    uint32_t before;
    size_t n;

    restart();                                   /* a new server: 404, and nothing counted to save */
    run(60);
    CHECK(s_gets == 1 && !s_puts && !s_sync_st.pending);

    restart();                                   /* with flights: 404, and the first backup right after it */
    see(40);
    run(10);
    CHECK(s_gets == 1 && !s_puts && s_sync_st.pending);
    run(10);
    CHECK(s_puts == 1 && s_saved_len > 0 && s_sync_st.ok && !s_sync_st.pending);
    run(1800);
    CHECK(s_gets == 1 && s_puts == 1);
    before = sightings();

    restart();                                   /* the block is free */
    run(10);
    CHECK(sightings() == before && s_sync_st.restored && s_sync_st.ok && !s_puts);

    restart();                                   /* the block is lent out while the wall starts */
    s_lent = true;
    run(30);
    CHECK(!s_connects);
    s_lent = false;
    see(2);
    run(10);
    CHECK(sightings() == before && s_gets == 1);
    run(1800);
    CHECK(s_gets == 1 && !s_puts);               /* nothing new to save */

    restart();                                   /* the server starts later than the wall */
    s_server = DOWN;
    see(3);
    run(400);
    CHECK(s_connects == 3 && !s_sync_st.pending); /* at 0, 1 and 3 minutes */
    s_server = UP;
    run(600);
    CHECK(sightings() == before && s_gets == 1 && !s_puts);

    restart();                                   /* away for a day: asked at least every 15 minutes, no more */
    s_server = DOWN;
    run(86400);
    CHECK(s_connects >= 90 && s_connects <= 105);

    restart();                                   /* an answer that says nothing about the checkpoint */
    s_server = CUT_OFF;
    see(3);
    run(20);
    CHECK(s_gets == 1 && sightings() == 3);
    s_server = BROKEN;
    run(100);
    CHECK(s_gets == 2 && sightings() == 3 && !s_puts);
    s_server = UP;
    run(300);
    CHECK(sightings() == before && !s_puts);

    restart();                                   /* "Back up now" before the restore: restore first, then the backup */
    s_server = DOWN;
    see(3);
    run(20);
    fw_stats_sync_request();
    run(10);
    CHECK(s_connects == 2 && !s_sync_st.pending); /* tried at once, and the dashboard hears that it failed */
    s_server = UP;
    fw_stats_sync_request();
    run(10);
    CHECK(sightings() == before && !s_puts && s_sync_st.pending);
    run(10);
    CHECK(s_puts == 1 && !s_sync_st.pending && s_sync_st.ok);

    restart();                                   /* "Back up now" while the block is lent out is kept */
    run(10);
    fw_stats_sync_request();
    s_lent = true;
    run(30);
    CHECK(!s_puts && s_sync_st.pending);
    s_lent = false;
    run(10);
    CHECK(s_puts == 1 && !s_sync_st.pending);

    restart();                                   /* a checkpoint from the browser stays, and is what gets saved */
    s_server = DOWN;
    see(7);
    n = fw_stats_checkpoint_save(own, sizeof own);
    run(20);
    CHECK(fw_stats_checkpoint_load(own, n));
    s_server = UP;
    run(100);
    CHECK(!s_gets && sightings() == 7);
    see(1);
    run(900);
    CHECK(s_puts == 1 && sightings() == 8);

    restart();                                   /* another server that never answers: "Backed up" was about the last one */
    run(10);
    see(1);
    run(900);
    CHECK(s_puts == 1 && s_sync_st.ok);
    s_server = DOWN;
    fw_stats_set_sync_url("http://other:8090");
    run(10);
    CHECK(!s_sync_st.ok && !s_sync_st.restored && !s_sync_st.status);
    CHECK(s_sync_st.last_at);                     /* tried: the dashboard says there was no answer */
    fw_stats_sync_request();
    run(10);
    CHECK(!s_sync_st.ok && !s_sync_st.pending);

    /* The wall knows more than the server: the address changed after the
     * server had been away, or backup was off for a while. Its stats stay. */
    for (int off = 0; off < 2; ++off) {
        restart();
        run(10);
        if (off) fw_stats_set_sync_url("");
        else s_server = DOWN;
        see(200);
        run(3000);
        before = sightings();
        s_server = UP;
        fw_stats_set_sync_url(off ? "http://server:8090" : "http://new-address:8090");
        s_gets = s_puts = 0;
        run(10);
        CHECK(sightings() == before && s_gets == 1 && s_sync_st.pending && !s_sync_st.restored);
        run(10);
        CHECK(s_puts == 1 && s_sync_st.ok && !s_sync_st.pending);
        restart();                               /* and they are what comes back */
        run(10);
        CHECK(sightings() == before && s_sync_st.restored);
    }

    /* Another address saved while the last one is answering: that answer says
     * nothing about the new one, which is asked for its own stats first. */
    restart();
    see(3);
    s_new_address = "http://other:8090";
    run(10);
    CHECK(s_gets == 1 && !s_sync_settled && !s_sync_st.ok && !s_sync_st.status && !s_sync_st.last_at);
    run(10);
    CHECK(s_gets == 2 && !s_puts && sightings() == before && s_sync_settled && s_sync_st.ok);
    see(1);
    s_new_address = "http://third:8090";
    fw_stats_sync_request();
    run(10);
    CHECK(s_puts == 1 && !s_sync_settled && !s_sync_st.ok);
    run(20);
    CHECK(s_gets == 3 && s_sync_settled && s_sync_st.ok);
    before = sightings();

    s_headers = "Strict-Transport-Security: max-age=15768000; includeSubdomains; preload\r\nX-Content-Type-Options: nosniff\r\n"
                "Content-Security-Policy: default-src 'self'; script-src 'self' 'unsafe-inline'; img-src 'self' data:; frame-ancestors 'none'\r\n"
                "Permissions-Policy: camera=(), microphone=(), geolocation=()\r\nServer: a proxy in front of the server\r\n";
    restart();                                   /* a proxy's many headers, more than fit in any buffer here */
    run(10);
    CHECK(sightings() == before && s_sync_st.restored);
    see(1);
    run(900);
    CHECK(s_puts == 1 && s_sync_st.ok);
    s_headers = "";

    restart();                                   /* a complete checkpoint that does not load: carry on as without one */
    s_saved[20] ^= 0xffu;
    see(5);
    run(1000);
    CHECK(s_gets == 1 && s_puts == 1 && sightings() == 5);

    printf("%s: %d stats backup checks, %d failed\n", s_failed ? "FAIL" : "PASS", s_checks, s_failed);
    return s_failed != 0;
}
