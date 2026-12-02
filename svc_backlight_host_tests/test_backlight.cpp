/*
 * test_backlight.cpp
 *
 * Host-side checks for components/svc_backlight (service, layer 5): the AUTO
 * lux curve, the slew-limited ramp, the 3 % deadband, the AUTO <-> MANUAL
 * handover, the "a failed read is not darkness" rule and the stale-ramp guard
 * on entering AUTO -- all without hardware, without ESP-IDF and without NVS.
 *
 * The Makefile compiles the real svc_backlight.c (as C) and links it against
 * the doubles below, so nothing in this file re-implements the policy: every
 * number asserted here comes out of the service through its public API.
 *
 * Driving the task. backlight_task() is a `for (;;)` that blocks in
 * ulTaskNotifyTake(). The stub advances a virtual millisecond clock by one
 * ramp tick (200 ms) per call and longjmps out of the task after the requested
 * number of iterations, which turns "run the real loop for N ticks" into
 * run_task(N). g_max_delta records the largest |duty step| seen inside a run,
 * which is how the <= 5 %/s slew limit (1 % per 200 ms) is measured.
 *
 * Output: ok / FAIL lines and the summary go to stdout; the service's own
 * ESP_LOG lines go to stderr (stubs/esp_log.h), so the result stays readable.
 */
#include <stdio.h>
#include <string.h>
#include <setjmp.h>
#include <stdint.h>

#include "svc_backlight.h"
#include "backlight_api.h"
#include "sensor_api.h"
#include "svc_config.h"
#include "freertos/FreeRTOS.h"

/* ---- doubles ----------------------------------------------------------- */

static svc_config_t g_cfg;             /* the "NVS" the service reads/writes  */

static int   g_duty_writes = 0;        /* hil_backlight_set() calls so far    */
static int   g_last_duty   = -1;       /* level on the pad, -1 = never set    */
static float g_lux         = 50.0f;    /* what the VEML7700 would report      */
static bool  g_lux_ok      = true;

/* Virtual clock and the one-shot task driver. */
static uint64_t g_now        = 0;      /* ms since boot                       */
static int      g_iter       = 0;
static int      g_iter_max   = 0;
static int      g_max_delta  = 0;      /* largest |duty step| inside a run    */
static int      g_prev_duty  = -1;
static int      g_run_writes = 0;      /* writes performed inside a run       */
static void   (*g_task_fn)(void *) = NULL;
static jmp_buf  g_jmp;

static int g_checks = 0;               /* expect() calls                      */
static int fails    = 0;

extern "C" {

esp_err_t svc_config_get(svc_config_t *out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    *out = g_cfg;
    return ESP_OK;
}

esp_err_t svc_config_set_backlight_percent(uint8_t percent)
{
    g_cfg.backlight_percent = percent;
    return ESP_OK;
}

esp_err_t svc_config_set_auto_brightness(bool enabled)
{
    g_cfg.auto_brightness = enabled;
    return ESP_OK;
}

bool hil_backlight_init(void) { return true; }

bool hil_backlight_set(uint8_t percent)
{
    g_duty_writes++;
    g_last_duty = (int)percent;
    return true;
}

bool hil_backlight_off(void) { return hil_backlight_set(0u); }

bool sensor_get_light(float *lux)
{
    if (!g_lux_ok) { if (lux) *lux = 0.0f; return false; }
    if (lux) *lux = g_lux;
    return true;
}

TickType_t xTaskGetTickCount(void) { return (TickType_t)g_now; }

void vTaskDelay(TickType_t ticks) { (void)ticks; }

BaseType_t xTaskCreatePinnedToCore(void (*fn)(void *), const char *name,
                                   uint32_t stack, void *arg, unsigned prio,
                                   TaskHandle_t *out, int core)
{
    (void)name; (void)stack; (void)arg; (void)prio; (void)core;
    g_task_fn = fn;
    if (out) *out = (TaskHandle_t)1;
    return pdPASS;
}

uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t ticks)
{
    (void)clear; (void)ticks;

    /* One iteration of backlight_task() has just completed: account for it. */
    if (g_last_duty >= 0 && g_prev_duty >= 0) {
        int d = g_last_duty - g_prev_duty;
        if (d < 0) d = -d;
        if (d > g_max_delta) g_max_delta = d;
    }
    g_prev_duty = g_last_duty;

    if (g_iter >= g_iter_max) longjmp(g_jmp, 1);

    g_iter++;
    if (g_iter >= g_iter_max) longjmp(g_jmp, 1);   /* run_task(n) = n bodies */
    g_now += 200;                 /* every wait cost one ramp tick */
    return 0;
}

BaseType_t xTaskNotifyGive(TaskHandle_t task) { (void)task; return 1; }

SemaphoreHandle_t xSemaphoreCreateMutex(void) { return (SemaphoreHandle_t)1; }

BaseType_t xSemaphoreTake(SemaphoreHandle_t sem, TickType_t ticks)
{
    (void)sem; (void)ticks;
    return pdTRUE;
}

BaseType_t xSemaphoreGive(SemaphoreHandle_t sem) { (void)sem; return pdTRUE; }

} /* extern "C" */

/* Run the real backlight_task() loop for n iterations of 200 ms, then unwind
   out of it. */
static void run_task(int n)
{
    g_iter       = 0;
    g_iter_max   = n;
    g_max_delta  = 0;
    g_prev_duty  = g_last_duty;
    g_run_writes = g_duty_writes;
    if (setjmp(g_jmp) == 0) {
        g_task_fn(NULL);
        printf("FAIL task loop returned unexpectedly\n");
        fails++;
    }
}

/* ---- checks ------------------------------------------------------------ */

static void expect(bool ok, const char *what)
{
    g_checks++;
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) fails++;
}

int main(void)
{
    /* ---------- boot: start() lights the panel before it returns ---------- */
    memset(&g_cfg, 0, sizeof g_cfg);
    g_cfg.backlight_percent = SVC_CONFIG_BACKLIGHT_PERCENT_DEFAULT;  /* 100 */
    g_cfg.auto_brightness   = false;

    expect(svc_backlight_start() == ESP_OK, "start applies the persisted level");
    expect(g_last_duty == 100 && svc_backlight_get_percent() == 100,
           "boot level 100 % is on the pad");
    expect(svc_backlight_get_auto() == false, "boot mode is manual");

    /* ---------- the curve, exactly as documented in svc_backlight.h ------ */
    expect(svc_backlight_auto_percent_for_lux(0.0f)  == 10.0f, "0 lx -> 10 %");
    expect(svc_backlight_auto_percent_for_lux(-5.0f) == 10.0f, "negative lx -> 10 %");
    expect(svc_backlight_auto_percent_for_lux(1.0f)  == 10.0f, "1 lx -> 10 %");
    expect(svc_backlight_auto_percent_for_lux(10.0f) > 44.0f
           && svc_backlight_auto_percent_for_lux(10.0f) < 48.0f, "10 lx -> ~46 %");
    expect(svc_backlight_auto_percent_for_lux(100.0f) > 81.0f
           && svc_backlight_auto_percent_for_lux(100.0f) < 85.0f, "100 lx -> ~83 %");
    expect(svc_backlight_auto_percent_for_lux(300.0f)  == 100.0f, "300 lx -> 100 %");
    expect(svc_backlight_auto_percent_for_lux(5000.0f) == 100.0f, "5000 lx -> 100 %");
    {
        /* Monotonic non-decreasing across the range. */
        float prev = -1.0f;
        bool  mono = true;
        for (float l = 0.1f; l < 2000.0f; l += 0.7f) {
            float p = svc_backlight_auto_percent_for_lux(l);
            if (p < prev) { mono = false; break; }
            prev = p;
        }
        expect(mono, "curve is monotonic non-decreasing");
    }

    /* ---------- manual: an out-of-range level is refused, not clamped ---- */
    {
        int before = g_duty_writes;
        expect(svc_backlight_set_percent(101) == ESP_ERR_INVALID_ARG, "101 % rejected");
        expect(g_duty_writes == before, "no duty write on a rejected level");
    }
    expect(svc_backlight_set_percent(40) == ESP_OK, "40 % accepted");
    expect(g_last_duty == 40 && svc_backlight_get_percent() == 40,
           "40 % applied and read back");
    expect(g_cfg.backlight_percent == 40, "40 % persisted");

    /* ---------- AUTO on: a slider write must NOT move the pad ------------ */
    expect(svc_backlight_set_auto(true) == ESP_OK, "auto on accepted");
    {
        int before = g_duty_writes;
        expect(svc_backlight_set_percent(90) == ESP_OK, "slider accepted while auto is on");
        expect(g_duty_writes == before, "slider does not write the duty in AUTO");
        expect(g_cfg.backlight_percent == 90, "slider value stored for later");
    }
    expect(g_cfg.auto_brightness == true, "auto_brightness persisted");
    expect(svc_backlight_get_percent() == 40, "panel still on the AUTO level, not the slider");

    /* ---------- phase 2: AUTO drives the panel down to the 10 % floor ---- */
    g_lux = 0.2f;                  /* darkness: the curve clamps to 10 %     */
    run_task(140);                 /* 28 s of 200 ms ticks                   */
    printf("     after dark: duty %d in %d writes, max step %d %%\n",
           g_last_duty, g_duty_writes - g_run_writes, g_max_delta);
    expect(g_last_duty == 10, "AUTO dims to the 10 % floor");
    expect(g_max_delta <= 1, "no ramp step above 1 % per 200 ms (<= 5 %/s)");
    expect((g_duty_writes - g_run_writes) >= 25, "the dim was a ramp, not a jump");
    expect(svc_backlight_get_percent() == 10, "get_percent reports the AUTO level");
    expect(g_cfg.backlight_percent == 90, "AUTO does not touch the stored manual level");

    /* ---------- phase 3: the 3 % deadband holds against sensor noise ----- */
    g_lux = 1.13f;                 /* ~11-12 % on the curve: just above floor */
    {
        int writes_before = g_duty_writes;
        run_task(200);             /* 40 s: several samples, EMA fully settled */
        expect(g_last_duty == 10, "target inside the deadband does not move the panel");
        expect(g_duty_writes == writes_before, "no duty writes inside the deadband");
    }

    /* ---------- phase 4: auto -> manual seeds the level, no jump --------- */
    {
        int writes_before = g_duty_writes;
        expect(svc_backlight_set_auto(false) == ESP_OK, "auto off accepted");
        expect(svc_backlight_get_auto() == false, "auto off is effective immediately");
        run_task(3);
        expect(g_cfg.backlight_percent == 10, "manual level seeded from the panel");
        expect(g_duty_writes == writes_before, "switching auto off does not move the panel");
        expect(g_last_duty == 10, "panel still at the AUTO level");
    }

    /* ---------- phase 5: a manual level is applied inside the call ------- */
    expect(svc_backlight_set_percent(60) == ESP_OK, "manual 60 % accepted");
    expect(g_last_duty == 60, "manual level applies at once: no jump");
    run_task(3);
    expect(g_last_duty == 60, "no flip-back after the manual write");

    /* ---------- phase 6: brighten again on the same ramp ----------------- */
    expect(svc_backlight_set_auto(true) == ESP_OK, "auto back on");
    g_lux = 300.0f;                /* ceiling: 100 %                          */
    run_task(140);
    printf("     after bright: duty %d, max step %d %%\n", g_last_duty, g_max_delta);
    expect(g_last_duty == 100, "AUTO brightens to 100 %");
    expect(g_max_delta <= 1, "brightening obeys the same slew limit");

    /* ---------- phase 7: a dead sensor holds the level ------------------- */
    g_lux_ok = false;
    {
        int writes_before = g_duty_writes;
        run_task(140);
        expect(g_last_duty == 100, "a failed lux read holds the level");
        expect(g_duty_writes == writes_before, "no duty writes while the sensor is dead");
    }


    /* ---------- phase 8: a stale ramp must not jump on entering AUTO -----
       MANUAL never calls ramp_step(), so s_last_ramp_ms can be hours old when
       AUTO is switched on. Entering AUTO pins it to "now" (reload_config);
       without that the first tick spends the whole 1000 ms catch-up cap as a
       5 % step, which is the visible jump the handover exists to avoid. The
       long MANUAL stretch is simulated by moving the virtual clock on 10 min
       while the task is not iterating. */
    g_lux_ok = true;
    g_lux    = 0.2f;               /* target 10 %: a long way from 100 %      */
    {
        int writes_before = g_duty_writes;

        expect(svc_backlight_set_auto(false) == ESP_OK, "auto off before the idle");
        run_task(2);
        expect(g_last_duty == 100 && g_cfg.backlight_percent == 100,
               "10 min idle in MANUAL leaves the pad at 100 %");

        g_now += 600000u;          /* no loop iterations while MANUAL          */

        expect(svc_backlight_set_auto(true) == ESP_OK, "auto on after the idle");
        run_task(2);               /* one tick to engage, one to move 1 %     */
        printf("     on entry: duty %d, max step %d %% (after a 10 min idle)\n",
               g_last_duty, g_max_delta);
        expect(g_last_duty == 99, "first AUTO tick moves 1 %, not the catch-up cap");
        expect(g_max_delta <= 1, "entering AUTO never steps more than 1 %");
        expect(g_duty_writes - writes_before > 0, "the ramp is engaged, not stuck");
    }

    printf("%s (%d checks, %d failure(s))\n",
           fails ? "FAILED" : "PASSED", g_checks, fails);
    return fails ? 1 : 0;
}

