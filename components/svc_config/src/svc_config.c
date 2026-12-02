/*
 * svc_config.c
 *
 * ChronoLink V4 OS -- configuration service (implementation)
 *
 * See svc_config.h for the schema and the consumer status of each field.
 */

#include "svc_config.h"
#include "esp_log.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <stdio.h>     /* snprintf: composed NVS keys (jamat_*, season_*) */
#include <string.h>

#include "hijri_calendar.h"

static const char *TAG = "svc_config";

#define NVS_NAMESPACE_CONFIG   "config"
#define NVS_KEY_LOCATION_NAME  "loc_name"
#define NVS_KEY_LAT_UDEG       "lat_udeg"   /* int32 microdegrees */
#define NVS_KEY_LON_UDEG       "lon_udeg"
#define NVS_KEY_METHOD         "method"     /* uint8 */
#define NVS_KEY_MADHAB         "madhab"     /* uint8 */
#define NVS_KEY_CUST_FAJR      "cust_f_ang" /* int32 milli-degrees */
#define NVS_KEY_CUST_ISHA      "cust_i_ang" /* int32 milli-degrees */
#define NVS_KEY_ADHAN_MODE     "adhan_mode"
#define NVS_KEY_ADHAN_VOL      "adhan_vol"  /* uint8, 0..100 */
#define NVS_KEY_BRIGHT_MODE    "bright_mode"
#define NVS_KEY_AUTO_BRIGHT    "auto_bright"
#define NVS_KEY_NIGHT_LAMP     "night_lamp"
#define NVS_KEY_LED_MODE       "led_mode"     /* uint8, svc_config_led_mode_t */
#define NVS_KEY_LED_COLOR      "led_color"    /* uint32, 0xRRGGBB */
#define NVS_KEY_LED_BRIGHT     "led_bright"   /* uint8, 0..100 percent */
#define NVS_KEY_LED_CYCLE      "led_cycle"    /* uint8 0/1, palette cycle */
#define NVS_KEY_LED_MAN_ON     "led_man_on"   /* uint16, minutes since midnight */
#define NVS_KEY_LED_MAN_OFF    "led_man_off"  /* uint16, minutes since midnight */
#define NVS_KEY_LED_PAL0       "led_pal0"     /* uint32, 0xRRGGBB, entry 1 */
#define NVS_KEY_LED_PAL1       "led_pal1"     /* uint32, 0xRRGGBB, entry 2 */
#define NVS_KEY_LED_PAL2       "led_pal2"     /* uint32, 0xRRGGBB, entry 3 */
#define NVS_KEY_LED_PAL3       "led_pal3"     /* uint32, 0xRRGGBB, entry 4 */
#define NVS_KEY_LED_CYCLEN     "led_cyc_len"  /* uint32, seconds per full loop */
#define NVS_KEY_HIGH_LAT       "high_lat"
#define NVS_KEY_ZAWAL_BUF      "zawal_buf"
/* Seasonal jamat model (5.1a). Per-prayer, per-season anchors/offsets,
   one shared rounding per prayer. Old iqamah_fajr.. keys stay readable
   for migration and downgrade (never erased). */
#define NVS_KEY_JAMAT_ANCHOR_W  "jamat_anc_w_"    /* + "0".."4" */
#define NVS_KEY_JAMAT_ANCHOR_S  "jamat_anc_s_"    /* + "0".."4" */
#define NVS_KEY_JAMAT_OFF_W     "jamat_off_w_"    /* + "0".."4" */
#define NVS_KEY_JAMAT_OFF_S     "jamat_off_s_"    /* + "0".."4" */
#define NVS_KEY_JAMAT_ROUND     "jamat_rnd_"      /* + "0".."4" */
#define NVS_KEY_SEASON_SUMMER_M "season_sum_m"
#define NVS_KEY_SEASON_SUMMER_D "season_sum_d"
#define NVS_KEY_SEASON_WINTER_M "season_win_m"
#define NVS_KEY_SEASON_WINTER_D "season_win_d"
#define NVS_KEY_HIJRI_OFFSET    "hijri_off"
#define NVS_KEY_HIJRI_METHOD    "hijri_meth"
/* Touch panel orientation (svc_touch). `touch_rot` is 0..3 quarter turns
   clockwise; the mirrors are 0/1. Same namespace as every other setting, so a
   factory reset (which erases it) returns the panel to its native frame. */
#define NVS_KEY_TOUCH_ROT      "touch_rot"   /* uint8, 0..3 */
#define NVS_KEY_TOUCH_MIR_X    "touch_mir_x" /* uint8, 0/1 */
#define NVS_KEY_TOUCH_MIR_Y    "touch_mir_y" /* uint8, 0/1 */
/* LCD backlight level (svc_backlight), 0..100 %. Applied by svc_backlight at
   boot and on every write; see components/svc_backlight. */
#define NVS_KEY_BACKLIGHT_PC   "backlight_pc" /* uint8, 0..100 */
static const char *const k_adhan_offset_keys[SVC_CONFIG_PRAYER_COUNT] = {
    "adhan_off_0",
    "adhan_off_1",
    "adhan_off_2",
    "adhan_off_3",
    "adhan_off_4",
};

static SemaphoreHandle_t s_lock    = NULL;
static bool              s_nvs_open = false;
static nvs_handle_t      s_nvs;
static svc_config_t      s_cache;

static const char *const k_iqamah_keys[SVC_CONFIG_PRAYER_COUNT] = {
    "iqamah_fajr",
    "iqamah_dhuhr",
    "iqamah_asr",
    "iqamah_maghrib",
    "iqamah_isha",
};

/* Quick Setup city presets. See docs/prayer-times-model.md section 5 and
   the enum comment in svc_config.h.

   A preset seeds the fields that are a property of the *region*: location,
   calculation method, high-latitude rule, Asr madhab and the Hijri options.
   It deliberately does NOT set adhan_offset_min[] or jamat[]/season: those
   belong to the mosque, not to the city, and a preset must never silently
   overwrite a published timetable.

   high_lat_rule uses svc_prayer_highlat_t: 0 = AUTO (fall back to
   middle-of-the-night when twilight is absent), 1 = NONE. High-latitude
   cities get AUTO; the low-latitude ones need no rule.

   posix_tz is what svc_config_preset_timezone() hands to svc_time.

   Keep this table in sync with CITY_PRESETS in
   components/svc_http/www/index.html, which mirrors it so the Quick Setup
   dropdown can fill the form before (and without) a round trip. */
typedef struct {
    const char         *name;         /* seeds an empty location_name */
    double              latitude;
    double              longitude;
    const char         *posix_tz;
    svc_config_method_t method;
    svc_config_madhab_t madhab;
    uint8_t             high_lat_rule;
    uint8_t             hijri_method;      /* 0 = Kuwaiti, 1 = Umm al-Qura */
    int8_t              hijri_offset_days;
} city_preset_t;

static const city_preset_t k_city_presets[SVC_CONFIG_PRESET_COUNT] = {
    [SVC_CONFIG_PRESET_HORSHAM_UK] = {
        "Horsham, UK", 51.062, -0.3273, "GMT0BST,M3.5.0/1,M10.5.0",
        SVC_CONFIG_METHOD_MOONSIGHTING, SVC_CONFIG_MADHAB_STANDARD, 0, 0, 0,
    },
    [SVC_CONFIG_PRESET_CRAWLEY_UK] = {
        "Crawley, UK", 51.131, -0.1865, "GMT0BST,M3.5.0/1,M10.5.0",
        SVC_CONFIG_METHOD_MOONSIGHTING, SVC_CONFIG_MADHAB_STANDARD, 0, 0, 0,
    },
    [SVC_CONFIG_PRESET_LONDON_UK] = {
        "London, UK", 51.507, -0.1276, "GMT0BST,M3.5.0/1,M10.5.0",
        SVC_CONFIG_METHOD_MWL, SVC_CONFIG_MADHAB_STANDARD, 0, 0, 0,
    },
    [SVC_CONFIG_PRESET_LAHORE_PK] = {
        "Lahore, Pakistan", 31.520, 74.3587, "PKT-5",
        SVC_CONFIG_METHOD_KARACHI, SVC_CONFIG_MADHAB_HANAFI, 1, 0, 0,
    },
    [SVC_CONFIG_PRESET_BAHAWALPUR_PK] = {
        "Bahawalpur, Pakistan", 29.395, 71.6833, "PKT-5",
        SVC_CONFIG_METHOD_KARACHI, SVC_CONFIG_MADHAB_HANAFI, 1, 0, 0,
    },
    [SVC_CONFIG_PRESET_PENANG_MY] = {
        "Penang, Malaysia", 5.4164, 100.3327, "MYT-8",
        SVC_CONFIG_METHOD_KARACHI, SVC_CONFIG_MADHAB_STANDARD, 1, 0, 0,
    },
    [SVC_CONFIG_PRESET_JEDDAH_SA] = {
        "Jeddah, Saudi Arabia", 21.485, 39.1925, "AST-3",
        SVC_CONFIG_METHOD_UMM_AL_QURA, SVC_CONFIG_MADHAB_STANDARD, 1, 1, 0,
    },
    [SVC_CONFIG_PRESET_TORONTO_CA] = {
        "Toronto, Canada", 43.653, -79.3832, "EST5EDT,M3.2.0,M11.1.0",
        SVC_CONFIG_METHOD_ISNA, SVC_CONFIG_MADHAB_STANDARD, 0, 0, 0,
    },
    [SVC_CONFIG_PRESET_NEW_JERSEY_US] = {
        "New Jersey, USA", 40.058, -74.4057, "EST5EDT,M3.2.0,M11.1.0",
        SVC_CONFIG_METHOD_ISNA, SVC_CONFIG_MADHAB_HANAFI, 0, 0, 0,
    },
};

/* Copy one city preset into the cache. Caller holds the lock, or is still
   single-threaded (set_defaults() from svc_config_start()). */
static void apply_preset_unlocked(svc_config_t *c, svc_config_preset_t preset)
{
    const city_preset_t *p = &k_city_presets[preset];

    c->latitude       = p->latitude;
    c->longitude      = p->longitude;
    c->location_valid = true;

    /* A city name is a placeholder, not a mosque name: only seed it when
       the installer has not chosen one. */
    if (c->location_name[0] == '\0') {
        snprintf(c->location_name, sizeof(c->location_name), "%s", p->name);
    }

    c->method            = p->method;
    c->madhab            = p->madhab;
    c->high_lat_rule     = p->high_lat_rule;
    c->hijri_calc_method = p->hijri_method;
    c->hijri_offset_days = p->hijri_offset_days;

    ESP_LOGI(TAG, "preset %d: %s, tz '%s'",
             (int)preset, p->name, p->posix_tz);
}

/* The POSIX TZ string a preset implies. #132 (R4): svc_time owns the
   TZ (NVS namespace "time" key "tz"); this helper only maps a preset to
   the string svc_http should hand to svc_time_set_timezone_posix() after
   svc_config_apply_preset() runs. Returns NULL for any unrecognized
   preset, so a caller can skip the TZ application.

   POSIX TZ strings use inverted sign: "PKT-5" means UTC+5, no DST. UK
   gets "GMT0BST,M3.5.0/1,M10.5.0" (GMT + British Summer Time, last
   Sunday of March 01:00 -> last Sunday of October). The string lives in
   k_city_presets[] so no preset can carry a location without a zone. */
const char *svc_config_preset_timezone(svc_config_preset_t preset)
{
    if ((unsigned)preset >= (unsigned)SVC_CONFIG_PRESET_COUNT) {
        return NULL;
    }
    return k_city_presets[preset].posix_tz;
}

bool svc_config_round_min_is_valid(uint8_t round_min)
{
    switch (round_min) {
    case 0: case 2: case 5: case 10: case 15: case 20: case 30:
        return true;
    default:
        return false;
    }
}

/* Factory palette + the NVS keys that override it (Phase 3). One definition of
   the default colours -- the four macros in the header -- so the defaults in
   set_defaults(), the load-time validation and svc_led's own seed cannot drift
   apart. The keys are indexed by palette position, so the element order here is
   the cycle order. */
static const uint32_t k_led_palette_default[SVC_CONFIG_LED_PALETTE_COUNT] = {
    SVC_CONFIG_LED_PAL0_DEFAULT,
    SVC_CONFIG_LED_PAL1_DEFAULT,
    SVC_CONFIG_LED_PAL2_DEFAULT,
    SVC_CONFIG_LED_PAL3_DEFAULT,
};

static const char *const k_led_palette_keys[SVC_CONFIG_LED_PALETTE_COUNT] = {
    NVS_KEY_LED_PAL0, NVS_KEY_LED_PAL1, NVS_KEY_LED_PAL2, NVS_KEY_LED_PAL3,
};

/* Factory defaults = the Horsham, UK city preset, so an unconfigured clock
   has a valid location (location_valid) and produces prayer times as soon
   as the RTC is trusted -- no input needed out of the box. The timezone is
   svc_time's own default, which is already the UK POSIX TZ string.

   Everything mosque-specific stays neutral: jamat anchors are DISABLED and
   the adhan margins are 0, because a city preset must not invent
   congregational times. The season dates keep the UK 25 Mar / 25 Oct
   default (they only matter once a jamat anchor is configured) and match
   the initial values of the web form. */
static void set_defaults(svc_config_t *c)
{
    memset(c, 0, sizeof(*c));

    c->custom_fajr_angle = 18.0;
    c->custom_isha_angle = 18.0;
    c->adhan_mode        = SVC_CONFIG_ADHAN_OFF;
    c->adhan_volume      = 70;
    c->brightness_mode   = 0;
    c->zawal_buffer_min  = 10;
    c->auto_brightness   = false;
    c->night_lamp_enable = false;

    /* Night lamp (svc_led): factory default is OFF so a freshly flashed board
       does not light up on its own at 02:00 (design section 3). Brightness
       defaults to 100 %, i.e. the configured colour exactly as stored. */
    c->led_mode           = SVC_CONFIG_LED_MODE_OFF;
    c->led_color          = SVC_CONFIG_LED_COLOR_DEFAULT;
    c->led_brightness     = (uint8_t)SVC_CONFIG_LED_BRIGHTNESS_DEFAULT;
    c->led_cycle_enable   = 0;
    c->led_manual_on_min  = (uint16_t)SVC_CONFIG_LED_MANUAL_ON_MIN_DEFAULT;
    c->led_manual_off_min = (uint16_t)SVC_CONFIG_LED_MANUAL_OFF_MIN_DEFAULT;

    /* Phase 3 palette defaults = the Phase 2 built-in colours, so an upgraded
       board keeps the look it had until the user edits it, and the 1 h loop
       keeps its 3516 ms step. */
    for (int i = 0; i < SVC_CONFIG_LED_PALETTE_COUNT; i++) {
        c->led_palette[i] = k_led_palette_default[i];
    }
    c->led_cycle_period_s = SVC_CONFIG_LED_CYCLE_PERIOD_DEFAULT;

    c->season.summer_start_month = 3;
    c->season.summer_start_day   = 25;
    c->season.winter_start_month = 10;
    c->season.winter_start_day   = 25;

    /* Touch orientation (svc_touch): identity. A fresh board publishes exactly
       the frame the FT6336U reports, so nothing is silently rotated before an
       installer has tuned it on glass (docs/hil.md). */
    c->touch_rotation = 0;
    c->touch_mirror_x = false;
    c->touch_mirror_y = false;

    /* LCD backlight (svc_backlight): full brightness, which is what the panel
       looked like when pdl_board_init() drove the pin high as a plain GPIO. A
       fresh board must not come up dimmed or dark. */
    c->backlight_percent = (uint8_t)SVC_CONFIG_BACKLIGHT_PERCENT_DEFAULT;

    apply_preset_unlocked(c, SVC_CONFIG_PRESET_HORSHAM_UK);
}

/* --------------------------------------------------------------------------
 * Lock helpers
 *
 * Every public function that reads or writes s_cache or s_nvs takes the
 * lock. Setters hold it across both the NVS write and the cache update so
 * a reader never sees a half-applied change.
 * -------------------------------------------------------------------------- */

static bool lock_take(void)
{
    if (!s_lock) return false;
    return xSemaphoreTake(s_lock, pdMS_TO_TICKS(1000)) == pdTRUE;
}

static void lock_give(void)
{
    if (s_lock) xSemaphoreGive(s_lock);
}

/* Persist a single NVS entry. Caller holds the lock. If NVS is not open,
   returns ESP_ERR_NVS_NOT_INITIALIZED without touching anything -- the
   caller has already updated the cache, so RAM state is still valid. */
static esp_err_t persist_u8(const char *key, uint8_t v)
{
    if (!s_nvs_open) return ESP_ERR_NVS_NOT_INITIALIZED;
    esp_err_t err = nvs_set_u8(s_nvs, key, v);
    if (err == ESP_OK) err = nvs_commit(s_nvs);
    return err;
}

static esp_err_t persist_i32(const char *key, int32_t v)
{
    if (!s_nvs_open) return ESP_ERR_NVS_NOT_INITIALIZED;
    esp_err_t err = nvs_set_i32(s_nvs, key, v);
    if (err == ESP_OK) err = nvs_commit(s_nvs);
    return err;
}

static esp_err_t persist_i8(const char *key, int8_t v)
{
    if (!s_nvs_open) return ESP_ERR_NVS_NOT_INITIALIZED;
    esp_err_t err = nvs_set_i8(s_nvs, key, v);
    if (err == ESP_OK) err = nvs_commit(s_nvs);
    return err;
}

static esp_err_t persist_str(const char *key, const char *v)
{
    if (!s_nvs_open) return ESP_ERR_NVS_NOT_INITIALIZED;
    esp_err_t err = nvs_set_str(s_nvs, key, v);
    if (err == ESP_OK) err = nvs_commit(s_nvs);
    return err;
}

/* Erase a single NVS entry. Caller holds the lock. Missing key is
   treated as success (the desired end-state -- the key is gone -- is
   already true). Returns ESP_ERR_NVS_NOT_INITIALIZED if NVS is not
   open, matching persist_u8/i32/str. */
static esp_err_t persist_erase(const char *key)
{
    if (!s_nvs_open) return ESP_ERR_NVS_NOT_INITIALIZED;
    esp_err_t err = nvs_erase_key(s_nvs, key);
    if (err == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (err == ESP_OK) err = nvs_commit(s_nvs);
    return err;
}

/* Load all keys from NVS into s_cache. Called from svc_config_start()
   while it is still single-threaded (no lock exists yet). Non-fatal: a
   missing key keeps its set_defaults() value. A malformed value (e.g.
   wrong length string, or a u8 outside the enum range) is logged and
   the default is kept. */
static void load_from_nvs_unlocked(void)
{
    if (!s_nvs_open) return;

    size_t len = sizeof(s_cache.location_name);
    esp_err_t err = nvs_get_str(s_nvs, NVS_KEY_LOCATION_NAME,
                                s_cache.location_name, &len);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "load '%s' failed: %s",
                 NVS_KEY_LOCATION_NAME, esp_err_to_name(err));
    }

    int32_t lat_udeg = 0, lon_udeg = 0;
    esp_err_t lat_err = nvs_get_i32(s_nvs, NVS_KEY_LAT_UDEG, &lat_udeg);
    esp_err_t lon_err = nvs_get_i32(s_nvs, NVS_KEY_LON_UDEG, &lon_udeg);
    if (lat_err == ESP_OK && lon_err == ESP_OK) {
        s_cache.latitude  = (double)lat_udeg / 1000000.0;
        s_cache.longitude = (double)lon_udeg / 1000000.0;
        s_cache.location_valid = true;
    }
    uint8_t v = 0;
    if (nvs_get_u8(s_nvs, NVS_KEY_METHOD, &v) == ESP_OK
        && v < SVC_CONFIG_METHOD_COUNT) {
        s_cache.method = (svc_config_method_t)v;
    } else if (v >= SVC_CONFIG_METHOD_COUNT) {
        ESP_LOGW(TAG, "stored method %u out of range -- using default", v);
    }

    int32_t cust_ang = 0;
    if (nvs_get_i32(s_nvs, NVS_KEY_CUST_FAJR, &cust_ang) == ESP_OK && cust_ang >= 0 && cust_ang <= 30000) {
        s_cache.custom_fajr_angle = (double)cust_ang / 1000.0;
    }
    if (nvs_get_i32(s_nvs, NVS_KEY_CUST_ISHA, &cust_ang) == ESP_OK && cust_ang >= 0 && cust_ang <= 30000) {
        s_cache.custom_isha_angle = (double)cust_ang / 1000.0;
    }

    v = 0;
    if (nvs_get_u8(s_nvs, NVS_KEY_MADHAB, &v) == ESP_OK
        && v < SVC_CONFIG_MADHAB_COUNT) {
        s_cache.madhab = (svc_config_madhab_t)v;
    } else if (v >= SVC_CONFIG_MADHAB_COUNT) {
        ESP_LOGW(TAG, "stored madhab %u out of range -- using default", v);
    }

    for (int p = 0; p < SVC_CONFIG_PRAYER_COUNT; p++) {
        uint16_t off = 0;
        if (nvs_get_u16(s_nvs, k_iqamah_keys[p], &off) == ESP_OK) {
            s_cache.iqamah_offset_min[p] = off;
            /* Migrate: pre-5.1a offset becomes both seasons' offset
               (anchor ADHAN_PLUS, defaults already set by preset). */
            s_cache.jamat[p].winter.offset_min = off;
            s_cache.jamat[p].summer.offset_min = off;
        }
    }

    /* New 5.1a keys override the preset and override the migration above. */
    for (int p = 0; p < SVC_CONFIG_PRAYER_COUNT; p++) {
        char key[24];
        uint8_t v8 = 0;
        uint16_t v16 = 0;

        /* Each read resets its temporary first: nvs_get_* leaves the
           output untouched on failure, so a stale value would otherwise
           be validated and applied. */
        snprintf(key, sizeof(key), "%s%d", NVS_KEY_JAMAT_ANCHOR_W, p);
        if (nvs_get_u8(s_nvs, key, &v8) == ESP_OK
            && v8 < SVC_CONFIG_JAMAT_ANCHOR_COUNT) {
            s_cache.jamat[p].winter.anchor = v8;
        }
        v8 = 0;
        snprintf(key, sizeof(key), "%s%d", NVS_KEY_JAMAT_ANCHOR_S, p);
        if (nvs_get_u8(s_nvs, key, &v8) == ESP_OK
            && v8 < SVC_CONFIG_JAMAT_ANCHOR_COUNT) {
            s_cache.jamat[p].summer.anchor = v8;
        }
        v16 = 0;
        snprintf(key, sizeof(key), "%s%d", NVS_KEY_JAMAT_OFF_W, p);
        if (nvs_get_u16(s_nvs, key, &v16) == ESP_OK && v16 <= 1440) {
            s_cache.jamat[p].winter.offset_min = v16;
        }
        v16 = 0;
        snprintf(key, sizeof(key), "%s%d", NVS_KEY_JAMAT_OFF_S, p);
        if (nvs_get_u16(s_nvs, key, &v16) == ESP_OK && v16 <= 1440) {
            s_cache.jamat[p].summer.offset_min = v16;
        }
        v8 = 0;
        snprintf(key, sizeof(key), "%s%d", NVS_KEY_JAMAT_ROUND, p);
        if (nvs_get_u8(s_nvs, key, &v8) == ESP_OK
            && svc_config_round_min_is_valid(v8)) {
            s_cache.jamat[p].round_min = v8;
        }
    }

    uint8_t sv = 0;
    if (nvs_get_u8(s_nvs, NVS_KEY_SEASON_SUMMER_M, &sv) == ESP_OK
        && sv >= 1 && sv <= 12) {
        s_cache.season.summer_start_month = sv;
    }
    sv = 0;
    if (nvs_get_u8(s_nvs, NVS_KEY_SEASON_SUMMER_D, &sv) == ESP_OK
        && sv >= 1 && sv <= 31) {
        s_cache.season.summer_start_day = sv;
    }
    sv = 0;
    if (nvs_get_u8(s_nvs, NVS_KEY_SEASON_WINTER_M, &sv) == ESP_OK
        && sv >= 1 && sv <= 12) {
        s_cache.season.winter_start_month = sv;
    }
    sv = 0;
    if (nvs_get_u8(s_nvs, NVS_KEY_SEASON_WINTER_D, &sv) == ESP_OK
        && sv >= 1 && sv <= 31) {
        s_cache.season.winter_start_day = sv;
    }

    /* Refresh legacy mirror from the loaded winter offsets so the
       pre-5.1a GET shape stays coherent. */
    for (int p = 0; p < SVC_CONFIG_PRAYER_COUNT; p++) {
        s_cache.iqamah_offset_min[p] = s_cache.jamat[p].winter.offset_min;
    }

    v = 0;
    if (nvs_get_u8(s_nvs, NVS_KEY_ADHAN_MODE, &v) == ESP_OK
        && v < SVC_CONFIG_ADHAN_MODE_COUNT) {
        s_cache.adhan_mode = (svc_config_adhan_mode_t)v;
    } else if (v >= SVC_CONFIG_ADHAN_MODE_COUNT) {
        ESP_LOGW(TAG, "stored adhan_mode %u out of range -- using default", v);
    }

    v = 0;
    if (nvs_get_u8(s_nvs, NVS_KEY_ADHAN_VOL, &v) == ESP_OK && v <= 100) {
        s_cache.adhan_volume = v;
    } else if (v > 100) {
        ESP_LOGW(TAG, "stored adhan_volume %u out of range -- using default", v);
    }

    v = 0;
    if (nvs_get_u8(s_nvs, NVS_KEY_BRIGHT_MODE, &v) == ESP_OK && v <= 2) {
        s_cache.brightness_mode = v;
    } else if (v > 2) {
        ESP_LOGW(TAG, "stored brightness_mode %u out of range -- using default", v);
    }

    v = 0;
    if (nvs_get_u8(s_nvs, NVS_KEY_HIGH_LAT, &v) == ESP_OK && v <= 4) {
        s_cache.high_lat_rule = v;
    } else if (v > 4) {
        ESP_LOGW(TAG, "stored high_lat_rule %u out of range -- using default", v);
    }

    uint16_t off = 0;
    for (int i = 0; i < SVC_CONFIG_PRAYER_COUNT; i++) {
        if (nvs_get_u16(s_nvs, k_adhan_offset_keys[i], &off) == ESP_OK && off <= 60) {
            s_cache.adhan_offset_min[i] = off;
        }
    }

    off = 0;
    if (nvs_get_u16(s_nvs, NVS_KEY_ZAWAL_BUF, &off) == ESP_OK && off <= 30) {
        s_cache.zawal_buffer_min = off;
    }

    v = 0;
    if (nvs_get_u8(s_nvs, NVS_KEY_AUTO_BRIGHT, &v) == ESP_OK) {
        s_cache.auto_brightness = (v != 0);
    }

    v = 0;
    if (nvs_get_u8(s_nvs, NVS_KEY_NIGHT_LAMP, &v) == ESP_OK) {
        s_cache.night_lamp_enable = (v != 0);
    }

    /* Night lamp (svc_led). Each key is validated on load exactly as the setter
       validates it, so a hand-edited NVS image cannot put the lamp into a mode
       or a window the API would have rejected. */
    v = 0;
    if (nvs_get_u8(s_nvs, NVS_KEY_LED_MODE, &v) == ESP_OK) {
        if (v < SVC_CONFIG_LED_MODE_COUNT) {
            s_cache.led_mode = v;
        } else {
            ESP_LOGW(TAG, "stored led_mode %u out of range -- using OFF", v);
        }
    }

    uint32_t rgb = 0;
    if (nvs_get_u32(s_nvs, NVS_KEY_LED_COLOR, &rgb) == ESP_OK) {
        if (rgb > 0u && rgb <= 0x00FFFFFFu) {
            s_cache.led_color = rgb;
        } else {
            ESP_LOGW(TAG, "stored led_color 0x%06lx out of range -- using default",
                     (unsigned long)rgb);
        }
    }

    v = 0;
    if (nvs_get_u8(s_nvs, NVS_KEY_LED_BRIGHT, &v) == ESP_OK) {
        if (v <= 100u) {
            s_cache.led_brightness = v;
        } else {
            ESP_LOGW(TAG, "stored led_brightness %u out of range -- using %u",
                     v, (unsigned)SVC_CONFIG_LED_BRIGHTNESS_DEFAULT);
        }
    }

    v = 0;
    if (nvs_get_u8(s_nvs, NVS_KEY_LED_CYCLE, &v) == ESP_OK) {
        s_cache.led_cycle_enable = (v != 0) ? 1u : 0u;
    }

    uint16_t led_on = 0, led_off = 0;
    esp_err_t led_on_err  = nvs_get_u16(s_nvs, NVS_KEY_LED_MAN_ON, &led_on);
    esp_err_t led_off_err = nvs_get_u16(s_nvs, NVS_KEY_LED_MAN_OFF, &led_off);
    if (led_on_err == ESP_OK && led_off_err == ESP_OK
        && led_on < 1440u && led_off < 1440u && led_on != led_off) {
        s_cache.led_manual_on_min  = led_on;
        s_cache.led_manual_off_min = led_off;
    } else if (led_on_err == ESP_OK || led_off_err == ESP_OK) {
        ESP_LOGW(TAG, "stored led manual window invalid -- using defaults");
    }

    /* Palette + loop period (Phase 3), validated exactly as the setters do:
       a hand-edited NVS image must not be able to install a black palette entry
       (one invisible segment) or a zero-length loop. A rejected entry keeps its
       factory colour rather than shifting the other three. */
    for (int i = 0; i < SVC_CONFIG_LED_PALETTE_COUNT; i++) {
        uint32_t pal = 0;
        if (nvs_get_u32(s_nvs, k_led_palette_keys[i], &pal) == ESP_OK) {
            if (pal > 0u && pal <= 0x00FFFFFFu) {
                s_cache.led_palette[i] = pal;
            } else {
                ESP_LOGW(TAG, "stored %s 0x%06lx out of range -- using default",
                         k_led_palette_keys[i], (unsigned long)pal);
            }
        }
    }

    uint32_t cycle_len = 0;
    if (nvs_get_u32(s_nvs, NVS_KEY_LED_CYCLEN, &cycle_len) == ESP_OK) {
        if (cycle_len >= SVC_CONFIG_LED_CYCLE_PERIOD_MIN_S
            && cycle_len <= SVC_CONFIG_LED_CYCLE_PERIOD_MAX_S) {
            s_cache.led_cycle_period_s = cycle_len;
        } else {
            ESP_LOGW(TAG, "stored led_cycle_period_s %lu out of range -- using %lu",
                     (unsigned long)cycle_len,
                     (unsigned long)SVC_CONFIG_LED_CYCLE_PERIOD_DEFAULT);
        }
    }

    /* Touch orientation (svc_touch), validated exactly as the setters validate
       it: a hand-edited NVS image must not be able to install a fourth turn
       (which would divide the frame by a dimension that does not exist). A
       rejected rotation keeps the identity mapping rather than a guessed
       quarter turn; the mirrors are plain 0/1 flags, so anything non-zero is
       true, exactly like auto_brightness / night_lamp_enable above. */
    v = 0;
    if (nvs_get_u8(s_nvs, NVS_KEY_TOUCH_ROT, &v) == ESP_OK) {
        if (v <= 3u) {
            s_cache.touch_rotation = v;
        } else {
            ESP_LOGW(TAG, "stored touch_rotation %u out of range -- using 0", v);
        }
    }

    v = 0;
    if (nvs_get_u8(s_nvs, NVS_KEY_TOUCH_MIR_X, &v) == ESP_OK) {
        s_cache.touch_mirror_x = (v != 0);
    }

    v = 0;
    if (nvs_get_u8(s_nvs, NVS_KEY_TOUCH_MIR_Y, &v) == ESP_OK) {
        s_cache.touch_mirror_y = (v != 0);
    }

    /* LCD backlight level (svc_backlight). Validated exactly as the setter
       validates it, so a hand-edited NVS image cannot install a level the API
       would reject (101..255 would otherwise reach the PWM as a lookup). A
       rejected value keeps the factory 100 % instead of guessing. */
    v = 0;
    if (nvs_get_u8(s_nvs, NVS_KEY_BACKLIGHT_PC, &v) == ESP_OK) {
        if (v <= SVC_CONFIG_BACKLIGHT_PERCENT_MAX) {
            s_cache.backlight_percent = v;
        } else {
            ESP_LOGW(TAG, "stored backlight_percent %u out of range -- using %u",
                     v, (unsigned)SVC_CONFIG_BACKLIGHT_PERCENT_DEFAULT);
        }
    }

    // Hijri offset
    int8_t h_off = 0;
    if (nvs_get_i8(s_nvs, NVS_KEY_HIJRI_OFFSET, &h_off) == ESP_OK) {
        if (h_off >= -3 && h_off <= 3) {
            s_cache.hijri_offset_days = h_off;
        } else {
            ESP_LOGW(TAG, "stored hijri_offset_days %d out of range -- using 0", h_off);
        }
    }

    // Hijri method
    uint8_t h_meth = 1;
    if (nvs_get_u8(s_nvs, NVS_KEY_HIJRI_METHOD, &h_meth) == ESP_OK) {
        if (h_meth <= 1) {
            s_cache.hijri_calc_method = h_meth;
        } else {
            ESP_LOGW(TAG, "stored hijri_calc_method %u out of range -- using 1", h_meth);
        }
    }
}

/* --------------------------------------------------------------------------
 * Lifecycle
 * -------------------------------------------------------------------------- */

esp_err_t svc_config_start(void)
{
    if (s_lock != NULL) {
        return ESP_OK;   /* idempotent */
    }

    set_defaults(&s_cache);

    esp_err_t err = nvs_open(NVS_NAMESPACE_CONFIG, NVS_READWRITE, &s_nvs);
    if (err == ESP_OK) {
        s_nvs_open = true;
    } else {
        s_nvs_open = false;
        ESP_LOGW(TAG, "NVS namespace '%s' unavailable (%s) -- using defaults",
                 NVS_NAMESPACE_CONFIG, esp_err_to_name(err));
    }

    load_from_nvs_unlocked();

    /* Create the mutex LAST. Its existence is the "fully initialised"
       flag: any getter/setter reaching here before this line would see
       !s_lock and return ESP_ERR_INVALID_STATE, rather than reading
       half-loaded defaults. */
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) {
        ESP_LOGE(TAG, "Failed to create config mutex");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "started (NVS %s)", s_nvs_open ? "open" : "unavailable");
    return ESP_OK;
}

esp_err_t svc_config_get(svc_config_t *out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    if (!s_lock) return ESP_ERR_INVALID_STATE;

    if (!lock_take()) return ESP_ERR_TIMEOUT;
    *out = s_cache;
    lock_give();
    return ESP_OK;
}

/* --------------------------------------------------------------------------
 * Setters
 *
 * Every setter:
 *   1. Returns ESP_ERR_INVALID_STATE if svc_config_start() has not run.
 *   2. Takes the lock (returns ESP_ERR_TIMEOUT if it cannot).
 *   3. Updates s_cache.
 *   4. Persists to NVS (if NVS is open).
 *   5. Releases the lock.
 *   6. Returns the NVS result; when NVS is unavailable this is
 *      ESP_ERR_NVS_NOT_INITIALIZED even though RAM was updated (see
 *      svc_config.h).
 * -------------------------------------------------------------------------- */

esp_err_t svc_config_set_location_name(const char *name)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;
    if (!name) return ESP_ERR_INVALID_ARG;

    size_t len = strlen(name);
    if (len >= SVC_CONFIG_NAME_MAX) return ESP_ERR_INVALID_ARG;

    if (!lock_take()) return ESP_ERR_TIMEOUT;

    /* len was range-checked above to be < SVC_CONFIG_NAME_MAX, so
       len+1 bytes (including the NUL) always fit. memcpy avoids the
       -Wstringop-truncation warning GCC emits for strncpy even when
       the result is NUL-terminated. */
    memcpy(s_cache.location_name, name, len + 1);

    esp_err_t err = persist_str(NVS_KEY_LOCATION_NAME, s_cache.location_name);
    lock_give();
    return err;
}

esp_err_t svc_config_set_location(double lat, double lon)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;

    /* Range check: lat in [-90, 90], lon in [-180, 180]. No tolerance
       is needed on the upper edge: microdegree quantization rounds
       into range (89.9999999 deg -> 90.000000 deg exactly). */
    /* NaN-safe: "! (lat >= -90 && lat <= 90)" is true for NaN, unlike
       the equivalent negated comparison, so NaN cannot reach the
       double-to-int32 conversion below (which would be UB). */
    if (!(lat >= -90.0 && lat <= 90.0)) return ESP_ERR_INVALID_ARG;
    if (!(lon >= -180.0 && lon <= 180.0)) return ESP_ERR_INVALID_ARG;

    if (!lock_take()) return ESP_ERR_TIMEOUT;

    s_cache.latitude  = lat;
    s_cache.longitude = lon;
    s_cache.location_valid = true;

    /* NVS schema: microdegrees as int32_t. ESP32 is little-endian and
       doesn't need __builtin_bswap -- NVS i32 is host-endian. */
    int32_t lat_udeg = (int32_t)(lat * 1000000.0 + (lat >= 0 ? 0.5 : -0.5));
    int32_t lon_udeg = (int32_t)(lon * 1000000.0 + (lon >= 0 ? 0.5 : -0.5));

    esp_err_t lat_err = persist_i32(NVS_KEY_LAT_UDEG, lat_udeg);
    esp_err_t lon_err = persist_i32(NVS_KEY_LON_UDEG, lon_udeg);
    lock_give();

    /* Return the first non-OK result so callers see a partial write. */
    if (lat_err != ESP_OK) return lat_err;
    return lon_err;
}

esp_err_t svc_config_clear_location(void)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;

    if (!lock_take()) return ESP_ERR_TIMEOUT;

    s_cache.latitude  = 0.0;
    s_cache.longitude = 0.0;
    s_cache.location_valid = false;

    esp_err_t lat_err = persist_erase(NVS_KEY_LAT_UDEG);
    esp_err_t lon_err = persist_erase(NVS_KEY_LON_UDEG);
    lock_give();

    if (lat_err != ESP_OK) return lat_err;
    return lon_err;
}

/* Helper for uint16_t NVS persistence. Required for iqamah offset
   (minutes), which is stored as u16 to allow > 255 min offsets if
   ever needed. */
static esp_err_t persist_u16(const char *key, uint16_t v)
{
    if (!s_nvs_open) return ESP_ERR_NVS_NOT_INITIALIZED;
    esp_err_t err = nvs_set_u16(s_nvs, key, v);
    if (err == ESP_OK) err = nvs_commit(s_nvs);
    return err;
}

/* uint32_t NVS persistence (the night-lamp colour is a 0xRRGGBB value). */
static esp_err_t persist_u32(const char *key, uint32_t v)
{
    if (!s_nvs_open) return ESP_ERR_NVS_NOT_INITIALIZED;
    esp_err_t err = nvs_set_u32(s_nvs, key, v);
    if (err == ESP_OK) err = nvs_commit(s_nvs);
    return err;
}

esp_err_t svc_config_set_method(svc_config_method_t m)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;
    if ((unsigned)m >= (unsigned)SVC_CONFIG_METHOD_COUNT) return ESP_ERR_INVALID_ARG;

    if (!lock_take()) return ESP_ERR_TIMEOUT;

    s_cache.method = m;
    esp_err_t err = persist_u8(NVS_KEY_METHOD, (uint8_t)m);
    lock_give();
    return err;
}

esp_err_t svc_config_set_madhab(svc_config_madhab_t m)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;
    if ((unsigned)m >= (unsigned)SVC_CONFIG_MADHAB_COUNT) return ESP_ERR_INVALID_ARG;

    if (!lock_take()) return ESP_ERR_TIMEOUT;

    s_cache.madhab = m;
    esp_err_t err = persist_u8(NVS_KEY_MADHAB, (uint8_t)m);
    lock_give();
    return err;
}

/* DEPRECATED — preserves pre-5.1a behaviour by writing the same offset
   to both seasons. New code should use svc_config_set_jamat_season(). */
esp_err_t svc_config_set_iqamah_offset(svc_config_prayer_t p, uint16_t minutes)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;
    if ((unsigned)p >= (unsigned)SVC_CONFIG_PRAYER_COUNT) return ESP_ERR_INVALID_ARG;
    if (minutes > 1440) return ESP_ERR_INVALID_ARG;

    if (!lock_take()) return ESP_ERR_TIMEOUT;

    s_cache.iqamah_offset_min[p]       = minutes;
    s_cache.jamat[p].winter.offset_min = minutes;
    s_cache.jamat[p].summer.offset_min = minutes;

    esp_err_t e1 = persist_u16(k_iqamah_keys[p], minutes);
    char key[24];
    snprintf(key, sizeof(key), "%s%d", NVS_KEY_JAMAT_OFF_W, p);
    esp_err_t e2 = persist_u16(key, minutes);
    snprintf(key, sizeof(key), "%s%d", NVS_KEY_JAMAT_OFF_S, p);
    esp_err_t e3 = persist_u16(key, minutes);

    lock_give();
    if (e1 != ESP_OK) return e1;
    if (e2 != ESP_OK) return e2;
    return e3;
}

esp_err_t svc_config_set_adhan_mode(svc_config_adhan_mode_t mode)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;
    if ((unsigned)mode >= (unsigned)SVC_CONFIG_ADHAN_MODE_COUNT)
        return ESP_ERR_INVALID_ARG;

    if (!lock_take()) return ESP_ERR_TIMEOUT;

    s_cache.adhan_mode = mode;
    esp_err_t err = persist_u8(NVS_KEY_ADHAN_MODE, (uint8_t)mode);
    lock_give();
    return err;
}

esp_err_t svc_config_set_adhan_volume(uint8_t volume_0_100)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;
    if (volume_0_100 > 100) return ESP_ERR_INVALID_ARG;

    if (!lock_take()) return ESP_ERR_TIMEOUT;

    s_cache.adhan_volume = volume_0_100;
    esp_err_t err = persist_u8(NVS_KEY_ADHAN_VOL, volume_0_100);
    lock_give();
    return err;
}

esp_err_t svc_config_set_brightness_mode(uint8_t mode)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;
    if (mode > 2) return ESP_ERR_INVALID_ARG;

    if (!lock_take()) return ESP_ERR_TIMEOUT;

    s_cache.brightness_mode = mode;
    esp_err_t err = persist_u8(NVS_KEY_BRIGHT_MODE, mode);
    lock_give();
    return err;
}

esp_err_t svc_config_set_auto_brightness(bool enabled)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;

    if (!lock_take()) return ESP_ERR_TIMEOUT;

    s_cache.auto_brightness = enabled;
    esp_err_t err = persist_u8(NVS_KEY_AUTO_BRIGHT, enabled ? 1 : 0);
    lock_give();
    return err;
}

esp_err_t svc_config_set_night_lamp(bool enabled)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;

    if (!lock_take()) return ESP_ERR_TIMEOUT;

    s_cache.night_lamp_enable = enabled;
    esp_err_t err = persist_u8(NVS_KEY_NIGHT_LAMP, enabled ? 1 : 0);
    lock_give();
    return err;
}

/* --------------------------------------------------------------------------
 * Night lamp (components/svc_led)
 *
 * Storage + validation only: no policy. svc_led reads these and decides when
 * the strip is lit and how the colour is scaled; the UI writes them, so a panel
 * write and a web write take the same path (docs/night-lamp-design.md
 * section 2).
 * -------------------------------------------------------------------------- */

esp_err_t svc_config_set_led_mode(svc_config_led_mode_t mode)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;
    if ((unsigned)mode >= (unsigned)SVC_CONFIG_LED_MODE_COUNT) return ESP_ERR_INVALID_ARG;

    if (!lock_take()) return ESP_ERR_TIMEOUT;

    s_cache.led_mode = (uint8_t)mode;
    esp_err_t err = persist_u8(NVS_KEY_LED_MODE, (uint8_t)mode);
    lock_give();
    return err;
}

esp_err_t svc_config_set_led_color(uint32_t rgb)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;
    /* Black is not a colour: it means OFF, which is led_mode. */
    if (rgb == 0u || rgb > 0x00FFFFFFu) return ESP_ERR_INVALID_ARG;

    if (!lock_take()) return ESP_ERR_TIMEOUT;

    s_cache.led_color = rgb;
    esp_err_t err = persist_u32(NVS_KEY_LED_COLOR, rgb);
    lock_give();
    return err;
}

esp_err_t svc_config_set_led_brightness(uint8_t percent)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;
    /* 0 is legal (a dark lamp) and 100 is a no-op; anything above is a caller
       bug, not a value to clamp into a different setting. */
    if (percent > 100u) return ESP_ERR_INVALID_ARG;

    if (!lock_take()) return ESP_ERR_TIMEOUT;

    s_cache.led_brightness = percent;
    esp_err_t err = persist_u8(NVS_KEY_LED_BRIGHT, percent);
    lock_give();
    return err;
}

esp_err_t svc_config_set_led_cycle(bool enabled)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;

    if (!lock_take()) return ESP_ERR_TIMEOUT;

    s_cache.led_cycle_enable = enabled ? 1u : 0u;
    esp_err_t err = persist_u8(NVS_KEY_LED_CYCLE, enabled ? 1 : 0);
    lock_give();
    return err;
}

esp_err_t svc_config_set_led_manual_window(uint16_t on_min, uint16_t off_min)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;
    /* Equal values would mean an empty window or a 24 h one: reject rather than
       guess which the caller meant. */
    if (on_min >= 1440u || off_min >= 1440u || on_min == off_min) return ESP_ERR_INVALID_ARG;

    if (!lock_take()) return ESP_ERR_TIMEOUT;

    s_cache.led_manual_on_min  = on_min;
    s_cache.led_manual_off_min = off_min;

    esp_err_t on_err  = persist_u16(NVS_KEY_LED_MAN_ON, on_min);
    esp_err_t off_err = persist_u16(NVS_KEY_LED_MAN_OFF, off_min);
    lock_give();

    return (on_err != ESP_OK) ? on_err : off_err;
}

esp_err_t svc_config_set_led_palette_entry(uint8_t idx, uint32_t rgb)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;
    /* The count is fixed geometry, not preference: svc_led interpolates
       SVC_CONFIG_LED_PALETTE_COUNT segments of 256 steps, so an index past the
       end is a caller bug, never a reason to grow the loop. */
    if (idx >= SVC_CONFIG_LED_PALETTE_COUNT) return ESP_ERR_INVALID_ARG;
    /* The same rule as led_color: black is not a colour, and one black entry
       would make a whole segment of the loop invisible. A value above 0xFFFFFF
       carries a channel above 255, which the strip has no way to express, so it
       is rejected before the persist rather than truncated into a colour the
       caller never asked for. */
    if (rgb == 0u || rgb > 0x00FFFFFFu) return ESP_ERR_INVALID_ARG;

    if (!lock_take()) return ESP_ERR_TIMEOUT;

    s_cache.led_palette[idx] = rgb;
    esp_err_t err = persist_u32(k_led_palette_keys[idx], rgb);
    lock_give();
    return err;
}

esp_err_t svc_config_set_led_cycle_period_s(uint32_t seconds)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;
    /* 300 s .. 86400 s: below the floor the loop is a strobe, above a day it is
       indistinguishable from a static colour. Rejected, never clamped. */
    if (seconds < SVC_CONFIG_LED_CYCLE_PERIOD_MIN_S
        || seconds > SVC_CONFIG_LED_CYCLE_PERIOD_MAX_S) return ESP_ERR_INVALID_ARG;

    if (!lock_take()) return ESP_ERR_TIMEOUT;

    s_cache.led_cycle_period_s = seconds;
    esp_err_t err = persist_u32(NVS_KEY_LED_CYCLEN, seconds);
    lock_give();
    return err;
}

/* --------------------------------------------------------------------------
 * Touch orientation (components/svc_touch)
 *
 * Storage + validation only, exactly like the night-lamp group above: svc_touch
 * reads these and applies them to the coordinates it publishes on
 * EVENT_TOUCH_INPUT. A rotation above 3 is a caller bug (there is no fourth
 * quarter turn), so it is rejected rather than masked to 0 -- masking would
 * silently turn "270 deg" into "no rotation at all".
 * -------------------------------------------------------------------------- */

esp_err_t svc_config_set_touch_rotation(uint8_t quarter_turns)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;
    if (quarter_turns > 3u) return ESP_ERR_INVALID_ARG;

    if (!lock_take()) return ESP_ERR_TIMEOUT;

    s_cache.touch_rotation = quarter_turns;
    esp_err_t err = persist_u8(NVS_KEY_TOUCH_ROT, quarter_turns);
    lock_give();
    return err;
}

esp_err_t svc_config_set_touch_mirror_x(bool enabled)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;

    if (!lock_take()) return ESP_ERR_TIMEOUT;

    s_cache.touch_mirror_x = enabled;
    esp_err_t err = persist_u8(NVS_KEY_TOUCH_MIR_X, enabled ? 1 : 0);
    lock_give();
    return err;
}

esp_err_t svc_config_set_touch_mirror_y(bool enabled)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;

    if (!lock_take()) return ESP_ERR_TIMEOUT;

    s_cache.touch_mirror_y = enabled;
    esp_err_t err = persist_u8(NVS_KEY_TOUCH_MIR_Y, enabled ? 1 : 0);
    lock_give();
    return err;
}

/* --------------------------------------------------------------------------
 * LCD backlight (components/svc_backlight)
 *
 * Storage + validation only, like the touch group above: svc_backlight is the
 * component that writes the LEDC duty, and svc_backlight_set_percent() is the
 * usual caller because it persists through here AND applies the level in one
 * call. 0 is accepted (a dark panel is a real setting at night); above 100 is
 * rejected rather than clamped, because a caller that sends 300 has a bug that
 * a silent 100 would hide.
 * -------------------------------------------------------------------------- */

esp_err_t svc_config_set_backlight_percent(uint8_t percent)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;
    if (percent > SVC_CONFIG_BACKLIGHT_PERCENT_MAX) return ESP_ERR_INVALID_ARG;

    if (!lock_take()) return ESP_ERR_TIMEOUT;

    s_cache.backlight_percent = percent;
    esp_err_t err = persist_u8(NVS_KEY_BACKLIGHT_PC, percent);
    lock_give();
    return err;
}

esp_err_t svc_config_set_high_lat_rule(uint8_t rule)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;
    if (rule > 4) return ESP_ERR_INVALID_ARG;

    if (!lock_take()) return ESP_ERR_TIMEOUT;

    s_cache.high_lat_rule = rule;
    esp_err_t err = persist_u8(NVS_KEY_HIGH_LAT, rule);
    lock_give();
    return err;
}

esp_err_t svc_config_set_adhan_offset(svc_config_prayer_t p, uint16_t minutes)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;
    if ((unsigned)p >= (unsigned)SVC_CONFIG_PRAYER_COUNT) return ESP_ERR_INVALID_ARG;
    if (minutes > 60) return ESP_ERR_INVALID_ARG;

    if (!lock_take()) return ESP_ERR_TIMEOUT;

    s_cache.adhan_offset_min[p] = minutes;
    esp_err_t err = persist_u16(k_adhan_offset_keys[p], minutes);
    lock_give();
    return err;
}

esp_err_t svc_config_set_zawal_buffer(uint16_t minutes)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;
    if (minutes > 30) return ESP_ERR_INVALID_ARG;

    if (!lock_take()) return ESP_ERR_TIMEOUT;

    s_cache.zawal_buffer_min = minutes;
    esp_err_t err = persist_u16(NVS_KEY_ZAWAL_BUF, minutes);
    lock_give();
    return err;
}

/* -------------------------------------------------------------------------
 * Seasonal jamat setters (5.1a)
 * ------------------------------------------------------------------------- */

esp_err_t svc_config_set_jamat_season(svc_config_prayer_t p, uint8_t season,
                                      svc_config_jamat_anchor_t anchor,
                                      uint16_t offset_min)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;
    if ((unsigned)p >= (unsigned)SVC_CONFIG_PRAYER_COUNT) return ESP_ERR_INVALID_ARG;
    if (season > 1) return ESP_ERR_INVALID_ARG;
    if ((unsigned)anchor >= (unsigned)SVC_CONFIG_JAMAT_ANCHOR_COUNT) return ESP_ERR_INVALID_ARG;
    if (offset_min > 1440) return ESP_ERR_INVALID_ARG;
    /* Anchor validation: SUNRISE_MINUS only Fajr, MIDNIGHT_MINUS only Isha. */
    if (anchor == SVC_CONFIG_JAMAT_SUNRISE_MINUS
        && p != SVC_CONFIG_PRAYER_FAJR) return ESP_ERR_INVALID_ARG;
    if (anchor == SVC_CONFIG_JAMAT_MIDNIGHT_MINUS
        && p != SVC_CONFIG_PRAYER_ISHA) return ESP_ERR_INVALID_ARG;

    if (!lock_take()) return ESP_ERR_TIMEOUT;

    jamat_season_cfg_t *dst = (season == 0)
        ? &s_cache.jamat[p].winter : &s_cache.jamat[p].summer;
    dst->anchor     = (uint8_t)anchor;
    dst->offset_min = offset_min;

    char key[24];
    esp_err_t e1, e2;
    if (season == 0) {
        snprintf(key, sizeof(key), "%s%d", NVS_KEY_JAMAT_ANCHOR_W, p);
        e1 = persist_u8(key, (uint8_t)anchor);
        snprintf(key, sizeof(key), "%s%d", NVS_KEY_JAMAT_OFF_W, p);
        e2 = persist_u16(key, offset_min);
        /* Legacy mirror update for winter. */
        s_cache.iqamah_offset_min[p] = offset_min;
        (void)persist_u16(k_iqamah_keys[p], offset_min);
    } else {
        snprintf(key, sizeof(key), "%s%d", NVS_KEY_JAMAT_ANCHOR_S, p);
        e1 = persist_u8(key, (uint8_t)anchor);
        snprintf(key, sizeof(key), "%s%d", NVS_KEY_JAMAT_OFF_S, p);
        e2 = persist_u16(key, offset_min);
    }
    lock_give();
    return (e1 != ESP_OK) ? e1 : e2;
}

esp_err_t svc_config_set_jamat_round(svc_config_prayer_t p, uint8_t round_min)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;
    if ((unsigned)p >= (unsigned)SVC_CONFIG_PRAYER_COUNT) return ESP_ERR_INVALID_ARG;
    if (!svc_config_round_min_is_valid(round_min)) return ESP_ERR_INVALID_ARG;

    if (!lock_take()) return ESP_ERR_TIMEOUT;

    s_cache.jamat[p].round_min = round_min;

    char key[24];
    snprintf(key, sizeof(key), "%s%d", NVS_KEY_JAMAT_ROUND, p);
    esp_err_t err = persist_u8(key, round_min);
    lock_give();
    return err;
}

esp_err_t svc_config_set_season(uint8_t summer_m, uint8_t summer_d,
                                uint8_t winter_m, uint8_t winter_d)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;
    if (summer_m < 1 || summer_m > 12 || summer_d < 1 || summer_d > 31) return ESP_ERR_INVALID_ARG;
    if (winter_m < 1 || winter_m > 12 || winter_d < 1 || winter_d > 31) return ESP_ERR_INVALID_ARG;
    if (summer_m == winter_m && summer_d == winter_d) return ESP_ERR_INVALID_ARG;

    if (!lock_take()) return ESP_ERR_TIMEOUT;

    s_cache.season.summer_start_month = summer_m;
    s_cache.season.summer_start_day   = summer_d;
    s_cache.season.winter_start_month = winter_m;
    s_cache.season.winter_start_day   = winter_d;

    esp_err_t e1 = persist_u8(NVS_KEY_SEASON_SUMMER_M, summer_m);
    esp_err_t e2 = persist_u8(NVS_KEY_SEASON_SUMMER_D, summer_d);
    esp_err_t e3 = persist_u8(NVS_KEY_SEASON_WINTER_M, winter_m);
    esp_err_t e4 = persist_u8(NVS_KEY_SEASON_WINTER_D, winter_d);
    lock_give();
    if (e1 != ESP_OK) return e1;
    if (e2 != ESP_OK) return e2;
    if (e3 != ESP_OK) return e3;
    return e4;
}

esp_err_t svc_config_apply_preset(svc_config_preset_t preset)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;
    if ((unsigned)preset >= (unsigned)SVC_CONFIG_PRESET_COUNT) return ESP_ERR_INVALID_ARG;

    if (!lock_take()) return ESP_ERR_TIMEOUT;

    apply_preset_unlocked(&s_cache, preset);

    /* Persist everything the preset touches -- location included, so the
       choice survives a reboot. Failures are non-fatal: the RAM cache is
       already correct, and a subsequent svc_config_set_* call will
       re-persist. */
    int32_t lat_udeg = (int32_t)(s_cache.latitude * 1000000.0 +
                                 (s_cache.latitude >= 0 ? 0.5 : -0.5));
    int32_t lon_udeg = (int32_t)(s_cache.longitude * 1000000.0 +
                                 (s_cache.longitude >= 0 ? 0.5 : -0.5));

    (void)persist_i32(NVS_KEY_LAT_UDEG, lat_udeg);
    (void)persist_i32(NVS_KEY_LON_UDEG, lon_udeg);
    (void)persist_str(NVS_KEY_LOCATION_NAME, s_cache.location_name);

    (void)persist_u8(NVS_KEY_METHOD,   (uint8_t)s_cache.method);
    (void)persist_u8(NVS_KEY_MADHAB,   (uint8_t)s_cache.madhab);
    (void)persist_u8(NVS_KEY_HIGH_LAT, s_cache.high_lat_rule);

    (void)persist_u8(NVS_KEY_HIJRI_METHOD, s_cache.hijri_calc_method);
    (void)persist_i8(NVS_KEY_HIJRI_OFFSET, s_cache.hijri_offset_days);

    /* jamat[], season and the adhan margins are NOT part of a preset:
       mosque timings survive a city change untouched (see svc_config.h). */

    lock_give();
    return ESP_OK;
}

esp_err_t svc_config_set_custom_angles(double fajr, double isha)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;
    if (fajr < 0.0 || fajr > 30.0 || isha < 0.0 || isha > 30.0) {
        return ESP_ERR_INVALID_ARG;
    }

    if (!lock_take()) return ESP_ERR_TIMEOUT;

    s_cache.custom_fajr_angle = fajr;
    s_cache.custom_isha_angle = isha;

    int32_t f_milli = (int32_t)(fajr * 1000.0 + 0.5);
    int32_t i_milli = (int32_t)(isha * 1000.0 + 0.5);

    esp_err_t e1 = persist_i32(NVS_KEY_CUST_FAJR, f_milli);
    esp_err_t e2 = persist_i32(NVS_KEY_CUST_ISHA, i_milli);

    lock_give();
    if (e1 != ESP_OK) return e1;
    return e2;
}

esp_err_t svc_config_set_hijri_offset(int8_t offset_days)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;
    if (offset_days < -3 || offset_days > 3) return ESP_ERR_INVALID_ARG;

    if (!lock_take()) return ESP_ERR_TIMEOUT;

    s_cache.hijri_offset_days = offset_days;

    esp_err_t err = ESP_OK;
    if (s_nvs_open) {
        err = nvs_set_i8(s_nvs, NVS_KEY_HIJRI_OFFSET, offset_days);
        if (err == ESP_OK) err = nvs_commit(s_nvs);
    } else {
        err = ESP_ERR_NVS_NOT_INITIALIZED;
    }

    lock_give();
    return err;
}

esp_err_t svc_config_set_hijri_method(uint8_t method)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;
    if (method > 1) return ESP_ERR_INVALID_ARG;

    if (!lock_take()) return ESP_ERR_TIMEOUT;

    s_cache.hijri_calc_method = method;

    esp_err_t err = ESP_OK;
    if (s_nvs_open) {
        err = nvs_set_u8(s_nvs, NVS_KEY_HIJRI_METHOD, method);
        if (err == ESP_OK) err = nvs_commit(s_nvs);
    } else {
        err = ESP_ERR_NVS_NOT_INITIALIZED;
    }

    lock_give();
    return err;
}

// Wrapper to use the selected Hijri calendar method.
// The actual math lives in hijri_calendar.c.
bool svc_config_is_ramadan(const svc_config_t *cfg, int year, int month, int day)
{
    if (!cfg) return false;
    return hijri_is_ramadan_method(year, month, day, cfg->hijri_offset_days, cfg->hijri_calc_method);
}

bool svc_config_get_hijri_date(const svc_config_t *cfg, int year, int month, int day,
                               int *out_year, int *out_month, int *out_day,
                               char *out_month_name_full,
                               char *out_month_name_short)
{
    if (!cfg || !out_year || !out_month || !out_day ||
        !out_month_name_full || !out_month_name_short) {
        return false;
    }
    if (year < 1900 || year > 2100) return false;
    if (month < 1 || month > 12) return false;
    if (day < 1 || day > 31) return false;

    hijri_date_t h = gregorian_to_hijri_method(
        year, month, day, cfg->hijri_offset_days, cfg->hijri_calc_method);

    const char *full   = hijri_month_name((uint8_t)h.month);
    const char *shortf = hijri_month_name_short((uint8_t)h.month);
    if (!full || !shortf) return false;

    strncpy(out_month_name_full, full, 15);
    out_month_name_full[15] = '\0';
    strncpy(out_month_name_short, shortf, 15);
    out_month_name_short[15] = '\0';

    *out_year  = h.year;
    *out_month = h.month;
    *out_day   = h.day;
    return true;
}

