/* The dashboard's display preview (DASHBOARD.md "Preview"): the wall's own
 * screen code, built for the browser (tools/build_preview.py ->
 * main/preview.wasm), drawing the settings being edited before they are saved.
 *
 * It runs the live screens the way main/display.cpp's live_step does: the
 * flights in rotation, tracked flights page by page, or the loading template
 * when there are none, with the settings parsed by the same fw_feed_display().
 * What the page supplies instead of the board: the time, the settings JSON,
 * the flights (the wall's own, GET /api/flights, or samples), the airport
 * aliases, the logo files (GET /api/logo; none: the owned silhouette, as the
 * wall draws it) and the weather record (GET /api/weather, or a sample).
 * Brightness and sleep are not in the pixels on the board either; the page
 * dims the picture itself.
 *
 * The frame is 128 x 64 RGBA (alpha 255), ready for an ImageData. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "fw_screens.h"
#include "fw_clock.h"
#include "fw_feed.h"
#include "fw_logo.h"
#include "fw_weather.h"
#include "owner_alias.h"

#ifdef __wasm__
#define EXPORT(name) __attribute__((export_name(#name)))
#else
#define EXPORT(name)
#endif

#define W 128
#define H 64

static uint8_t s_fb[W * H * 4];
static int s_changed;

static void put(void *ctx, int x, int y, FwRgb c){
    uint8_t *p = &s_fb[(y * W + x) * 4];
    (void)ctx;
    if (p[0] == c.r && p[1] == c.g && p[2] == c.b) return;
    p[0] = c.r; p[1] = c.g; p[2] = c.b;
    s_changed = 1;
}

static const FwSurface S = {NULL, W, H, put, NULL};

/* ------------------------------------------------------------ memory for the page */

EXPORT(pv_alloc) void *pv_alloc(size_t n){ return malloc(n ? n : 1); }
EXPORT(pv_free) void pv_free(void *p){ free(p); }
EXPORT(pv_frame) const uint8_t *pv_frame(void){ return s_fb; }

/* ------------------------------------------------------------ logos */

/* Decoded logos by airline code, aircraft class and type, as the wall
 * resolves them (the page fetches /api/logo?al=..&ac=..&t=.. for each one
 * asked for; nothing there means the wall draws its silhouette). */
#define LOGOS 8
typedef struct {
    char al[8], ac[24], type[8];
    int state;                 /* 0 asked for, 1 decoded, 2 none */
    uint32_t used;
    FwLogo logo;
} LogoSlot;
static LogoSlot s_logos[LOGOS];
static uint32_t s_logo_clock;
static const FwLogo *s_shown_logo;
static char s_shown_al[8], s_shown_ac[24], s_shown_type[8];
static int s_logo_arrived;

static LogoSlot *logo_slot(const char *al, const char *ac, const char *type, int add){
    LogoSlot *oldest = &s_logos[0];
    for (int i = 0; i < LOGOS; ++i) {
        LogoSlot *l = &s_logos[i];
        if ((l->al[0] || l->type[0] || l->ac[0]) && !strcmp(l->al, al) && !strcmp(l->ac, ac) && !strcmp(l->type, type))
            return l;
        if (l->used < oldest->used) oldest = l;
    }
    if (!add) return NULL;
    memset(oldest, 0, sizeof *oldest - sizeof oldest->logo);
    snprintf(oldest->al, sizeof oldest->al, "%s", al);
    snprintf(oldest->ac, sizeof oldest->ac, "%s", ac);
    snprintf(oldest->type, sizeof oldest->type, "%s", type);
    oldest->used = ++s_logo_clock;
    return oldest;
}

static bool is_shown(const FwFlight *f){
    return !strcmp(s_shown_al, f->al_code) && !strcmp(s_shown_ac, f->ac_class) && !strcmp(s_shown_type, f->ac_type);
}

/* display.cpp load_logo: the logo for the flight about to be drawn. */
static void load_logo(const FwFlight *f){
    LogoSlot *l = logo_slot(f->al_code, f->ac_class, f->ac_type, 1);
    l->used = ++s_logo_clock;
    snprintf(s_shown_al, sizeof s_shown_al, "%s", f->al_code);
    snprintf(s_shown_ac, sizeof s_shown_ac, "%s", f->ac_class);
    snprintf(s_shown_type, sizeof s_shown_type, "%s", f->ac_type);
    s_shown_logo = l->state == 1 ? &l->logo : NULL;
}

/* The i-th logo the screens asked for and the page has not supplied yet, as
 * "AL|class|type", or NULL. */
EXPORT(pv_logo_wanted) const char *pv_logo_wanted(int i){
    static char key[48];
    for (int k = 0; k < LOGOS; ++k) {
        if (!s_logos[k].used || s_logos[k].state) continue;
        if (i-- == 0) {
            snprintf(key, sizeof key, "%s|%s|%s", s_logos[k].al, s_logos[k].ac, s_logos[k].type);
            return key;
        }
    }
    return NULL;
}

/* The picture file for al/ac/type (len 0: the wall has none, so it draws the
 * owned silhouette of the type's family, as fw_logo_resolve_42). */
EXPORT(pv_logo) void pv_logo(const char *al, const char *ac, const char *type, const uint8_t *png, size_t len){
    LogoSlot *l = logo_slot(al, ac, type, 1);
    void *dec;
    const FwElement *box = &fw_layout_mini_default[0];
    l->state = 2;
    if (len && (dec = malloc(fw_logo_decoder_bytes()))) {
        if (fw_logo_decode(dec, png, len, fw_logo_side_for_box(box->w, box->h), &l->logo) == FW_LOGO_OK) l->state = 1;
        free(dec);
    }
    if (l->state != 1) {
        int family = fw_aircraft_family(type);
        if (!family)
            family = !strcmp(ac, "Heli") ? FW_FAMILY_HELI : !strcmp(ac, "Light") ? FW_FAMILY_LIGHT
                   : !strcmp(ac, "Smalljet") ? FW_FAMILY_SMALLJET : FW_FAMILY_DEFAULT;
        if (fw_silhouette(family, fw_logo_side_for_box(box->w, box->h), &l->logo) == FW_LOGO_OK) l->state = 1;
    }
    if (!strcmp(al, s_shown_al) && !strcmp(ac, s_shown_ac) && !strcmp(type, s_shown_type)) {   /* on show: draw it again */
        s_shown_logo = l->state == 1 ? &l->logo : NULL;
        s_logo_arrived = 1;
    }
}

/* ------------------------------------------------------------ aliases */

static OwnerAliasContext s_alias;
static int s_alias_ready;

static int alias_absent(void *u, const char *ns, const char *key, void *buf, size_t *len){
    (void)u; (void)ns; (void)key; (void)buf; (void)len;
    return OA_NOT_FOUND;
}

static int alias_no_write(void *u, const char *ns, const char *key, const void *buf, size_t len){
    (void)u; (void)ns; (void)key; (void)buf; (void)len;
    return OA_STORAGE;                   /* the preview never saves */
}

/* main/aliases.c fw_aliases_lookup */
static bool alias_lookup(void *ctx, const char *token, const char *value, char *out, size_t cap){
    char found[OA_TEXT_CAP];
    (void)ctx;
    if (!s_alias_ready || !value || strlen(value) >= OA_TEXT_CAP) return false;
    if (owner_alias_lookup(&s_alias, token, value, found) != OA_OK) return false;
    snprintf(out, cap, "%s", found);
    return true;
}

static int s_enter = 1;

/* The aliases being edited: [{"kind":"iata","from":"DJT","to":"PBI"},...].
 * An invalid list shows none (the dashboard checks them before saving). */
EXPORT(pv_aliases) void pv_aliases(const char *json){
    static const OwnerAliasOps ops = {NULL, alias_absent, alias_no_write, NULL, NULL};
    static OwnerAliasEntry seed[OA_MAX_ALIASES];
    cJSON *root = cJSON_Parse(json), *a;
    uint32_t n = 0;
    s_alias_ready = 0;
    cJSON_ArrayForEach(a, cJSON_IsArray(root) ? root : NULL) {
        const char *kind = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(a, "kind"));
        const char *from = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(a, "from"));
        const char *to = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(a, "to"));
        if (n >= OA_MAX_ALIASES || !kind || !from || !to) { n = 0; break; }
        memset(&seed[n], 0, sizeof seed[n]);
        seed[n].kind = !strcmp(kind, "name") ? OA_NAME : !strcmp(kind, "iata") ? OA_IATA : !strcmp(kind, "icao") ? OA_ICAO : 0;
        snprintf(seed[n].from, sizeof seed[n].from, "%s", from);
        snprintf(seed[n].to, sizeof seed[n].to, "%s", to);
        ++n;
    }
    cJSON_Delete(root);
    if (n && owner_alias_init(&s_alias, &ops, seed, n) == OA_OK) s_alias_ready = 1;
    s_enter = 1;
}

/* ------------------------------------------------------------ settings (display.cpp live_settings) */

static FwFeedDisplay s_disp;
static FwFlightSettings s_st;
static const char *s_anchors[8];
static FwFrame s_frame;
static FwRotation s_rot;
static FwClockConfig s_clock;
static FwClockFrame s_clock_prev;

static uint8_t dst_rule(const char *r){
    return !strcmp(r, "north_america") ? FW_DST_NORTH_AMERICA : !strcmp(r, "europe") ? FW_DST_EUROPE : FW_DST_NONE;
}

/* The whole settings document being edited (display_config, owned_config...). */
EXPORT(pv_settings) void pv_settings(const char *json){
    const FwFeedDisplay *d = &s_disp;
    fw_feed_display(json, &s_disp);
    memset(&s_st, 0, sizeof s_st);
    s_st.units = d->units;
    s_st.title = d->title;
    s_st.mini = true;
    s_st.layout = d->layout;
    for (int i = 0; i < d->anchor_count; ++i) s_anchors[i] = d->anchors[i];
    s_st.anchors = s_anchors;
    s_st.anchor_count = d->anchor_count;
    s_st.alias = alias_lookup;
    s_st.progress = d->progress_bar;
    s_st.flight_number = d->flight_number;          /* 4.2: flight number, formats, slots */
    s_st.alt_format = d->alt_format;
    s_st.vel_format = d->vel_format;
    s_st.vr_format = d->vr_format;
    s_st.trk_format = d->trk_format;
    memcpy(s_st.slots, d->slots, sizeof s_st.slots);
    s_st.airline_first_word = d->airline_first_word;   /* owned: shorter lines */
    s_st.hide_maker = d->hide_maker;
    s_st.trk_degree = d->trk_degree;
    s_frame.border = d->border;
    s_frame.border_percent = d->border_percent;
    s_frame.indicator = false;
    fw_rotation_init(&s_rot, d->max_flights, d->dwell_ms);
    fw_screen_scroll_speed(d->scroll_off ? 0 : d->scroll_px_ms ? d->scroll_px_ms : FW_SCROLL_PX_MS);
    memset(&s_clock, 0, sizeof s_clock);
    s_clock.zone.standard_offset_min = d->utc_offset_min;
    s_clock.zone.dst_rule = dst_rule(d->dst_rule);
    s_clock.large = d->clock_large;
    s_clock.show_date = d->clock_show_date;
    s_clock.is_24h = d->clock_24h;
    s_clock.show_seconds = d->clock_seconds;
    s_clock.day_first = d->clock_day_first;
    s_clock.show_weekday = d->clock_weekday;
    s_clock.locale = d->locale;
    s_clock.extra_count = d->extra_count < FW_CLOCK_MAX_EXTRA_ZONES ? d->extra_count : FW_CLOCK_MAX_EXTRA_ZONES;
    for (int i = 0; i < s_clock.extra_count; ++i) {
        FwExtraZone *x = &s_clock.extra[i];
        snprintf(x->label, sizeof x->label, "%s", d->extra[i].label);
        x->zone.standard_offset_min = d->extra[i].utc_offset_min;
        x->zone.dst_rule = dst_rule(d->extra[i].dst_rule);
    }
    s_enter = 1;
}

/* Brightness and power, which the board applies to the panel, not the pixels:
 * 0 display_enabled, 1 brightness_percent (0 = not given), 2 has_sleep,
 * 3 sleep start, 4 sleep end (minutes after local midnight), 5 sleep percent,
 * 6 local minutes now for a unix time given in pv_step. */
static double s_unix;
EXPORT(pv_power) int pv_power(int what){
    FwTime t;
    switch (what) {
    case 0: return s_disp.display_enabled;
    case 1: return s_disp.brightness_percent;
    case 2: return s_disp.has_sleep;
    case 3: return s_disp.sleep_start_min;
    case 4: return s_disp.sleep_end_min;
    case 5: return s_disp.sleep_percent;
    case 6: return fw_local_time((int64_t)s_unix, s_clock.zone, &t) ? t.hour * 60 + t.min : -1;
    }
    return 0;
}

/* ------------------------------------------------------------ flights */

static FwFeedFrame s_live, s_next;       /* on screen; the page's last list, taken by pv_step */
static int s_fresh;

static void str(char *out, size_t cap, const cJSON *o, const char *key){
    const char *v = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(o, key));
    snprintf(out, cap, "%s", v ? v : "");
}

static double num(const cJSON *o, const char *key){
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsNumber(v) ? v->valuedouble : NAN;
}

static bool flag(const cJSON *o, const char *key){ return cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, key)); }

/* {"flights":[{FwFlight's fields by name}...],"tracked":false,"overflow":0},
 * as GET /api/flights gives them (dashboard_api.c). */
EXPORT(pv_flights) void pv_flights(const char *json){
    cJSON *root = cJSON_Parse(json), *a;
    memset(&s_next, 0, sizeof s_next);
    cJSON_ArrayForEach(a, cJSON_GetObjectItemCaseSensitive(root, "flights")) {
        FwFlight *f = &s_next.flights[s_next.count];
        const char *sts;
        if (s_next.count >= FW_FEED_MAX_FLIGHTS) break;
        fw_flight_init(f);
        str(f->icao, sizeof f->icao, a, "icao"); str(f->cs, sizeof f->cs, a, "cs"); str(f->reg, sizeof f->reg, a, "reg");
        f->alt_b = num(a, "alt_b"); f->alt_g = num(a, "alt_g"); f->vel = num(a, "vel");
        f->trk = num(a, "trk"); f->vr = num(a, "vr"); f->gnd = flag(a, "gnd");
        str(f->sqk, sizeof f->sqk, a, "sqk");
        str(f->orig_icao, sizeof f->orig_icao, a, "orig_icao"); str(f->orig_iata, sizeof f->orig_iata, a, "orig_iata");
        str(f->dest_icao, sizeof f->dest_icao, a, "dest_icao"); str(f->dest_iata, sizeof f->dest_iata, a, "dest_iata");
        str(f->orig, sizeof f->orig, a, "orig"); str(f->dest, sizeof f->dest, a, "dest");
        str(f->al_code, sizeof f->al_code, a, "al_code"); str(f->al_paint, sizeof f->al_paint, a, "al_paint");
        str(f->al_op, sizeof f->al_op, a, "al_op"); str(f->al_name, sizeof f->al_name, a, "al_name");
        str(f->ac_type, sizeof f->ac_type, a, "ac_type"); str(f->ac_name, sizeof f->ac_name, a, "ac_name");
        str(f->ac_class, sizeof f->ac_class, a, "ac_class");
        str(f->fn, sizeof f->fn, a, "fn"); str(f->al_short, sizeof f->al_short, a, "al_short");
        f->has_trk = flag(a, "has_trk");
        sts = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(a, "sts"));
        f->sts = sts && (*sts == 'C' || *sts == 'D') ? *sts : 0;
        f->sexp = (int64_t)(isnan(num(a, "sexp")) ? 0 : num(a, "sexp"));
        f->prog = num(a, "prog"); f->dist = num(a, "dist");
        str(f->conf, sizeof f->conf, a, "conf"); str(f->dep, sizeof f->dep, a, "dep"); str(f->arr, sizeof f->arr, a, "arr");
        str(f->over, sizeof f->over, a, "over"); str(f->tft, sizeof f->tft, a, "tft");
        f->trk_gnd = flag(a, "trk_gnd"); f->trk_metrics = flag(a, "trk_metrics");
        ++s_next.count;
    }
    s_next.tracked = flag(root, "tracked");
    s_next.overflow = (int)(isnan(num(root, "overflow")) ? 0 : num(root, "overflow"));
    cJSON_Delete(root);
    s_fresh = 1;                         /* like a new feed response: the rotation carries on */
}

/* ------------------------------------------------------------ the screens (display.cpp live_step) */

enum { PV_LIVE, PV_EMPTY, PV_CLOCK };
enum LiveMode { LiveNone, LiveRotation, LiveTracked, LiveEmpty, LiveClock };
static int s_want = PV_LIVE, s_mode = LiveNone;
static uint32_t s_now, s_card_at, s_card_turn;
static int s_trk_flight, s_trk_page_i, s_trk_pages_n;
static uint8_t s_trk_pages[FW_TRACK_MAX_PAGES];
static uint32_t s_trk_since;

/* 0 the flights (the loading template when there are none), 1 the loading
 * template, 2 the clock. */
EXPORT(pv_mode) void pv_mode(int m){ s_want = m; s_enter = 1; }

static void card_begin(uint32_t turn){
    if (!turn || turn != s_card_turn) s_card_at = s_now;
    s_card_turn = turn;
}
static void card_scroll(void){ if (fw_screen_scroll_count()) fw_screen_scroll_tick(&S, s_now - s_card_at); }
static void card_lines(FwRotation *r){
    fw_screen_scroll_until(fw_rotation_hold(r, s_card_at, fw_screen_scroll_pass_ms()));
    card_scroll();
}
static bool card_busy(void){
    uint32_t pass = fw_screen_scroll_pass_ms();
    return pass && s_now - s_card_at < pass;
}

static void clock_refresh(void){
    FwClockFrame f;
    fw_clock_frame(&s_clock, (int64_t)s_unix, W, H, &f);
    fw_clock_draw(&S, &f, &s_clock_prev);
}

static void clock_enter(void){
    memset(&s_clock_prev, 0, sizeof s_clock_prev);
    clock_refresh();
}

static int clock_set(void){ return s_unix > 1700000000; }

/* ------------------------------------------------------------ weather (display.cpp weather_screen) */

static FwWeather s_wx;
static int s_wx_given;                   /* the page sent the wall's record */
static uint32_t s_wx_rows[FW_WX_ROWS], s_wx_t0, s_wx_at;
static FwWxFrame s_wx_frame;
static int s_wx_on;
static char s_wx_icon[24];
static uint8_t s_wx_layout, s_wx_nrow;

/* The wall's weather record as GET /api/weather gives it (the feed's keys), or {} for none. */
EXPORT(pv_weather) void pv_weather(const char *json){
    cJSON *root = cJSON_Parse(json), *it;
    fw_weather_init(&s_wx);
    cJSON_ArrayForEach(it, root) {
        if (cJSON_IsString(it)) fw_weather_set_str(&s_wx, it->string, it->valuestring);
        else if (cJSON_IsBool(it)) fw_weather_set_bool(&s_wx, it->string, cJSON_IsTrue(it));
        else if (cJSON_IsNumber(it)) fw_weather_set_num(&s_wx, it->string, it->valuedouble);
    }
    cJSON_Delete(root);
    s_wx_given = fw_weather_valid(&s_wx);
    s_wx_on = 0;
}

/* A sample when the wall has none yet: what a nearby airport might report. */
static void weather_sample(void){
    fw_weather_init(&s_wx);
    fw_weather_set_str(&s_wx, "stn", "KFLL");
    fw_weather_set_str(&s_wx, "name", "Ft Lauderdale");
    fw_weather_set_str(&s_wx, "raw", "KFLL 171753Z 09015G26KT 10SM SCT025 BKN047 27/21 A3011 RMK AO2");
    fw_weather_set_str(&s_wx, "cat", "VFR");
    fw_weather_set_str(&s_wx, "cond", "partly_cloudy");
    fw_weather_set_num(&s_wx, "obs", s_unix - 600);
    fw_weather_set_num(&s_wx, "wdir", 90); fw_weather_set_num(&s_wx, "wspd", 15); fw_weather_set_num(&s_wx, "wgst", 26);
    fw_weather_set_num(&s_wx, "vis_m", 16093); fw_weather_set_bool(&s_wx, "vis_plus", true);
    fw_weather_set_num(&s_wx, "ceil_ft", 4700); fw_weather_set_num(&s_wx, "temp_c", 27);
}

static bool weather_screen_ex(bool enter, bool between);
static bool weather_screen(bool enter){ return weather_screen_ex(enter, false); }
static bool weather_screen_ex(bool enter, bool between){
    FwWeatherSettings ws;
    bool full;
    if (!(between ? s_disp.weather_in_rotation : s_disp.weather_enabled)) { s_wx_on = 0; return false; }
    if (!s_wx_given) weather_sample();
    if (!fw_weather_valid(&s_wx) || fw_weather_age(&s_wx, (int64_t)s_unix) > FW_WX_STALE_S) { s_wx_on = 0; return false; }
    if (s_wx_on && !enter && s_now - s_wx_at < 200) return true;
    s_wx_at = s_now;
    if (!s_wx_on) s_wx_t0 = s_now;
    memset(&ws, 0, sizeof ws);
    ws.layout = s_disp.weather_layout;
    ws.temp_unit = s_disp.temp_unit;
    ws.wind_unit = s_disp.wind_unit;
    ws.vis_unit = s_disp.vis_unit;
    ws.ceil_unit = s_disp.ceil_unit;
    ws.is_24h = s_clock.is_24h;
    ws.show_seconds = s_clock.show_seconds;
    ws.zone = s_clock.zone;
    fw_weather_frame(&s_wx, &ws, (int64_t)s_unix, s_now - s_wx_t0, &s_wx_frame);
    full = enter || !s_wx_on || s_wx_frame.layout != s_wx_layout || s_wx_frame.nrow != s_wx_nrow ||
           strcmp(s_wx_frame.icon, s_wx_icon);
    if (full) {
        fw_clear(&S);
        if (s_wx_frame.icon[0]) fw_weather_icon_draw(&S, 4, 6, s_wx_frame.icon);
        memset(s_wx_rows, 0, sizeof s_wx_rows);
        s_wx_layout = s_wx_frame.layout;
        s_wx_nrow = s_wx_frame.nrow;
        snprintf(s_wx_icon, sizeof s_wx_icon, "%s", s_wx_frame.icon);
    }
    fw_weather_draw_rows(&S, &s_wx_frame, s_wx_rows);
    s_wx_on = 1;
    return true;
}

static void live_empty(bool enter){
    const char *t = s_disp.loading;
    int was = s_wx_on;
    if (!strcmp(t, "CLOCK") && weather_screen(enter)) return;
    s_wx_on = 0;
    if (was) enter = true;
    if (!strcmp(t, "CLOCK") && clock_set()) {
        if (enter) clock_enter(); else clock_refresh();
    } else if (enter) {
        if (!strcmp(t, "BLANK")) fw_clear(&S);
        else fw_screen_message(&S, &s_frame, !strcmp(t, "ELLIPSIS") ? "..." : "No flights...");
    }
}

static void tracked_draw(void){
    const FwFlight *f = &s_live.flights[s_trk_flight];
    if (!is_shown(f)) load_logo(f);
    card_begin(s_trk_since);
    fw_screen_tracked(&S, &s_st, f, s_trk_pages[s_trk_page_i], (int64_t)s_unix, s_shown_logo);
    card_scroll();
    fw_screen_frame(&S, &s_frame);
}

static void tracked_start(int flight){
    const FwFlight *f = &s_live.flights[flight];
    s_trk_flight = flight;
    s_trk_page_i = 0;
    s_trk_pages_n = fw_track_pages(f, f->trk_metrics, s_trk_pages);
    if (!f->over[0]) {                       /* nothing to say under "Flying over": skip it */
        int n = 0;
        for (int i = 0; i < s_trk_pages_n; ++i) if (s_trk_pages[i] != 1) s_trk_pages[n++] = s_trk_pages[i];
        s_trk_pages_n = n;
    }
    if (s_trk_pages_n < 1) { s_trk_pages[0] = 0; s_trk_pages_n = 1; }
    s_trk_since = s_now;
}

static void tracked_tick(void){
    uint32_t page = fw_track_page_ms(s_trk_pages_n, s_live.count), pass = fw_screen_scroll_pass_ms();
    if (s_logo_arrived) { s_logo_arrived = 0; tracked_draw(); return; }
    if (s_now - s_trk_since < (pass > page ? pass : page)) { card_scroll(); return; }
    if (++s_trk_page_i >= s_trk_pages_n) tracked_start((s_trk_flight + 1) % s_live.count);
    else s_trk_since = s_now;
    tracked_draw();
}

/* display.cpp: the clock and the weather between flights */
enum { BreakNone, BreakWeather, BreakClock };
static int s_break;
static uint32_t s_break_at, s_break_last;

static uint32_t break_ms(void){ return s_rot.dwell_ms > 6000 ? s_rot.dwell_ms : 6000; }

static bool break_next(int after){
    if (after < BreakWeather && s_disp.weather_in_rotation && weather_screen_ex(true, true)) {
        s_break = BreakWeather; s_break_at = s_now; return true;
    }
    s_wx_on = 0;
    if (after < BreakClock && s_disp.clock_in_rotation && clock_set()) {
        s_break = BreakClock; s_break_at = s_now; clock_enter(); return true;
    }
    return false;
}

static bool break_tick(void){
    if (s_break == BreakNone) return false;
    if (s_now - s_break_at < break_ms()) {
        if (s_break == BreakWeather ? weather_screen_ex(false, true) : (clock_refresh(), true)) return true;
    }
    if (break_next(s_break)) return true;
    s_break = BreakNone;
    s_break_last = s_now;
    fw_screen_scroll_reset();
    s_rot.since = s_now ? s_now : 1;
    s_rot.dirty = true;
    s_shown_al[0] = 0;
    return false;
}

static void rotation_tick(bool redraw_anyway){
    const FwFlight *f;
    int more;
    bool redraw;
    FwShow show;
    if (break_tick()) return;
    show = fw_rotation_tick(&s_rot, s_now, &f, &more, &redraw);
    {
        int slots = s_rot.count < s_rot.cap ? s_rot.count : s_rot.cap;
        uint32_t cycle = (uint32_t)(slots > 0 ? slots : 1) * s_rot.dwell_ms;
        if (cycle < 20000) cycle = 20000;
        if ((s_disp.clock_in_rotation || s_disp.weather_in_rotation) && show == FW_SHOW_FLIGHT &&
            (int32_t)(s_now - s_break_last) >= (int32_t)cycle &&
            (s_rot.since != s_card_turn || (slots < 2 && !card_busy())) && break_next(BreakNone)) {
            s_rot.dirty = true;
            return;
        }
    }
    if (s_logo_arrived) { s_logo_arrived = 0; redraw_anyway = true; }
    if (!redraw && !redraw_anyway) { card_scroll(); return; }
    s_frame.indicator = s_rot.indicator;
    if (show == FW_SHOW_FLIGHT && !f && redraw_anyway) {   /* keep the card, draw it again (a logo came) */
        for (int i = 0; i < s_live.count; ++i)
            if (!strcmp(s_live.flights[i].icao, s_rot.cur_icao) && !strcmp(s_live.flights[i].cs, s_rot.cur_cs))
                f = &s_live.flights[i];
    }
    if (show == FW_SHOW_FLIGHT && f) {
        if (!is_shown(f)) load_logo(f);
        card_begin(s_rot.since);
        fw_screen_flight(&S, &s_st, f, s_shown_logo);
        card_lines(&s_rot);
        fw_screen_frame(&S, &s_frame);
    } else if (show == FW_SHOW_TOO_MANY) {
        fw_screen_too_many(&S, &s_frame, more);
    }
}

/* Advances the preview to now_ms (any steady milliseconds) at unix time
 * unix_s; returns 1 when the frame changed. */
EXPORT(pv_step) int pv_step(uint32_t now_ms, double unix_s){
    int mode;
    bool enter = s_enter, fresh;
    s_now = now_ms;
    s_unix = unix_s;
    s_changed = 0;
    s_enter = 0;
    fresh = s_fresh && (enter || s_break != BreakNone || (s_mode != LiveRotation && s_mode != LiveTracked) || !card_busy());
    if (fresh) { s_live = s_next; s_fresh = 0; }
    if (enter) {
        fw_screen_scroll_reset();
        s_shown_al[0] = 0;              /* draw the logo afresh */
    }
    mode = s_want == PV_CLOCK ? LiveClock : s_want == PV_EMPTY || !s_live.count ? LiveEmpty
         : s_live.tracked ? LiveTracked : LiveRotation;
    if (mode != s_mode || enter) {
        s_mode = mode;
        s_card_turn = 0;
        s_break = BreakNone;
        s_break_last = s_now;
        if (mode == LiveRotation) {
            fw_rotation_init(&s_rot, s_disp.max_flights, s_disp.dwell_ms);
            fw_rotation_set_list(&s_rot, s_live.flights, s_live.count, s_live.overflow);
            rotation_tick(true);
        } else if (mode == LiveTracked) {
            tracked_start(0);
            tracked_draw();
        } else if (mode == LiveClock) {
            clock_enter();
        } else {
            live_empty(true);
        }
        return s_changed;
    }
    if (mode == LiveRotation) {
        if (fresh) fw_rotation_set_list(&s_rot, s_live.flights, s_live.count, s_live.overflow);
        rotation_tick(false);
    } else if (mode == LiveTracked) {
        if (fresh) {
            if (s_trk_flight >= s_live.count) tracked_start(0);
            tracked_draw();                  /* same page, new numbers */
        }
        tracked_tick();
    }
    else if (mode == LiveClock) clock_refresh();
    else live_empty(false);
    return s_changed;
}
