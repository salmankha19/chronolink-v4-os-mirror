/*
 * svc_backlight.c
 *
 * ChronoLink V4 OS -- LCD backlight level (service, layer 5). See
 * svc_backlight.h for the contract.
 *
 * Two modes, one owner of the pad:
 *
 *   MANUAL  `backlight_percent`, applied synchronously: set_percent() writes the
 *           LEDC duty and persists the key in one call, so POST /api/config
 *           dims the panel inside the request.
 *   AUTO    one low-priority task: a 5 s lux sample (sensor_get_light(), i.e.
 *           the HIL -- there is no I2C code here), EMA smoothing, lux ->
 *           percent through the clamped log curve, then a <= 5 %/s slew toward
 *           the target with a 3 % deadband on target moves.
 *
 * The four things that are easy to get wrong, all handled below:
 *
 *   1. `hil_backlight_init()` leaves the channel at duty 0. If the boot path
 *      returned without writing a level the panel would stay dark for the
 *      whole uptime and look exactly like a broken display. start() therefore
 *      applies a level before it returns, on every path that has a live
 *      channel.
 *   2. The level must be one number in one place. It is persisted in
 *      svc_config (`backlight_percent`) and applied here, never cached
 *      separately in a way that could drift: set_percent() writes the config
 *      key and the duty from the same argument.
 *   3. AUTO must not leave a stale manual number behind. Switching AUTO off
 *      seeds `backlight_percent` from the duty that is on the pad *now*, so
 *      taking over never moves the panel.
 *   4. A failed lux read is "no information", not "dark". The target is held
 *      and the failure is logged at svc_led's slow cadence.
 *
 * Units: the slew and the deadband work in millipercent (0..100000) while every
 * level that reaches the pad is a whole percent (that is the duty resolution).
 * 5 %/s is exactly 5 millipercent per millisecond, so the budget for a tick is
 * `elapsed_ms * 5` -- no accumulator, no drift, and a starved task is capped
 * instead of jumping.
 */
#include "svc_backlight.h"

#include "backlight_api.h"
#include "sensor_api.h"     /* AUTO mode: the lux reading, through the HIL */
#include "svc_config.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <math.h>

static const char *TAG = "svc_backlight";

/* The one AUTO task. Idle+1 on core 0 -- the same shape as svc_led and
   svc_touch: the backlight must never compete with the RTC, the scheduler or
   the display, and a starved ramp is cosmetic, not functional. */
#define BL_TASK_STACK            3072
#define BL_TASK_PRIO             (tskIDLE_PRIORITY + 1)
#define BL_TASK_CORE             0

/* Config re-read cadence. This is the "a switch applies within ~1 s" guarantee
   for a writer that goes straight to svc_config; the service setters also wake
   the task, so the normal path is immediate. */
#define BL_CFG_POLL_MS           1000u

#define BL_RAMP_TICK_MS          200u      /* slew re-evaluation: 1 % per tick */
#define BL_RAMP_CATCHUP_MS       1000u     /* a stalled task resumes at the cap */

#define BL_MP_FULL               100000u   /* 100.000 % */
#define BL_DEADBAND_MP           ((uint32_t)SVC_BACKLIGHT_AUTO_DEADBAND_PCT * 1000u)
#define BL_LUX_FAIL_LOG_EVERY    60u       /* one line per 5 min, like svc_led */

/* True once hil_backlight_init() has succeeded: the LEDC channel owns the pad
   and accepts levels. False means this board has no driven backlight (or the
   peripheral refused), so set_percent() only persists. Written once, at boot. */
static bool s_ready = false;

/* Cross-task state: the task owns the ramp, the two setters run on svc_http's
   task, and both read what the other wrote. Behind one mutex, with the
   lock_take()/lock_give() shape svc_config uses. No HIL, NVS or logging call is
   ever made while it is held, and the windows are a handful of instructions.

   `s_auto` is the mode that is *effective right now*: set_percent() consults it
   to decide whether it may touch the pad. svc_backlight_set_auto() writes it as
   soon as the key is persisted, so a POST that switches auto off and sets a
   level in the same request is ordered correctly; the task writes it from config
   on every reload, which is what covers a writer that bypassed the setter. */
static SemaphoreHandle_t s_lock       = NULL;
static bool              s_auto       = false;  /* AUTO owns the panel */
static uint32_t          s_applied_mp = 0;      /* what the pad is driven at */
static uint32_t          s_target_mp  = 0;      /* where the ramp is heading */

/* A hint, not protected state: the setters set it, the task clears it at the
   start of a reload. A lost set costs one poll interval (<= 1 s); a lost clear
   costs one redundant config read. Neither is worth a lock, and `volatile` is
   what keeps the compiler from caching it in a register across the loop. */
static volatile bool     s_cfg_dirty  = false;

/* Task-owned (one writer, one reader): deliberately unlocked. */
static TaskHandle_t s_task           = NULL;
static bool         s_auto_seen      = false;  /* mode the task last reconciled */
static uint32_t     s_last_cfg_ms    = 0;
static uint32_t     s_last_sample_ms = 0;
static uint32_t     s_last_ramp_ms   = 0;
static float        s_lux_ema        = 0.0f;
static bool         s_lux_seeded     = false;
static uint32_t     s_lux_fails      = 0;

static void backlight_task(void *arg);

static uint32_t now_ms(void)
{
    return (uint32_t)(xTaskGetTickCount() * (TickType_t)portTICK_PERIOD_MS);
}

static bool lock_take(void)
{
    if (!s_lock) return false;
    return xSemaphoreTake(s_lock, pdMS_TO_TICKS(50)) == pdTRUE;
}

static void lock_give(void)
{
    xSemaphoreGive(s_lock);
}

/* Snapshot of the shared state. Returns false only when the mutex is missing or
   contended; the caller then does nothing this tick rather than guessing. */
static bool state_read(bool *auto_on, uint32_t *applied_mp, uint32_t *target_mp)
{
    if (!lock_take()) return false;

    if (auto_on)    *auto_on    = s_auto;
    if (applied_mp) *applied_mp = s_applied_mp;
    if (target_mp)  *target_mp  = s_target_mp;
    lock_give();
    return true;
}

esp_err_t svc_backlight_start(void)
{
    if (s_ready) {
        return ESP_OK;   /* idempotent: leave the level where it is */
    }

    /* Created before anything can reach the setters. A failure here is fatal to
       the service only -- no panel level and no mode, but boot continues. */
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutex();
        if (!s_lock) {
            ESP_LOGE(TAG, "cannot create the state mutex -- backlight unavailable");
            return ESP_ERR_NO_MEM;
        }
    }

    if (!hil_backlight_init()) {
        ESP_LOGE(TAG, "hil_backlight_init() failed -- no backlight on this board, "
                      "panel stays dark; the clock keeps running");
        return ESP_ERR_NOT_SUPPORTED;
    }

    /* Duty is 0 right now, so the panel is dark at this instant. Read the
       persisted level and write it immediately -- every path below ends in a
       hil_backlight_set() call. */
    uint8_t  percent     = (uint8_t)SVC_CONFIG_BACKLIGHT_PERCENT_DEFAULT;
    bool     from_config = false;
    bool     auto_on     = false;
    svc_config_t cfg;

    esp_err_t cfg_err = svc_config_get(&cfg);
    if (cfg_err == ESP_OK) {
        percent     = cfg.backlight_percent;
        auto_on     = cfg.auto_brightness;
        from_config = true;
    } else {
        /* Not fatal: the default is a lit panel, which is what a board with no
           saved config (or a dead NVS) should show. */
        ESP_LOGW(TAG, "svc_config_get() failed (%s) -- using the default level",
                 esp_err_to_name(cfg_err));
    }

    /* Defence in depth: svc_config validates on load and on write, but a level
       above 100 here would mean a schema bug, and the duty must not inherit it. */
    if (percent > SVC_BACKLIGHT_PERCENT_MAX) {
        ESP_LOGW(TAG, "level %u%% out of range -- clamping to %u%%",
                 (unsigned)percent, (unsigned)SVC_BACKLIGHT_PERCENT_MAX);
        percent = (uint8_t)SVC_BACKLIGHT_PERCENT_MAX;
    }

    if (!hil_backlight_set(percent)) {
        ESP_LOGE(TAG, "hil_backlight_set(%u) failed -- panel stays dark",
                 (unsigned)percent);
        return ESP_FAIL;
    }

    s_ready      = true;
    s_applied_mp = (uint32_t)percent * 1000u;
    s_target_mp  = s_applied_mp;
    s_auto       = auto_on;      /* no task yet: written before it exists */
    s_auto_seen  = auto_on;

    ESP_LOGI(TAG, "backlight at %u%% (%s level), mode %s", (unsigned)percent,
             from_config ? "persisted" : "default", auto_on ? "auto" : "manual");

    /* One task, both modes. In MANUAL it is what applies a level written
       straight into svc_config by a writer that never called set_percent(),
       which keeps "config is the single source of truth" true either way. */
    if (xTaskCreatePinnedToCore(backlight_task, "backlight", BL_TASK_STACK, NULL,
                                BL_TASK_PRIO, &s_task, BL_TASK_CORE) != pdPASS) {
        ESP_LOGE(TAG, "failed to create task -- AUTO unavailable, manual level kept");
        s_task = NULL;
    }

    return ESP_OK;
}

esp_err_t svc_backlight_set_percent(uint8_t percent)
{
    /* Reject, do not clamp: a caller that sends 101 has a bug (or a hand-edited
       JSON body) and silently turning it into 100 would hide it. */
    if (percent > SVC_BACKLIGHT_PERCENT_MAX) {
        ESP_LOGW(TAG, "rejected level %u%%: valid range is %u..%u",
                 (unsigned)percent,
                 (unsigned)SVC_BACKLIGHT_PERCENT_MIN,
                 (unsigned)SVC_BACKLIGHT_PERCENT_MAX);
        return ESP_ERR_INVALID_ARG;
    }

    /* AUTO owns the pad. Store the number -- it is the level the panel returns
       to the moment AUTO is switched off -- and leave the ramp alone, so a
       slider write can never tug against the sensor. `s_auto` is read without
       the mutex on purpose: it is a single byte written by one task, and the
       worst case of a stale read is that this call applies a level the task
       overwrites a few milliseconds later. */
    if (s_auto) {
        esp_err_t auto_err = svc_config_set_backlight_percent(percent);
        if (auto_err != ESP_OK) {
            ESP_LOGW(TAG, "%u%% not persisted: %s", (unsigned)percent,
                     esp_err_to_name(auto_err));
        } else {
            ESP_LOGI(TAG, "%u%% stored for when AUTO is switched off", (unsigned)percent);
        }
        return auto_err;
    }

    /* Hardware first, then NVS. The panel is the observable effect, and keeping
       it responsive matters more than the write order: a dead NVS must not stop
       the user from dimming the screen. The level is only "lost" at the next
       reboot, and the error below tells the caller that. */
    if (s_ready) {
        if (!hil_backlight_set(percent)) {
            ESP_LOGE(TAG, "hil_backlight_set(%u) failed", (unsigned)percent);
            return ESP_FAIL;
        }
    } else {
        /* No backlight on this board (or LEDC init failed): store the value
           anyway so a reflash onto a working board comes up at the intended
           level instead of the default. */
        ESP_LOGD(TAG, "no live backlight channel; storing %u%% only",
                 (unsigned)percent);
    }

    if (lock_take()) {
        s_applied_mp = (uint32_t)percent * 1000u;
        s_target_mp  = s_applied_mp;   /* a manual level is not a ramp */
        lock_give();
    }

    esp_err_t err = svc_config_set_backlight_percent(percent);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "%u%% applied but not persisted: %s",
                 (unsigned)percent, esp_err_to_name(err));
    }
    return err;
}

uint8_t svc_backlight_get_percent(void)
{
    uint32_t mp = 0;

    if (!state_read(NULL, &mp, NULL)) {
        return 0;   /* mutex gone: nothing has been applied */
    }
    return (uint8_t)((mp + 500u) / 1000u);
}

/* ==========================================================================
 * AUTO mode (room light)
 *
 * Everything below runs on the "backlight" task, except the two setters at the
 * end. The chain is: sample -> smooth -> curve -> deadband -> target, and then
 * a separate slew that walks the applied level to the target at <= 5 %/s.
 * Splitting "what the light says" from "how fast the panel may move" is what
 * makes a cover/uncover look like a dimmer and a noisy sensor look like nothing.
 * ========================================================================== */

/*
 * lux -> percent. Log interpolation between two anchors, clamped at both ends:
 *
 *     pct = FLOOR + (100 - FLOOR) * (log10(lux) - log10(LUX_FLOOR))
 *                                 / (log10(LUX_CEIL) - log10(LUX_FLOOR))
 *
 * Log rather than linear because the panel's duty is roughly linear in emitted
 * light while perceived brightness is roughly logarithmic in it, and because a
 * room's usable range spans two decades. The anchors are the only calibration
 * knob (see the constants in svc_backlight.h).
 */
float svc_backlight_auto_percent_for_lux(float lux)
{
    const float pct_floor = (float)SVC_BACKLIGHT_AUTO_PCT_FLOOR;
    const float pct_span  = (float)SVC_BACKLIGHT_PERCENT_MAX - pct_floor;
    float       log_span;
    float       f;

    /* NaN-safe by construction: every comparison against NaN is false, so a NaN
       or a negative reading lands on the floor instead of poisoning a duty. */
    if (!(lux > SVC_BACKLIGHT_AUTO_LUX_FLOOR)) return pct_floor;
    if (lux >= SVC_BACKLIGHT_AUTO_LUX_CEIL)    return (float)SVC_BACKLIGHT_PERCENT_MAX;

    log_span = log10f(SVC_BACKLIGHT_AUTO_LUX_CEIL) - log10f(SVC_BACKLIGHT_AUTO_LUX_FLOOR);
    f        = (log10f(lux) - log10f(SVC_BACKLIGHT_AUTO_LUX_FLOOR)) / log_span;

    if (f < 0.0f) f = 0.0f;
    if (f > 1.0f) f = 1.0f;
    return pct_floor + pct_span * f;
}

/*
 * Drive the pad to `mp` (millipercent) and record it. Levels are quantized to
 * whole percent -- that is the duty resolution, and quantizing is what lets a
 * ramp terminate exactly instead of dithering on a fraction forever.
 *
 * `snap_target` pins the ramp target here too: every MANUAL path uses it, the
 * slew itself does not. A HIL failure leaves the state and the target alone, so
 * the next tick retries instead of pretending the write landed.
 */
static void write_level(uint32_t mp, bool snap_target)
{
    uint8_t pct;

    if (mp > BL_MP_FULL) mp = BL_MP_FULL;
    pct = (uint8_t)((mp + 500u) / 1000u);
    if (pct > SVC_BACKLIGHT_PERCENT_MAX) pct = (uint8_t)SVC_BACKLIGHT_PERCENT_MAX;

    if (!hil_backlight_set(pct)) {
        ESP_LOGE(TAG, "hil_backlight_set(%u) failed -- holding the level", (unsigned)pct);
        return;
    }

    if (lock_take()) {
        s_applied_mp = (uint32_t)pct * 1000u;   /* what the pad really shows */
        if (snap_target) s_target_mp = s_applied_mp;
        lock_give();
    }
}

/* One lux sample: EMA, curve, deadband. A failed read holds the target -- a
   missing or broken sensor is never read as darkness (svc_led's rule, same
   reason: a lamp or a panel that goes dark because I2C glitched is worse than
   one that stays put). */
static void sample_lux(void)
{
    float    lux = 0.0f;
    float    want_f;
    uint8_t  want;
    uint32_t want_mp;
    uint32_t target = 0;
    int32_t  delta;
    int      lux10;

    if (!sensor_get_light(&lux)) {
        s_lux_fails++;
        if (((s_lux_fails - 1u) % BL_LUX_FAIL_LOG_EVERY) == 0u) {
            ESP_LOGW(TAG, "lux read failed (%lu) -- holding %u%%",
                     (unsigned long)s_lux_fails, (unsigned)svc_backlight_get_percent());
        }
        return;
    }
    s_lux_fails = 0;

    if (!s_lux_seeded) {
        s_lux_ema    = lux;      /* seed from a real reading: no 0 -> lux step */
        s_lux_seeded = true;
    } else {
        s_lux_ema += SVC_BACKLIGHT_AUTO_EMA_ALPHA * (lux - s_lux_ema);
    }

    want_f = svc_backlight_auto_percent_for_lux(s_lux_ema);
    want   = (uint8_t)(want_f + 0.5f);       /* whole percent, the duty resolution */
    if (want < (uint8_t)SVC_BACKLIGHT_AUTO_PCT_FLOOR) {
        want = (uint8_t)SVC_BACKLIGHT_AUTO_PCT_FLOOR;
    }
    if (want > SVC_BACKLIGHT_PERCENT_MAX) {
        want = (uint8_t)SVC_BACKLIGHT_PERCENT_MAX;
    }
    want_mp = (uint32_t)want * 1000u;

    if (!state_read(NULL, NULL, &target)) {
        return;
    }

    delta = (int32_t)want_mp - (int32_t)target;
    if (delta <= (int32_t)BL_DEADBAND_MP && delta >= -(int32_t)BL_DEADBAND_MP) {
        return;                              /* inside the deadband: no move */
    }

    if (lock_take()) {
        s_target_mp = want_mp;
        lock_give();
    }

    /* No %f in this newlib build: tenths as an integer, like svc_led. */
    lux10 = (int)(s_lux_ema * 10.0f + 0.5f);
    ESP_LOGI(TAG, "lux %d.%d lx -> target %u%% (was %u%%)",
             lux10 / 10, lux10 % 10, (unsigned)want,
             (unsigned)((target + 500u) / 1000u));
}


/* Walk the applied level toward the target at <= 5 %/s. 5 %/s is exactly 5
   millipercent per millisecond, so the budget for an interval is
   `elapsed_ms * 5`: no accumulator and no drift. A long stall is capped at
   BL_RAMP_CATCHUP_MS so a starved task resumes smoothly instead of jumping. */
static void ramp_step(uint32_t mono)
{
    uint32_t applied = 0;
    uint32_t target  = 0;
    uint32_t elapsed;
    uint32_t budget;
    uint32_t distance;
    uint32_t step;

    if (!state_read(NULL, &applied, &target)) {
        return;
    }

    if (applied == target) {
        s_last_ramp_ms = mono;      /* at rest: the next move starts here */
        return;
    }

    elapsed = mono - s_last_ramp_ms;
    if (elapsed < BL_RAMP_TICK_MS) {
        return;
    }
    if (elapsed > BL_RAMP_CATCHUP_MS) {
        elapsed = BL_RAMP_CATCHUP_MS;
    }
    s_last_ramp_ms = mono;

    budget   = elapsed * SVC_BACKLIGHT_RAMP_PCT_PER_S;
    distance = (target > applied) ? (target - applied) : (applied - target);
    step     = (budget < distance) ? budget : distance;

    if (step == 0u) {
        return;
    }

    write_level((target > applied) ? (applied + step) : (applied - step), false);
}


/*
 * Re-read svc_config. Two jobs, and the order matters:
 *
 *   1. A mode change. Entering AUTO starts the ramp where the pad is (no jump)
 *      and forces a sample on this very iteration; leaving AUTO seeds
 *      `backlight_percent` from the pad, so the manual level the UI inherits is
 *      the brightness already on the screen and nothing moves.
 *   2. In MANUAL, reconcile: apply `backlight_percent` when it does not match
 *      the pad. That covers a writer that bypassed set_percent() -- a direct
 *      svc_config_set_backlight_percent() call, or a save that arrived before
 *      start() -- and it must not run on a flip tick, where `cfg` is stale by
 *      the time the seed has been written.
 */
static void reload_config(uint32_t mono)
{
    svc_config_t cfg;
    esp_err_t    err;
    bool         now_auto;
    uint32_t     applied = 0;

    s_cfg_dirty   = false;
    s_last_cfg_ms = mono;

    err = svc_config_get(&cfg);
    if (err != ESP_OK) {
        /* A dead config read must not change the mode or the level: the panel
           keeps doing what it was doing and the 1 Hz poll tries again. */
        ESP_LOGW(TAG, "config read failed (%s) -- holding level and mode",
                 esp_err_to_name(err));
        return;
    }

    if (!state_read(NULL, &applied, NULL)) {
        return;
    }
    now_auto = cfg.auto_brightness;

    /* Flip relative to what the *task* last reconciled, not to s_auto: the
       setter already moved s_auto on the caller's thread, and the one-off work
       below (reseed the EMA, force a sample, seed the manual level) must still
       happen exactly once per real mode change. */
    if (now_auto != s_auto_seen) {
        s_auto_seen = now_auto;

        if (now_auto) {
            if (lock_take()) {
                s_auto      = true;
                s_target_mp = s_applied_mp;   /* start the ramp where the pad is */
                lock_give();
            }
            s_lux_seeded     = false;         /* reseed the EMA from a live read */
            s_lux_fails      = 0;
            s_last_sample_ms = mono - SVC_BACKLIGHT_AUTO_SAMPLE_MS;  /* sample now */
            /* MANUAL never calls ramp_step(), so this can be hours stale and the
               first tick would spend the whole catch-up cap as a 5 % jump. */
            s_last_ramp_ms   = mono;
            ESP_LOGI(TAG, "auto ON: %u ms lux cadence, ramp <= %u %%/s, %u %% deadband",
                     (unsigned)SVC_BACKLIGHT_AUTO_SAMPLE_MS,
                     (unsigned)SVC_BACKLIGHT_RAMP_PCT_PER_S,
                     (unsigned)SVC_BACKLIGHT_AUTO_DEADBAND_PCT);
        } else {
            uint8_t pct = (uint8_t)((applied + 500u) / 1000u);

            if (lock_take()) {
                s_auto      = false;
                s_target_mp = s_applied_mp;   /* stop the ramp where it is */
                lock_give();
            }

            /* Seed the manual level from the duty on the pad, and only when it
               differs: a mode flip must not cost an NVS cycle for nothing. No
               duty write here -- the pad is already at that level. */
            if (cfg.backlight_percent != pct) {
                esp_err_t seed_err = svc_config_set_backlight_percent(pct);
                if (seed_err != ESP_OK) {
                    ESP_LOGW(TAG, "could not seed backlight_percent=%u: %s",
                             (unsigned)pct, esp_err_to_name(seed_err));
                }
            }
            ESP_LOGI(TAG, "auto OFF: manual level %u%% (seeded from the panel)",
                     (unsigned)pct);
        }
        return;
    }

    /* No flip: config stays authoritative. Writing s_auto here is what makes a
       direct svc_config_set_auto_brightness() call -- one that never went
       through the setter -- take effect within a second. */
    if (lock_take()) {
        s_auto = now_auto;
        lock_give();
    }

    if (!now_auto) {
        uint32_t want_mp = (uint32_t)cfg.backlight_percent * 1000u;

        if (want_mp != applied) {
            ESP_LOGI(TAG, "manual level %u%% from config (pad had %u%%)",
                     (unsigned)cfg.backlight_percent,
                     (unsigned)((applied + 500u) / 1000u));
            write_level(want_mp, true);
        }
    }
}


/* How long the task may sleep: bounded by the config poll, the next lux sample
   and the ramp tick, whichever comes first. A mode switch therefore lands in
   ~1 s even with no notification (one arrives in the normal path), and the ramp
   steps every 200 ms while it is moving. */
static uint32_t next_wait_ms(uint32_t mono, bool auto_on, bool moving)
{
    uint32_t wait    = BL_CFG_POLL_MS;
    uint32_t elapsed;
    uint32_t left;

    if (!auto_on) {
        return wait;
    }

    elapsed = mono - s_last_sample_ms;
    left    = (elapsed >= SVC_BACKLIGHT_AUTO_SAMPLE_MS)
                  ? 1u
                  : (SVC_BACKLIGHT_AUTO_SAMPLE_MS - elapsed);
    if (left < wait) {
        wait = left;
    }

    if (moving) {
        elapsed = mono - s_last_ramp_ms;
        left    = (elapsed >= BL_RAMP_TICK_MS) ? 1u : (BL_RAMP_TICK_MS - elapsed);
        if (left < wait) {
            wait = left;
        }
    }

    return (wait < 1u) ? 1u : wait;
}

/*
 * The one task. It does nothing expensive: one config read per second, one lux
 * read per 5 s, and a duty write only while the ramp is moving. Measured shape:
 * ~0.05 % CPU, of which almost all is the I2C transaction every 5 s.
 *
 * It blocks on a task notification rather than a fixed delay, so the two setters
 * wake it the instant a mode changes; the timeout is the poll bound for
 * everything else.
 */
static void backlight_task(void *arg)
{
    bool     auto_on = false;
    uint32_t mono;

    (void)arg;

    mono = now_ms();

    s_last_cfg_ms    = mono;
    s_last_sample_ms = mono;
    s_last_ramp_ms   = mono;
    s_cfg_dirty      = true;   /* read the mode before deciding anything */

    ESP_LOGI(TAG, "task started (prio %d, core %d, %u ms lux cadence)",
             BL_TASK_PRIO, BL_TASK_CORE, (unsigned)SVC_BACKLIGHT_AUTO_SAMPLE_MS);

    /* Booted straight into AUTO: sample now instead of after a full cadence, so
       the persisted manual level is on screen for one ramp start, not 5 s. */
    if (state_read(&auto_on, NULL, NULL) && auto_on) {
        s_last_sample_ms = mono - SVC_BACKLIGHT_AUTO_SAMPLE_MS;
    }

    for (;;) {
        uint32_t applied = 0;
        uint32_t target  = 0;
        uint32_t wait;

        mono = now_ms();

        if (s_cfg_dirty || (mono - s_last_cfg_ms) >= BL_CFG_POLL_MS) {
            reload_config(mono);
        }

        if (!state_read(&auto_on, &applied, &target)) {
            vTaskDelay(pdMS_TO_TICKS(BL_CFG_POLL_MS));
            continue;
        }

        if (auto_on) {
            if ((mono - s_last_sample_ms) >= SVC_BACKLIGHT_AUTO_SAMPLE_MS) {
                s_last_sample_ms = mono;
                sample_lux();
            }
            ramp_step(mono);
            /* A sample or a ramp step may have moved both numbers, so re-read
               before deciding how long to sleep. */
            (void)state_read(NULL, &applied, &target);
        }

        wait = next_wait_ms(mono, auto_on, applied != target);
        (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait));
    }
}

/*
 * Switch AUTO on or off. The persist comes first: `auto_brightness` in
 * svc_config is the source of truth the task reconciles against, so a persist
 * failure is reported rather than papered over.
 *
 * On success the effective flag is set here, before returning, because the
 * caller's next call may be svc_backlight_set_percent() in the same request and
 * it must see the new mode (a save that switches auto off and picks a level is
 * ordered "mode first, level second" -- see svc_http). The one-off work that
 * belongs to a flip (reseed the EMA, force a sample, seed the manual level) is
 * still done by the task, which is woken here.
 *
 * On a persist failure nothing local changes and the task will do whatever the
 * (already updated) svc_config cache says within a second -- one writer of
 * policy, no fight between the two callers.
 */
esp_err_t svc_backlight_set_auto(bool enabled)
{
    esp_err_t err = svc_config_set_auto_brightness(enabled);

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "auto=%d not persisted (%s) -- deferring to the config cache",
                 (int)enabled, esp_err_to_name(err));
        return err;
    }

    if (lock_take()) {
        s_auto = enabled;
        lock_give();
    }

    /* Re-read at once: the flip work runs on the task, and the notification is
       what makes the switch apply in milliseconds instead of at the next 1 Hz
       poll. */
    s_cfg_dirty = true;
    if (s_task) {
        (void)xTaskNotifyGive(s_task);
    }
    return err;
}

bool svc_backlight_get_auto(void)
{
    bool auto_on = false;

    if (s_task && state_read(&auto_on, NULL, NULL)) {
        return auto_on;
    }

    /* No task (no backlight channel on this board): the persisted key is the
       only truth there is. */
    svc_config_t cfg;
    if (svc_config_get(&cfg) == ESP_OK) {
        return cfg.auto_brightness;
    }
    return false;
}

