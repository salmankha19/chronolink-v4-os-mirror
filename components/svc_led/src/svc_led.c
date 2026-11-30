/*
 * svc_led.c
 *
 * ChronoLink V4 OS -- night-lamp automation (implementation, layer 5).
 *
 * ONE task owns sampling, decision and output (docs/night-lamp-design.md
 * section 6). Its wait between iterations is computed, not fixed:
 *
 *   fade in progress        50 ms   (10 steps ~ 500 ms, section 7.1)
 *   AUTO window open         1 s    (exactly one lux sample per tick)
 *   palette cycle step     derived (period / (4 x 256): 3516 ms at the 3600 s
 *                                   default, 293 ms at the 300 s floor, section 7.2)
 *   anything else           30 s    (the "window tick")
 *
 * and the caller takes the smallest bound that applies, so a palette step is
 * never slept through. Plus an early wake at the window opening, and an
 * immediate wake on EVENT_PRAYER_TIMES_UPDATED / EVENT_TIME_DATE_CHANGED.
 *
 * Every comparison is either a monotonic uint32 millisecond delta (wrap-safe)
 * or a UTC epoch. There is no (hour, minute) comparison anywhere -- the rule
 * svc_scheduler follows, for the same reason: a repeated local hour (DST
 * fall-back) must not double-toggle, and an NTP step must not skip a window.
 *
 * Lux comes from this task's own sensor_get_light() call, not from
 * EVENT_SENSOR_UPDATE: nothing publishes that event (design section 5.1), and
 * the agreed shape is one low-priority task owning both halves. That call goes
 * HIL -> HAL_Sensors_Read() -> the VEML7700 driver, and the HAL takes the
 * shared-I2C mutex around the transfer, so this file never touches I2C.
 */
#include "svc_led.h"

#include "event_bus.h"
#include "led_api.h"
#include "rtc_api.h"
#include "sensor_api.h"
#include "svc_prayer_engine_service.h"
#include "svc_time.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <string.h>
#include <time.h>

static const char *TAG = "svc_led";

#define LED_TASK_STACK          3072
#define LED_TASK_PRIO           (tskIDLE_PRIORITY + 1)
#define LED_TASK_CORE           0
#define LED_MAILBOX_LEN         4

#define LED_SAMPLE_MS           1000u      /* lux cadence inside an open window */
#define LED_WINDOW_TICK_MS      30000u     /* slow path: window / config re-check */
#define LED_CFG_MS              1000u      /* config re-read, at most 1 Hz */

#define LED_FALLBACK_ON_SEC     (18u * 3600u)
#define LED_FALLBACK_OFF_SEC    (6u * 3600u)

#define LED_DARK_LUX            10.0f      /* below this: candidate ON */
#define LED_LIGHT_LUX           20.0f      /* above this: candidate OFF */
#define LED_DWELL_MS            5000u      /* contiguous samples before a flip */
#define LED_LUX_FAIL_LOG_EVERY  60u

#define LED_FADE_STEP_MS        50u
#define LED_FADE_STEPS          10u        /* 10 x 50 ms = ~500 ms */

#define LED_SECS_PER_DAY        86400

/* Phase 2 (design section 7.2): a closed loop over a small palette. The entries
   are deliberately dim -- the strip has no global brightness register, so these
   values are the reference look and `led_brightness` only scales on top of them.
   The list is closed: the last entry lerps back to the first, so the loop has no
   visible seam.

   Phase 3: the palette is persisted (`led_palette[]` in svc_config) and the
   count stays fixed at four. These are only the factory values, used to seed the
   service and to replace a single corrupt entry; svc_config owns the live set. */
static const uint32_t s_palette_default[SVC_LED_PALETTE_COUNT] = {
    SVC_CONFIG_LED_PAL0_DEFAULT,
    SVC_CONFIG_LED_PAL1_DEFAULT,
    SVC_CONFIG_LED_PAL2_DEFAULT,
    SVC_CONFIG_LED_PAL3_DEFAULT,
};

/* Live palette, refreshed from config by reload_config(). Seeded from the
   factory values so a config read failure never leaves a black loop. */
static uint32_t s_palette[SVC_LED_PALETTE_COUNT] = {
    SVC_CONFIG_LED_PAL0_DEFAULT,
    SVC_CONFIG_LED_PAL1_DEFAULT,
    SVC_CONFIG_LED_PAL2_DEFAULT,
    SVC_CONFIG_LED_PAL3_DEFAULT,
};

/* One full loop, in seconds (300..86400, default 3600). The step interval is
   derived, never stored: period / (palette x 256). Both are re-read from config
   every tick, so a change applies without a reboot. */
static uint32_t s_cycle_period_s = SVC_CONFIG_LED_CYCLE_PERIOD_DEFAULT;

#define LED_CYCLE_SEG_STEPS   ((uint16_t)SVC_LED_CYCLE_SEG_STEPS)    /* 256  */
#define LED_CYCLE_STEPS       ((uint32_t)SVC_LED_CYCLE_STEPS)        /* 1024 */

/* Period of one loop in ms. Bounded by SVC_CONFIG_LED_CYCLE_PERIOD_MAX_S
   (86400 s = 86 400 000 ms), so it fits uint32 with room for the rounding. */
static uint32_t cycle_period_ms(void)
{
    uint32_t period_ms = s_cycle_period_s * 1000u;

    if (period_ms == 0u) {
        period_ms = SVC_CONFIG_LED_CYCLE_PERIOD_DEFAULT * 1000u;
    }
    return period_ms;
}

/* Step interval = period / (palette x 256), rounded to the nearest ms:
   3 600 000 / 1 024 = 3 515.625 ms -> 3 516 ms, so one loop takes
   1 024 x 3.516 s = 3 600.4 s (0.01 % long, which the nearest-ms rounding
   cannot avoid; the phase is re-anchored, never accumulated, so it cannot
   drift further). At the 300 s floor this is 293 ms; at the 86400 s ceiling,
   84 375 ms. Never 0: a zero-delay sleep would spin the task. */
static uint32_t cycle_step_ms(void)
{
    uint32_t step = (cycle_period_ms() + (LED_CYCLE_STEPS / 2u)) / LED_CYCLE_STEPS;

    return (step == 0u) ? 1u : step;
}

/* Dwell candidate. NONE means "no pending transition": the current state holds. */
enum {
    LED_CAND_NONE = 0,
    LED_CAND_ON   = 1,
    LED_CAND_OFF  = 2,
};

static bool              s_started = false;
static volatile bool     s_running = false;
static QueueHandle_t     s_mailbox = NULL;
static TaskHandle_t      s_task    = NULL;
static SemaphoreHandle_t s_state_lock = NULL;

/* Published snapshot (guarded by s_state_lock). Written by the task, read by
   svc_led_get_state() from any task. */
static svc_led_state_t s_pub;

/* Everything below is owned by the task once start() has returned; start()
   seeds it in the caller's task before the task exists, so there is never more
   than one writer and no lock is needed. */
static uint8_t  s_mode           = SVC_LED_MODE_OFF;
static uint32_t s_color          = SVC_CONFIG_LED_COLOR_DEFAULT;
static uint16_t s_manual_on_min  = (uint16_t)SVC_CONFIG_LED_MANUAL_ON_MIN_DEFAULT;
static uint16_t s_manual_off_min = (uint16_t)SVC_CONFIG_LED_MANUAL_OFF_MIN_DEFAULT;
static uint8_t  s_brightness     = (uint8_t)SVC_CONFIG_LED_BRIGHTNESS_DEFAULT;

/* Phase 2 cycle state. The phase is an index, not a wall-clock value, and it is
   never persisted: an ON always restarts at palette entry 1 (section 7.2). */
static bool     s_cycle_enabled  = false;
static uint16_t s_cycle_step     = 0;
static uint32_t s_cycle_next_ms  = 0;   /* monotonic ms when the next step is due */

static bool     s_clock_ok        = false;
static bool     s_window_valid    = false;
static bool     s_window_open     = false;
static bool     s_window_fallback = false;
static bool     s_fallback_logged = false;
static bool     s_window_dirty    = true;
static int64_t  s_window_start    = 0;
static int64_t  s_window_end      = 0;
static uint32_t s_last_window_ms  = 0;
static uint32_t s_last_cfg_ms     = 0;

static bool     s_cmd_on          = false;   /* decision: lamp should be lit */
static uint32_t s_target_rgb      = 0;       /* where the strip should end up */
static uint8_t  s_dwell_candidate = LED_CAND_NONE;
static uint32_t s_dwell_since_ms  = 0;

static float    s_lux             = 0.0f;
static bool     s_lux_valid       = false;
static uint32_t s_lux_fails       = 0;
static uint32_t s_last_lux_ms     = 0;

static uint32_t s_applied_rgb     = 0;       /* last colour written to the strip */
static uint32_t s_fade_from       = 0;
static uint32_t s_fade_target     = 0;
static uint8_t  s_fade_step       = 0;
static bool     s_fading          = false;
static uint32_t s_last_fade_ms    = 0;

static bool     s_channel_ready   = false;
static bool     s_dark_latched    = false;   /* black frame latched, deinit pending */
static bool     s_release_warned  = false;   /* one warning per failed release */
static bool     s_init_failed_log = false;
static bool     s_cfg_warned      = false;

static void led_task(void *arg);

/* Wrap-safe monotonic milliseconds (tick count, 1 ms tick). */
static uint32_t now_ms(void)
{
    return (uint32_t)(xTaskGetTickCount() * (TickType_t)portTICK_PERIOD_MS);
}

static const char *mode_name(uint8_t mode)
{
    switch (mode) {
    case SVC_LED_MODE_OFF:    return "OFF";
    case SVC_LED_MODE_MANUAL: return "MANUAL";
    case SVC_LED_MODE_AUTO:   return "AUTO";
    default:                  return "?";
    }
}

static uint8_t rgb_r(uint32_t c) { return (uint8_t)((c >> 16) & 0xFFu); }
static uint8_t rgb_g(uint32_t c) { return (uint8_t)((c >> 8) & 0xFFu); }
static uint8_t rgb_b(uint32_t c) { return (uint8_t)(c & 0xFFu); }

/* Integer per-channel lerp in 8-bit space: matches the HIL's 8-bit GRB input.
   `steps` is 10 for a fade and 256 for a palette segment, so both are uint16.
   No gamma table (recorded cosmetic limitation, design section 7.2). */
static uint32_t lerp_rgb(uint32_t from, uint32_t to, uint16_t step, uint16_t steps)
{
    int32_t r0 = (int32_t)rgb_r(from), g0 = (int32_t)rgb_g(from), b0 = (int32_t)rgb_b(from);
    int32_t r1 = (int32_t)rgb_r(to),   g1 = (int32_t)rgb_g(to),   b1 = (int32_t)rgb_b(to);
    int32_t n  = (int32_t)steps;

    if (n < 1) {
        n = 1;
    }

    int32_t r = r0 + ((r1 - r0) * (int32_t)step) / n;
    int32_t g = g0 + ((g1 - g0) * (int32_t)step) / n;
    int32_t b = b0 + ((b1 - b0) * (int32_t)step) / n;

    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

/* Brightness: a linear per-channel scale (design sections 7.1 / 11). 100 %
   returns the input untouched, so led_color and the palette values are the
   reference look. Rounding per channel keeps a 1 % step visible instead of
   truncating it away. Gamma is deliberately absent -- a deferred cosmetic
   item, not an oversight. */
static uint32_t scale_rgb(uint32_t c, uint8_t percent)
{
    if (percent >= 100u) {
        return c;
    }

    uint32_t r = ((uint32_t)rgb_r(c) * percent + 50u) / 100u;
    uint32_t g = ((uint32_t)rgb_g(c) * percent + 50u) / 100u;
    uint32_t b = ((uint32_t)rgb_b(c) * percent + 50u) / 100u;

    return (r << 16) | (g << 8) | b;
}

static uint32_t chan_diff(uint32_t x, uint32_t y)
{
    return (x > y) ? (x - y) : (y - x);
}

/* True when two colours differ by at most 2 in every channel. A change that
   small needs no fade: it is written as one frame. That is every palette step
   (256 steps per segment means at most one 8-bit LSB per step), and it is what
   keeps the cycle at one frame per step instead of ten (section 7.3). A real
   colour or brightness change is always larger and still fades. */
static bool color_close(uint32_t a, uint32_t b)
{
    return (chan_diff(rgb_r(a), rgb_r(b)) <= 2u)
        && (chan_diff(rgb_g(a), rgb_g(b)) <= 2u)
        && (chan_diff(rgb_b(a), rgb_b(b)) <= 2u);
}

/* Palette colour at a phase index: segment = step / 256, offset = step % 256,
   lerped towards the next entry. The last entry lerps back to the first, so the
   loop closes. */
static uint32_t palette_step_color(uint16_t step)
{
    uint16_t idx  = (uint16_t)((uint32_t)step % LED_CYCLE_STEPS);
    uint16_t seg  = (uint16_t)((uint32_t)idx / LED_CYCLE_SEG_STEPS);
    uint16_t off  = (uint16_t)((uint32_t)idx % LED_CYCLE_SEG_STEPS);
    uint32_t from = s_palette[seg];
    uint32_t to   = s_palette[((uint32_t)seg + 1u) % SVC_LED_PALETTE_COUNT];

    return lerp_rgb(from, to, off, LED_CYCLE_SEG_STEPS);
}

/* Restart the palette phase at its first entry. Used when the lamp turns on,
   when the cycle is switched on mid-evening, and when the palette or the loop
   period changes (the old index maps to colours that no longer exist): the
   position is deliberately not persisted, so a reboot -- or a manual switch-on --
   starts at the palette's first colour instead of resuming mid-hue. */
static void cycle_restart(uint32_t mono)
{
    s_cycle_step    = 0;
    s_cycle_next_ms = mono + cycle_step_ms();
}

/* Advance the palette phase if a step is due. O(1): the number of steps that
   came due is divided out, never walked, so neither the 30 s sleep nor a
   stalled task can spin this loop. Returns true when the phase moved. */
static bool cycle_advance(uint32_t mono)
{
    uint32_t late;
    uint32_t due;
    uint32_t step_ms = cycle_step_ms();
    uint32_t period_ms = cycle_period_ms();

    if (!s_cycle_enabled || !s_cmd_on) {
        return false;                    /* cycling only while the lamp is lit */
    }
    if ((int32_t)(mono - s_cycle_next_ms) < 0) {
        return false;                    /* not due yet (wrap-safe compare) */
    }

    late = mono - s_cycle_next_ms;
    if (late > period_ms) {
        /* More than a whole loop behind: resync instead of counting an unknown
           number of phases (this also keeps due * step_ms inside uint32). */
        cycle_restart(mono);
        return true;
    }

    due = 1u + (late / step_ms);
    s_cycle_step    = (uint16_t)(((uint32_t)s_cycle_step + due) % LED_CYCLE_STEPS);
    s_cycle_next_ms += due * step_ms;
    return true;
}

/* The colour the lit lamp should show: the palette phase when the cycle is on,
   otherwise the configured colour -- either way after the brightness scale, so
   both ends of every fade are already scaled. */
static uint32_t active_color(void)
{
    uint32_t c = s_cycle_enabled ? palette_step_color(s_cycle_step) : s_color;

    return scale_rgb(c, s_brightness);
}

/* Log the 18:00-06:00 fallback engagement and its release exactly once each
   (design section 4, rule 2). */
static void note_fallback(bool active)
{
    if (active == s_fallback_logged) {
        return;
    }
    s_fallback_logged = active;

    if (active) {
        ESP_LOGW(TAG, "no usable prayer snapshot -- AUTO falls back to 18:00-06:00");
    } else {
        ESP_LOGI(TAG, "prayer window in use (Maghrib -> sunrise)");
    }
}

/* Bounds of the most recent occurrence of a recurring local-time window.
   `day_epoch` is local midnight of the reference date; `on_sec` / `off_sec` are
   seconds since local midnight. When off_sec <= on_sec the window wraps 00:00
   (Maghrib -> next sunrise, 20:00 -> 07:00), which is the normal case here. */
static void window_bounds(int64_t now, int64_t day_epoch,
                          uint32_t on_sec, uint32_t off_sec,
                          int64_t *start_out, int64_t *end_out)
{
    int64_t duration = (off_sec > on_sec)
                     ? ((int64_t)off_sec - (int64_t)on_sec)
                     : ((int64_t)LED_SECS_PER_DAY + (int64_t)off_sec - (int64_t)on_sec);
    int64_t start    = day_epoch + (int64_t)on_sec;

    if (duration <= 0 || duration > LED_SECS_PER_DAY) {
        duration = LED_SECS_PER_DAY;
    }

    /* Most recent opening that is not in the future: at 02:00 the window that
       matters is yesterday's Maghrib -> today's sunrise, so tomorrow's sunrise
       is never needed to answer "is it open now". */
    if (start > now) {
        start -= LED_SECS_PER_DAY;
    }

    *start_out = start;
    *end_out   = start + duration;
}

/* Local midnight (UTC epoch) of the day `now` falls on. The local/UTC offset is
   derived from svc_time's own local broken-down time, so this file never parses
   a timezone string. Using "now"'s offset for the whole day can put a boundary
   an hour off on a DST transition day -- the same documented approximation as
   svc_scheduler's noon offset (ROADMAP Phase 7). */
static bool local_midnight_epoch(int64_t now, int64_t *day_epoch_out)
{
    svc_time_snapshot_t snap;
    struct tm lt;
    struct tm midnight;
    time_t as_utc;
    time_t midnight_utc;
    int64_t offset;

    if (svc_time_get_snapshot(&snap) != ESP_OK || !snap.valid) {
        return false;
    }

    memset(&lt, 0, sizeof(lt));
    lt.tm_year = (int)snap.local.year - 1900;
    lt.tm_mon  = (int)snap.local.month - 1;
    lt.tm_mday = (int)snap.local.day;
    lt.tm_hour = (int)snap.local.hours;
    lt.tm_min  = (int)snap.local.minutes;
    lt.tm_sec  = (int)snap.local.seconds;

    as_utc = timegm(&lt);
    if (as_utc == (time_t)-1) {
        return false;
    }
    offset = (int64_t)as_utc - now;          /* local - UTC, in seconds */

    midnight = lt;
    midnight.tm_hour = 0;
    midnight.tm_min  = 0;
    midnight.tm_sec  = 0;

    midnight_utc = timegm(&midnight);
    if (midnight_utc == (time_t)-1) {
        return false;
    }

    *day_epoch_out = (int64_t)midnight_utc + offset;
    return true;
}

/* Local midnight (UTC epoch) of a prayer snapshot's date, from the snapshot's
   own noon UTC offset: the date and the offset travel together, so the window
   stays consistent with the prayer times it was built from. */
static bool prayer_day_epoch(const svc_prayer_engine_times_t *times, int64_t *day_epoch_out)
{
    struct tm day;
    time_t base;

    if (!times || times->date_yyyymmdd < 20000101u) {
        return false;
    }

    memset(&day, 0, sizeof(day));
    day.tm_year = (int)(times->date_yyyymmdd / 10000u) - 1900;
    day.tm_mon  = (int)((times->date_yyyymmdd / 100u) % 100u) - 1;
    day.tm_mday = (int)(times->date_yyyymmdd % 100u);
    if (day.tm_mon < 0 || day.tm_mon > 11 || day.tm_mday < 1 || day.tm_mday > 31) {
        return false;
    }

    base = timegm(&day);
    if (base == (time_t)-1) {
        return false;
    }

    *day_epoch_out = (int64_t)base + (int64_t)times->tz_offset_minutes * 60;
    return true;
}

/* Recompute the active window. Runs on the 30 s tick, on every event wake and
   whenever the mode or the manual window changed. Sets s_window_open from
   epoch comparisons only (design section 4). */
static void refresh_window(void)
{
    time_t now_t = 0;
    int64_t now  = 0;
    int64_t day  = 0;

    s_window_valid    = false;
    s_window_open     = false;
    s_window_fallback = false;

    if (svc_time_get_epoch(&now_t) != ESP_OK) {
        if (s_clock_ok) {
            ESP_LOGW(TAG, "no trusted time -- the lamp stays dark until the clock is valid");
            s_clock_ok = false;
        }
        return;
    }
    s_clock_ok = true;
    now = (int64_t)now_t;

    if (s_mode == SVC_LED_MODE_MANUAL) {
        if (!local_midnight_epoch(now, &day)) {
            return;
        }
        window_bounds(now, day,
                      (uint32_t)s_manual_on_min * 60u,
                      (uint32_t)s_manual_off_min * 60u,
                      &s_window_start, &s_window_end);
        s_window_valid = true;
        s_window_open  = (now >= s_window_start && now < s_window_end);
        s_fallback_logged = false;          /* not AUTO: no fallback to report */
        return;
    }

    /* AUTO: today's Maghrib -> tomorrow's sunrise, straight from the adhan-tier
       snapshot. No astronomy here -- the service already published the values. */
    {
        svc_prayer_engine_times_t times;

        if (svc_prayer_engine_service_get_times(&times) == ESP_OK
            && times.valid
            && times.maghrib_sec > 0
            && times.sunrise_sec > 0
            && prayer_day_epoch(&times, &day)) {
            window_bounds(now, day, times.maghrib_sec, times.sunrise_sec,
                          &s_window_start, &s_window_end);
            /* Stale-snapshot guard. A snapshot up to a day old is still used:
               its window is within a minute of today's, and the service
               recalculates every 60 s anyway. Older than that means no times at
               all (no location, polar night, RTC reset), so the fallback below
               takes over -- logged once by note_fallback(true). */
            if (now < s_window_end + LED_SECS_PER_DAY) {
                s_window_valid = true;
                s_window_open  = (now >= s_window_start && now < s_window_end);
                note_fallback(false);
                return;
            }
            ESP_LOGD(TAG, "prayer snapshot is more than a day old");
        }
    }

    if (!local_midnight_epoch(now, &day)) {
        return;
    }
    window_bounds(now, day, LED_FALLBACK_ON_SEC, LED_FALLBACK_OFF_SEC,
                  &s_window_start, &s_window_end);
    s_window_valid    = true;
    s_window_open     = (now >= s_window_start && now < s_window_end);
    s_window_fallback = true;
    note_fallback(true);
}

/* Re-read the config snapshot (design section 2: the UI writes config, this
   service reads it). Changes that affect the window set s_window_dirty so the
   caller recomputes it in the same tick instead of waiting for the 30 s tick. */
static void reload_config(uint32_t mono)
{
    svc_config_t cfg;
    esp_err_t err = svc_config_get(&cfg);

    if (err != ESP_OK) {
        if (!s_cfg_warned) {
            ESP_LOGW(TAG, "config unavailable (%s) -- keeping the built-in defaults",
                     esp_err_to_name(err));
            s_cfg_warned = true;
        }
        return;
    }
    s_cfg_warned = false;

    uint8_t mode = cfg.led_mode;
    if (mode >= SVC_LED_MODE_COUNT) {
        ESP_LOGW(TAG, "config led_mode %u out of range -- treating as OFF", (unsigned)mode);
        mode = SVC_LED_MODE_OFF;
    }
    if (mode != s_mode) {
        ESP_LOGI(TAG, "mode %s -> %s", mode_name(s_mode), mode_name(mode));
        s_mode            = mode;
        s_dwell_candidate = LED_CAND_NONE;
        s_window_dirty    = true;
    }

    uint32_t colour = cfg.led_color & 0x00FFFFFFu;
    if (colour == 0u) {
        colour = SVC_CONFIG_LED_COLOR_DEFAULT;   /* black is a mode, not a colour */
    }
    if (colour != s_color) {
        ESP_LOGI(TAG, "colour #%06lx -> #%06lx",
                 (unsigned long)s_color, (unsigned long)colour);
        s_color = colour;
    }

    uint8_t brightness = cfg.led_brightness;
    if (brightness > 100u) {
        /* svc_config validates on load as well; this is the service refusing to
           trust a range it does not own. */
        ESP_LOGW(TAG, "config led_brightness %u out of range -- using 100",
                 (unsigned)brightness);
        brightness = 100u;
    }
    if (brightness != s_brightness) {
        ESP_LOGI(TAG, "brightness %u%% -> %u%%",
                 (unsigned)s_brightness, (unsigned)brightness);
        s_brightness = brightness;
    }

    bool cycle = (cfg.led_cycle_enable != 0u);
    if (cycle != s_cycle_enabled) {
        ESP_LOGI(TAG, "colour cycle %s", cycle ? "on" : "off");
        s_cycle_enabled = cycle;
        if (cycle) {
            /* Switched on mid-evening: start at the first palette entry rather
               than wherever the phase happened to be. */
            cycle_restart(mono);
        }
    }

    /* Palette + loop period (Phase 3). A change restarts the phase: the index the
       loop is on maps to colours that no longer exist, so holding it would jump
       to an arbitrary new colour. Restarting at entry 1 is the documented rule
       for every phase reset (design section 7.2). Both are read here rather than
       pushed by the setters, so a config written by anything -- web, panel, a
       future API -- is picked up the same way. */
    bool phase_restart = false;

    for (int i = 0; i < SVC_LED_PALETTE_COUNT; i++) {
        uint32_t entry = cfg.led_palette[i] & 0x00FFFFFFu;

        if (entry == 0u) {
            /* svc_config rejects black on load and on write; this is the service
               refusing to trust a range it does not own. A black entry would make
               a whole segment of the loop invisible. */
            entry = s_palette_default[i];
        }
        if (entry != s_palette[i]) {
            ESP_LOGI(TAG, "palette[%d] #%06lx -> #%06lx", i,
                     (unsigned long)s_palette[i], (unsigned long)entry);
            s_palette[i] = entry;
            phase_restart = true;
        }
    }

    uint32_t period_s = cfg.led_cycle_period_s;
    if (period_s < SVC_CONFIG_LED_CYCLE_PERIOD_MIN_S
        || period_s > SVC_CONFIG_LED_CYCLE_PERIOD_MAX_S) {
        ESP_LOGW(TAG, "config led_cycle_period_s %lu out of range -- using %lu",
                 (unsigned long)period_s,
                 (unsigned long)SVC_CONFIG_LED_CYCLE_PERIOD_DEFAULT);
        period_s = SVC_CONFIG_LED_CYCLE_PERIOD_DEFAULT;
    }
    if (period_s != s_cycle_period_s) {
        uint32_t old_period_s = s_cycle_period_s;
        uint32_t old_step     = cycle_step_ms();

        s_cycle_period_s = period_s;
        ESP_LOGI(TAG, "cycle period %lu s -> %lu s (step %lu ms -> %lu ms)",
                 (unsigned long)old_period_s, (unsigned long)period_s,
                 (unsigned long)old_step, (unsigned long)cycle_step_ms());
        phase_restart = true;
    }

    if (phase_restart && s_cycle_enabled) {
        cycle_restart(mono);
    }

    if (cfg.led_manual_on_min != s_manual_on_min
        || cfg.led_manual_off_min != s_manual_off_min) {
        ESP_LOGI(TAG, "manual window %02u:%02u-%02u:%02u -> %02u:%02u-%02u:%02u",
                 (unsigned)(s_manual_on_min / 60u), (unsigned)(s_manual_on_min % 60u),
                 (unsigned)(s_manual_off_min / 60u), (unsigned)(s_manual_off_min % 60u),
                 (unsigned)(cfg.led_manual_on_min / 60u), (unsigned)(cfg.led_manual_on_min % 60u),
                 (unsigned)(cfg.led_manual_off_min / 60u), (unsigned)(cfg.led_manual_off_min % 60u));
        s_manual_on_min  = cfg.led_manual_on_min;
        s_manual_off_min = cfg.led_manual_off_min;
        s_window_dirty   = true;
    }
}

/* Claim the RMT channel on first use (led_api.h: nothing is driven at boot).
   A failure is non-fatal exactly like svc_touch's: the service keeps running,
   stays dark, and retries on the next tick that would light the lamp. */
static bool ensure_channel(void)
{
    if (s_channel_ready) {
        return true;
    }

    if (!hil_nightlamp_init()) {
        if (!s_init_failed_log) {
            ESP_LOGE(TAG, "hil_nightlamp_init failed (no RMT channel) -- "
                          "lamp stays dark, retrying");
            s_init_failed_log = true;
        }
        return false;
    }

    s_channel_ready   = true;
    s_dark_latched    = false;
    s_init_failed_log = false;
    /* A WS2812B latches only after a valid frame, so after a (re)init the strip
       is black whatever was written before. Starting from black is also the
       design's "one re-apply after the channel is claimed". */
    s_applied_rgb = 0;
    return true;
}

/* The lux decision (design section 5): ON below 10 lux, OFF above 20 lux, and
   5 s of contiguous samples before either takes effect. A reading inside
   10..20 lux, an unfinished dwell, or a failed read holds the current state --
   a missing sensor is never interpreted as darkness. Only AUTO samples, and
   only while the window is open. */
static bool compute_want(uint32_t mono)
{
    if (s_mode == SVC_LED_MODE_OFF || !s_window_valid || !s_window_open) {
        s_dwell_candidate = LED_CAND_NONE;
        s_lux_valid       = false;       /* re-sample from scratch next window */
        return false;
    }

    if (s_mode == SVC_LED_MODE_MANUAL) {
        s_dwell_candidate = LED_CAND_NONE;
        return true;                     /* the configured window is the whole rule */
    }

    if ((mono - s_last_lux_ms) >= LED_SAMPLE_MS) {
        float lux = 0.0f;

        s_last_lux_ms = mono;
        if (sensor_get_light(&lux)) {
            s_lux       = lux;
            s_lux_valid = true;
            s_lux_fails = 0;
        } else {
            s_lux_valid = false;
            s_lux_fails++;
            if (((s_lux_fails - 1u) % LED_LUX_FAIL_LOG_EVERY) == 0u) {
                ESP_LOGW(TAG, "lux read failed (%lu) -- holding lamp state",
                         (unsigned long)s_lux_fails);
            }
            s_dwell_candidate = LED_CAND_NONE;
            return s_cmd_on;
        }
    }

    if (!s_lux_valid) {
        return s_cmd_on;                 /* no sample yet in this window */
    }

    uint8_t candidate;
    if (s_lux < LED_DARK_LUX) {
        candidate = LED_CAND_ON;
    } else if (s_lux > LED_LIGHT_LUX) {
        candidate = LED_CAND_OFF;
    } else {
        s_dwell_candidate = LED_CAND_NONE;   /* 10..20 lux band: hold */
        return s_cmd_on;
    }

    if (candidate != s_dwell_candidate) {
        s_dwell_candidate = candidate;
        s_dwell_since_ms  = mono;
    }
    if ((mono - s_dwell_since_ms) < LED_DWELL_MS) {
        return s_cmd_on;                 /* dwell not met: hold */
    }

    return (candidate == LED_CAND_ON);
}

/* Turn a decision into a target colour and log the transition once. The target
   is already brightness-scaled (active_color()), so the fade below interpolates
   between two scaled colours and the strip never sees an unscaled value. */
static void apply_decision(bool want, uint32_t mono)
{
    if (want && !s_cmd_on) {
        /* Turning on: the palette restarts at its first entry (the phase is not
           persisted, design section 7.2). Harmless when the cycle is off. */
        cycle_restart(mono);
    }

    uint32_t target = want ? active_color() : 0u;

    if (want != s_cmd_on) {
        s_cmd_on = want;

        if (s_mode == SVC_LED_MODE_AUTO && s_lux_valid) {
            int tenths = (int)(s_lux * 10.0f + 0.5f);   /* no %f: tenths as int */
            ESP_LOGI(TAG, "lamp %s (AUTO, %d.%d lux%s)", want ? "ON" : "OFF",
                     tenths / 10, tenths % 10,
                     s_window_fallback ? ", fallback window" : "");
        } else {
            ESP_LOGI(TAG, "lamp %s (%s%s)", want ? "ON" : "OFF", mode_name(s_mode),
                     s_window_fallback ? ", fallback window" : "");
        }
    }

    s_target_rgb = target;               /* also covers a colour change while lit */
}

/* Fade back to black, then hand the RMT channel back. The latch keeps the strip
   dark after release (design section 1), so the release changes nothing the eye
   can see. */
static void release_channel_if_dark(void)
{
    if (s_target_rgb != 0u || s_applied_rgb != 0u || !s_channel_ready) {
        return;
    }

    if (!s_dark_latched) {
        /* hil_nightlamp_off() is the documented "all LEDs black and latched"
           call (led_api.h); the fade has already brought the strip to 0,0,0. */
        if (!hil_nightlamp_off()) {
            if (!s_release_warned) {
                ESP_LOGW(TAG, "hil_nightlamp_off failed -- lamp is dark anyway, retrying");
                s_release_warned = true;
            }
            return;                      /* retried on the next tick */
        }
        s_dark_latched = true;
    }

    if (!hil_nightlamp_deinit()) {
        if (!s_release_warned) {
            ESP_LOGW(TAG, "hil_nightlamp_deinit failed -- channel stays claimed");
            s_release_warned = true;
        }
        return;                          /* retried on the next tick */
    }

    s_channel_ready  = false;
    s_dark_latched   = false;
    s_release_warned = false;
}

/* Drive the strip towards s_target_rgb.
 *
 * Both directions are a 10-step fade from whatever is latched, so the strip
 * never jumps from black to full brightness at night, and never cuts to black
 * mid-window either. After a fade to black the channel is released, so an OFF
 * lamp holds no RMT resource.
 *
 * A change of at most 2 LSB per channel is written as a single frame instead
 * (color_close()): that is every palette step, and it keeps the cycle at one
 * frame per step rather than ten (design section 7.3). */
static void output_step(uint32_t mono)
{
    if (s_target_rgb == s_applied_rgb) {
        s_fading = false;
        release_channel_if_dark();
        return;
    }

    if (!ensure_channel()) {
        return;                          /* retry next tick */
    }

    if (!s_fading && color_close(s_applied_rgb, s_target_rgb)) {
        if (!hil_nightlamp_set_color(rgb_r(s_target_rgb), rgb_g(s_target_rgb),
                                     rgb_b(s_target_rgb))) {
            ESP_LOGW(TAG, "hil_nightlamp_set_color failed -- retrying the same step");
            return;
        }
        s_applied_rgb = s_target_rgb;
        release_channel_if_dark();
        return;
    }

    if (s_fading && s_fade_target != s_target_rgb) {
        s_fading = false;                /* retarget: restart from what is latched */
    }
    if (!s_fading) {
        s_fade_from    = s_applied_rgb;
        s_fade_target  = s_target_rgb;
        s_fade_step    = 0;
        s_fading       = true;
        s_last_fade_ms = mono;
        return;
    }
    if ((mono - s_last_fade_ms) < LED_FADE_STEP_MS) {
        return;
    }

    s_last_fade_ms = mono;

    uint8_t  step = (uint8_t)(s_fade_step + 1u);
    uint32_t next = (step >= (uint8_t)LED_FADE_STEPS)
                  ? s_fade_target
                  : lerp_rgb(s_fade_from, s_fade_target, (uint16_t)step,
                             (uint16_t)LED_FADE_STEPS);

    if (!hil_nightlamp_set_color(rgb_r(next), rgb_g(next), rgb_b(next))) {
        ESP_LOGW(TAG, "hil_nightlamp_set_color failed -- retrying the same step");
        return;                          /* step not consumed */
    }

    s_applied_rgb = next;
    s_fade_step   = step;
    if (step >= (uint8_t)LED_FADE_STEPS) {
        s_fading = false;
        release_channel_if_dark();
    }
}

/* Publish the snapshot for svc_led_get_state(). Cheap enough to do per tick
   (at most 1 Hz, 20 Hz during a fade) and it keeps the lock window tiny. */
static void publish_state(void)
{
    if (!s_state_lock) {
        return;
    }
    if (xSemaphoreTake(s_state_lock, pdMS_TO_TICKS(50)) != pdTRUE) {
        return;
    }

    s_pub.mode               = s_mode;
    s_pub.commanded_on       = s_cmd_on;
    s_pub.color              = s_color;
    s_pub.latched_rgb        = s_applied_rgb;
    s_pub.brightness         = s_brightness;
    s_pub.cycle_enable       = s_cycle_enabled;
    s_pub.cycle_active       = (s_cycle_enabled && s_cmd_on);
    s_pub.cycle_step         = s_cycle_step;
    s_pub.cycle_color        = palette_step_color(s_cycle_step);
    s_pub.cycle_period_s     = s_cycle_period_s;
    s_pub.cycle_step_ms      = cycle_step_ms();
    s_pub.window_open        = s_window_open;
    s_pub.window_fallback    = s_window_fallback;
    s_pub.window_valid       = s_window_valid;
    s_pub.clock_ok           = s_clock_ok;
    s_pub.lux_valid          = s_lux_valid;
    s_pub.lux                = s_lux;
    s_pub.window_start_epoch = s_window_start;
    s_pub.window_end_epoch   = s_window_end;

    xSemaphoreGive(s_state_lock);
}

/* How long the task may sleep before it must look again. */
static uint32_t next_wait_ms(void)
{
    uint32_t mono = now_ms();
    uint32_t wait;

    if (s_fading) {
        uint32_t elapsed = mono - s_last_fade_ms;
        return (elapsed >= LED_FADE_STEP_MS) ? 1u : (LED_FADE_STEP_MS - elapsed);
    }

    wait = (s_mode == SVC_LED_MODE_AUTO && s_window_open) ? LED_SAMPLE_MS
                                                         : LED_WINDOW_TICK_MS;

    /* Cycling: wake for the palette step instead of sleeping through it. In an
       open AUTO window the 1 s lux cadence is already shorter, so this only
       shortens the slow path (MANUAL, or AUTO with the window closed). */
    if (s_cycle_enabled && s_cmd_on) {
        int32_t  delta   = (int32_t)(s_cycle_next_ms - mono);   /* wrap-safe */
        uint32_t step_ms = (delta > 0) ? (uint32_t)delta : 1u;

        if (step_ms < wait) {
            wait = step_ms;
        }
    }

    /* Wake at the opening edge rather than up to 30 s after it: a night lamp
       that comes on late every evening is a bug, not a cadence. */
    if (s_window_valid && !s_window_open) {
        time_t now_t = 0;

        if (svc_time_get_epoch(&now_t) == ESP_OK) {
            int64_t delta = s_window_start - (int64_t)now_t;
            if (delta > 0 && delta < (int64_t)(LED_WINDOW_TICK_MS / 1000u)) {
                uint32_t edge = (uint32_t)delta * 1000u + 200u;
                if (edge < wait) {
                    wait = edge;
                }
            }
        }
    }

    return (wait < 1u) ? 1u : wait;
}

/* One pass: config, window, cycle phase, decision, output, snapshot. */
static void led_tick(bool force)
{
    uint32_t mono = now_ms();

    if (force || (mono - s_last_cfg_ms) >= LED_CFG_MS) {
        s_last_cfg_ms = mono;
        reload_config(mono);
    }

    if (force || s_window_dirty || (mono - s_last_window_ms) >= LED_WINDOW_TICK_MS) {
        s_last_window_ms = mono;
        s_window_dirty   = false;
        refresh_window();
    }

    /* Advance the palette before the decision so an ON frame is already the
       right step. cycle_advance() is a no-op unless the lamp is lit and the
       cycle is on, and it never runs before the first ON sets the phase. */
    (void)cycle_advance(mono);

    apply_decision(compute_want(mono), mono);
    output_step(mono);
    publish_state();
}

static void led_task(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "task started (prio %d, core %d, 30 s window tick, 1 Hz lux, "
                  "palette step %lu ms)",
             LED_TASK_PRIO, LED_TASK_CORE, (unsigned long)cycle_step_ms());

    led_tick(true);              /* never wait a whole tick for the first read */

    while (s_running) {
        event_t evt;
        bool    woke;

        memset(&evt, 0, sizeof(evt));
        woke = (xQueueReceive(s_mailbox, &evt, pdMS_TO_TICKS(next_wait_ms())) == pdTRUE);

        if (woke) {
            ESP_LOGD(TAG, "wake on event %d", (int)evt.type);
        }
        led_tick(woke);
    }

    s_task = NULL;
    ESP_LOGI(TAG, "task stopped");
    vTaskDelete(NULL);
}

/* Wake the task without inventing a payload: any received item forces a config
   and window re-read. A full mailbox is harmless -- the next tick re-reads
   anyway. */
static void wake_task(void)
{
    event_t evt;

    if (!s_mailbox) {
        return;
    }

    memset(&evt, 0, sizeof(evt));
    evt.type = EVENT_NONE;
    (void)xQueueSend(s_mailbox, &evt, 0);
}

esp_err_t svc_led_start(void)
{
    if (s_started) {
        return ESP_OK;
    }

    if (!s_state_lock) {
        s_state_lock = xSemaphoreCreateMutex();
        if (!s_state_lock) {
            ESP_LOGE(TAG, "failed to create the state lock");
            return ESP_ERR_NO_MEM;
        }
    }
    if (!s_mailbox) {
        s_mailbox = xQueueCreate(LED_MAILBOX_LEN, sizeof(event_t));
        if (!s_mailbox) {
            ESP_LOGE(TAG, "failed to create the mailbox");
            return ESP_ERR_NO_MEM;
        }
    }

    /* Seed from the documented factory values so the first tick logs no spurious
       "mode/colour changed" line; reload_config() overwrites them. */
    s_mode           = SVC_LED_MODE_OFF;
    s_color          = SVC_CONFIG_LED_COLOR_DEFAULT;
    s_brightness     = (uint8_t)SVC_CONFIG_LED_BRIGHTNESS_DEFAULT;
    s_cycle_enabled  = false;
    s_cycle_step     = 0;
    s_cycle_next_ms  = 0;
    s_cycle_period_s = SVC_CONFIG_LED_CYCLE_PERIOD_DEFAULT;
    for (int i = 0; i < SVC_LED_PALETTE_COUNT; i++) {
        s_palette[i] = s_palette_default[i];
    }
    s_manual_on_min  = (uint16_t)SVC_CONFIG_LED_MANUAL_ON_MIN_DEFAULT;
    s_manual_off_min = (uint16_t)SVC_CONFIG_LED_MANUAL_OFF_MIN_DEFAULT;
    s_window_dirty   = true;
    memset(&s_pub, 0, sizeof(s_pub));

    /* Subscribe before the task exists: event_bus_subscribe() is documented as
       not thread-safe against event_bus_dispatch(). */
    if (!event_bus_subscribe(s_mailbox, EVENT_PRAYER_TIMES_UPDATED)) {
        ESP_LOGW(TAG, "subscribe(EVENT_PRAYER_TIMES_UPDATED) failed -- "
                      "window recompute falls back to the 30 s tick");
    }
    if (!event_bus_subscribe(s_mailbox, EVENT_TIME_DATE_CHANGED)) {
        ESP_LOGW(TAG, "subscribe(EVENT_TIME_DATE_CHANGED) failed -- "
                      "midnight/DST rollover relies on the 30 s tick");
    }

    s_running = true;
    if (xTaskCreatePinnedToCore(led_task, "svc_led", LED_TASK_STACK, NULL,
                                LED_TASK_PRIO, &s_task, LED_TASK_CORE) != pdPASS) {
        ESP_LOGE(TAG, "failed to create task");
        s_running = false;
        return ESP_ERR_NO_MEM;
    }

    s_started = true;
    ESP_LOGI(TAG, "started");
    return ESP_OK;
}

esp_err_t svc_led_set_mode(svc_led_mode_t mode)
{
    if ((unsigned)mode >= (unsigned)SVC_LED_MODE_COUNT) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t err = svc_config_set_led_mode((svc_config_led_mode_t)mode);
    wake_task();
    return err;
}

esp_err_t svc_led_set_color(uint8_t r, uint8_t g, uint8_t b)
{
    uint32_t rgb = ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;

    /* 0x000000 is not a colour: it means OFF, which is a mode. */
    if (rgb == 0u) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t err = svc_config_set_led_color(rgb);
    wake_task();
    return err;
}

esp_err_t svc_led_set_brightness(uint8_t percent)
{
    /* Rejected before the config layer sees it: a caller bug is reported, not
       clamped into a different level. */
    if (percent > 100u) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t err = svc_config_set_led_brightness(percent);
    wake_task();
    return err;
}

esp_err_t svc_led_set_cycle_enable(bool enabled)
{
    esp_err_t err = svc_config_set_led_cycle(enabled);
    wake_task();
    return err;
}

esp_err_t svc_led_set_palette_entry(uint8_t index, uint8_t r, uint8_t g, uint8_t b)
{
    uint32_t rgb = ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;

    /* The count is fixed geometry, not preference: svc_led interpolates
       SVC_LED_PALETTE_COUNT segments, so an index past the end is a caller bug
       and never a reason to grow the loop. A component above 255 cannot be
       expressed by these uint8_t parameters; the equivalent guard is in
       svc_config_set_led_palette_entry(), which takes 0xRRGGBB and rejects
       anything above 0xFFFFFF. Black is rejected for the same reason as in
       svc_led_set_color(): a black entry would blank a whole segment. */
    if (index >= SVC_LED_PALETTE_COUNT) {
        return ESP_ERR_INVALID_ARG;
    }
    if (rgb == 0u) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t err = svc_config_set_led_palette_entry(index, rgb);
    wake_task();
    return err;
}

esp_err_t svc_led_set_cycle_period_s(uint32_t period_s)
{
    /* Rejected before the config layer sees it: a caller bug is reported, not
       clamped into a different cadence. */
    if (period_s < SVC_CONFIG_LED_CYCLE_PERIOD_MIN_S
        || period_s > SVC_CONFIG_LED_CYCLE_PERIOD_MAX_S) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t err = svc_config_set_led_cycle_period_s(period_s);
    wake_task();
    return err;
}

esp_err_t svc_led_get_state(svc_led_state_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_started || !s_state_lock) {
        return ESP_ERR_INVALID_STATE;
    }

    if (xSemaphoreTake(s_state_lock, pdMS_TO_TICKS(100)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    *out = s_pub;
    xSemaphoreGive(s_state_lock);
    return ESP_OK;
}



