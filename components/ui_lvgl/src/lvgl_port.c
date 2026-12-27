/* --------------------------------------------------------------------------
 * lvgl_port.c -- LVGL v8 drawing backend. Rig only (`PDL_UI_BACKEND_LVGL`).
 *
 * LVGL_MIGRATION_PLAN.md P1 (the port) and P2a (the face it builds). App band
 * (layer 6): owns the LVGL task, the draw strips, the display driver
 * registration and the 1 ms tick, and the two screens that task loads -- the
 * prayer face, and the OOBE WiFi setup screen while svc_network is in AP mode
 * ("OOBE provisioning screen" below). It also owns the two event subs' queues
 * that feed that task (prayer snapshots and touch) and hands touch to the menu
 * overlay (ui_menu.c, the "Touch feed" section below). The LVGL flush callback
 * is the ONLY caller of
 * HAL_Display_BlitRect() on a board that sets PDL_UI_BACKEND_LVGL
 * (pdl_pins_es3c40p.h).
 *
 * One drawing task, on purpose (plan section 5). The ST7796S backend owns one
 * shared DMA scratch and its CHRONOLINK_TEST_HOOKS assert pins that scratch to
 * the first task that draws; a second drawer would tear frames before it
 * tripped anything. That is why app_main() starts THIS task at the slot where
 * the other boards call ui_producer_start() (main/main.c) instead of starting
 * LVGL beside the legacy path: ui_producer is the only caller of
 * display_manager_submit_frame(), so without it the kernel's core1_task pump
 * (core_os.c:413) has no frame to draw and blocks on an empty queue. The two
 * are alternatives, never siblings -- and core_os.c is not touched, so the
 * kernel never learns which UI backend a board runs.
 *
 * Configuration comes from Kconfig only (LV_CONF_SKIP=y is LVGL's default and
 * the ESP-IDF glue defines LV_CONF_INCLUDE_SIMPLE, so there is no lv_conf.h in
 * the tree -- a second source beside Kconfig is what the project rules forbid).
 * The three facts this file's correctness rests on are therefore checked at
 * compile time below rather than trusted from a default: 16-bit colour,
 * LV_COLOR_16_SWAP 0 (HAL_Display_BlitRect wants native RGB565 and the backend
 * does the high-byte-first wire split), and LV_TICK_CUSTOM 0 (this file drives
 * lv_tick_inc() itself).
 *
 * The whole body is under the board guard: on V4 this file is an empty
 * translation unit, lvgl_port_start() is not referenced, and the LVGL managed
 * component's objects are never linked -- the V4 image does not move.
 * -------------------------------------------------------------------------- */

#include "lvgl_port.h"
#include "pdl_pins.h"

#if defined(PDL_UI_BACKEND_LVGL) && (PDL_UI_BACKEND_LVGL)

#include <stdio.h>                   /* snprintf: the WiFi QR join string */
#include <string.h>                  /* memcpy / memset in lvgl_feed_hijri */
#include <time.h>                    /* timegm / gmtime_r: the Hijri date + 1 */
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "hal_display.h"
#include "lvgl.h"
#include "event_bus.h"
#include "sensor_api.h"              /* HIL: sensor_get_temperature/humidity */
#include "svc_config.h"              /* svc_config_get(): adhan_mode, place name,
                                        the Hijri pair (2c-4) */
#include "svc_led.h"                 /* svc_led_get_state(): the lamp indicator */
#include "svc_network.h"             /* the provisioning AP identity (OOBE setup QR) */
#include "svc_prayer_engine_service.h"
#include "svc_time.h"
#include "ui_prayer_face.h"
#include "ui_face_mode.h"             /* ui_face_mode_load(): the boot layout */
#include "svc_touch.h"                /* touch_event_payload_t: the menu's touch feed */
#include "ui_menu.h"                  /* the touch menu overlay + Device Info screen */

static const char *TAG = "ui_lvgl";

/* Task geometry. Core 1 is the drawing core (plan section 4): core 1 = LVGL
 * task, core 0 = Wi-Fi, sensors and services. Priority 2 sits below the
 * kernel's core-0 tasks on purpose -- a flush is a long SPI burst and nothing
 * else of ours runs on core 1, so there is no contention to lose. 8192 B is a
 * first value, not a measured one: the high-water log below prints the real
 * number once after LVGL_STACK_LOG_FRAMES frames, the same one-shot pattern
 * core_os.c uses for its pump, so it can be cut with evidence later. */
#define LVGL_TASK_STACK_BYTES   8192u
#define LVGL_TASK_PRIO          2
#define LVGL_TASK_CORE          1
/* 10 ms, not 5. CONFIG_FREERTOS_HZ is 100 in this project (sdkconfig.defaults
 * does not raise it), so one tick is 10 ms and pdMS_TO_TICKS(5) rounds DOWN to
 * 0 -- and vTaskDelay(0) does not block. The prio-2 task then spun against
 * IDLE1 (prio 0, TWDT-subscribed through the idle mask 0x03) and the task
 * watchdog aborted every ~7.4 s: the Phase 1 boot loop, bench 2026-12-18
 * (docs/STATUS.md, "Phase 1 defect"). The requirement is a whole number of
 * ticks, which the _Static_assert below enforces; the runtime clamp in
 * lvgl_task() is the belt for a wait_ms that is not. CONFIG_FREERTOS_HZ was
 * NOT raised: that retimes every service in the system and moves the V4 image,
 * a separate decision and not a Phase 1 fix. */
#define LVGL_TASK_PERIOD_MS     10
#define LVGL_TASK_PERIOD_TICKS  pdMS_TO_TICKS(LVGL_TASK_PERIOD_MS)
#define LVGL_STACK_LOG_FRAMES   64u

/* Draw strips, not a framebuffer (plan section 4): 480x320 RGB565 is 307,200 B
 * -- the S3's whole internal SRAM. Two strips of 480 x 40 px = 38,400 B each
 * (76,800 B total), internal and DMA-capable, so LVGL renders one strip while
 * the other is in flight on the wire. */
#define LVGL_STRIP_LINES        40

/* --- Compile-time gates on the Kconfig facts this port depends on --------- */

/* LV_COLOR_DEPTH comes from CONFIG_LV_COLOR_DEPTH_16 (sdkconfig.defaults). A
 * 32-bit build would silently make every flush half a strip of garbage on the
 * wire, so fail the build instead. */
_Static_assert(sizeof(lv_color_t) == sizeof(uint16_t),
               "lvgl_port.c assumes LVGL at 16-bit colour depth "
               "(CONFIG_LV_COLOR_DEPTH_16=y in sdkconfig.defaults)");

/* HAL_Display_BlitRect() takes native (little-endian) RGB565 and the ST7796S
 * backend does the high-byte-first split itself (hal_display.h). LVGL's swap
 * must stay off or every pixel arrives pre-swapped and comes out wrong. */
_Static_assert(LV_COLOR_16_SWAP == 0,
               "lvgl_port.c assumes LV_COLOR_16_SWAP 0 -- "
               "CONFIG_LV_COLOR_16_SWAP must stay n");

#if LV_TICK_CUSTOM
#error "lvgl_port.c drives lv_tick_inc() from a 1 ms esp_timer; LV_TICK_CUSTOM must stay 0 (CONFIG_LV_TICK_CUSTOM=n)"
#endif

/* The task's sleep must be at least one tick; pdMS_TO_TICKS() rounds DOWN, so
 * a period below one tick converts to 0 and vTaskDelay(0) does not block. That
 * starvation of IDLE1 was the P1 boot loop, so the rounding is a build error
 * here rather than a boot loop on the bench. If this fires, raise the period
 * to a whole number of ticks -- do not raise CONFIG_FREERTOS_HZ (it retimes
 * every service in the system and moves the V4 image). */
_Static_assert(pdMS_TO_TICKS(LVGL_TASK_PERIOD_MS) > 0,
               "LVGL_TASK_PERIOD_MS is 0 ticks at this configTICK_RATE_HZ; raise "
               "the period to a whole number of ticks or the clamp will silently "
               "lengthen it");

/* --- State ---------------------------------------------------------------- */

/* Both descriptor structs are static, not stack-allocated: lv_disp_drv_register()
 * copies the driver into the display it allocates, but keeps the DRAW BUFFER
 * pointer for good, so s_draw_buf must outlive the call. Static keeps it out of
 * the LVGL heap and out of lvgl_task's stack. */
static lv_disp_draw_buf_t s_draw_buf;
static lv_disp_drv_t s_disp_drv;
static lv_disp_t *s_disp = NULL;
static esp_timer_handle_t s_tick_timer = NULL;

/* The prayer-times signal queue (Phase 2b). EVENT_PRAYER_TIMES_UPDATED is a
 * SIGNAL ONLY -- event_t.data is 32 bytes and svc_prayer_engine_times_t is 156,
 * so the payload is never copied (svc_prayer_engine_service.h:10-13). The bus
 * fan-out runs on the kernel dispatcher's task on core 0 and can only enqueue
 * the signal here; this task, on core 1, drains it and reads the snapshot with
 * svc_prayer_engine_service_get_times() (a mutex-protected copy). That queue is
 * the whole cross-core hand-off: no lv_* call is ever made from core 0. */
static QueueHandle_t s_prayer_q = NULL;

/* The touch subscription (touch menu, 2026-12-26). EVENT_TOUCH_INPUT carries a
 * 6-byte touch_event_payload_t that fits event_t.data[32]; svc_touch publishes
 * it from its own task on core 0, the bus fan-out (event_dispatch_task, core 0)
 * copies it here, and lvgl_task drains the queue non-blocking once per
 * iteration and hands each event to ui_menu_on_touch() (ui_menu.c) -- the same
 * cross-core hand-off shape as s_prayer_q above. Depth 8 is ~2 s of MOVE
 * traffic at svc_touch's 50 Hz poll; the 10 ms drain keeps it empty in
 * practice. ui_producer.c's legacy control page subscribes to the same event on
 * its own queue, so the payload type is already shared across two UI backends. */
static QueueHandle_t s_touch_q = NULL;

_Static_assert(sizeof(touch_event_payload_t) <= sizeof(((event_t *)0)->data),
               "touch_event_payload_t exceeds event_t.data");

/* The face layout for this boot (Phase 2c-1). Read ONCE, in lvgl_port_start(),
 * from NVS "ui_lvgl"/"face" through ui_face_mode_load(), and handed to the face
 * when lvgl_task builds it. Boot-time only: changing the stored mode takes a
 * reboot (ui_face_mode.h). Written on the caller's task before lvgl_task exists,
 * read only by lvgl_task -- no lock, no second read. */
static ui_face_mode_t s_face_mode = UI_FACE_ADHAN;

/* --- Tick ----------------------------------------------------------------- */

/* 1 ms tick from an esp_timer, mapped onto LVGL v8's default tick driver.
 * Not LV_TICK_CUSTOM: v8.3.x's Kconfig has no custom sys-time expression (only
 * the Arduino millis() passthrough), so the Kconfig route cannot express
 * esp_timer_get_time() and an lv_conf.h would be a second source of truth.
 * The 1 ms granularity is LVGL's own resolution; animation smoothness is not
 * what this tick is for -- the wall clock on the panel comes from svc_time,
 * never from lv_tick_get(). */
static void lvgl_tick_cb(void *arg)
{
    (void)arg;
    lv_tick_inc(1);
}

/* --- Flush ---------------------------------------------------------------- */

/* LVGL hands one area at a time, sized to one draw strip (or smaller for
 * label-sized invalidations). One HAL_Display_BlitRect() call per area: one
 * address window, native RGB565 straight from the LVGL buffer, no copy and no
 * pre-swap.
 *
 * No lock around the HAL call: there is exactly one drawer, and the ST7796S
 * backend takes its own display/bus mutex anyway. This is the same
 * single-caller property the legacy pump had. */
static void lvgl_flush_cb(lv_disp_drv_t *drv, const lv_area_t *area, lv_color_t *color_p)
{
    const int32_t w = lv_area_get_width(area);
    const int32_t h = lv_area_get_height(area);

    if (w > 0 && h > 0) {
        const hal_status_t st = HAL_Display_BlitRect((uint16_t)area->x1, (uint16_t)area->y1,
                                                     (uint16_t)w, (uint16_t)h,
                                                     (const uint16_t *)color_p);
        if (st != HAL_OK) {
            ESP_LOGE(TAG, "flush %dx%d at (%d,%d) failed: HAL status %d",
                     (int)w, (int)h, (int)area->x1, (int)area->y1, (int)st);
        }
    }

    /* Always, on both paths. LVGL blocks the next flush until this is called,
       so returning early on a failed blit would freeze the UI behind a panel
       fault that is better reported per frame than turned into a hang. */
    lv_disp_flush_ready(drv);
}

/* --- Task watchdog parity with the pump this task replaces ---------------- */

/* core_os_start() arms the TWDT and feeds it per kernel task; this task does
 * the display work the pump does on the other boards, so it subscribes and
 * feeds here the same way -- after lv_timer_handler() returns, or after a
 * bounded sleep. The symbols only exist when CONFIG_ESP_TASK_WDT_EN=y
 * (components/esp_system/ CMakeLists.txt appends task_wdt.c under that
 * condition), hence the guard, the same one core_os.c uses. */
#if CONFIG_ESP_TASK_WDT_EN
static void lvgl_wdt_subscribe(void)
{
    const esp_err_t err = esp_task_wdt_add(NULL);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "lvgl_task subscribed to the task watchdog");
    } else {
        ESP_LOGW(TAG, "lvgl_task not watched: esp_task_wdt_add() failed: %s",
                 esp_err_to_name(err));
    }
}

static void lvgl_wdt_feed(bool *warned_once)
{
    const esp_err_t err = esp_task_wdt_reset();
    if (err != ESP_OK && !*warned_once) {
        *warned_once = true;
        ESP_LOGW(TAG, "task watchdog feed failed: %s -- lvgl_task is unwatched "
                      "(logged once)", esp_err_to_name(err));
    }
}
#else
static void lvgl_wdt_subscribe(void)
{
    ESP_LOGW(TAG, "Task watchdog unavailable (CONFIG_ESP_TASK_WDT_EN=n): "
                  "lvgl_task runs unmonitored");
}

static void lvgl_wdt_feed(bool *warned_once)
{
    (void)warned_once;
}
#endif

/* --- The face ------------------------------------------------------------- */

/* P2a replaces the P1 bench label ("Hello LVGL / 480x320 Landscape") with the
 * product face (ui_prayer_face.c: navy panel, clock, status line, five card
 * stubs). Built from the LVGL task, never from the caller of
 * lvgl_port_start(): LVGL is not thread-safe and this task is the single owner
 * of the object tree -- which is exactly why ui_prayer_face_init() records
 * this task's handle and every update refuses any other caller.
 *
 * Returns true when the face is on the glass. A failure is not fatal: the
 * panel keeps the blank default screen, the clock task keeps running, and the
 * services are untouched -- the same treatment every other UI-start failure
 * gets on this board (main.c). */
static bool lvgl_build_face(void)
{
    if (s_disp == NULL) {
        /* Unreachable: lvgl_task is created after lv_disp_drv_register()
           succeeded. Checked anyway, because the argument is this task's
           display and a NULL there would be a build with no screen at all. */
        ESP_LOGE(TAG, "no display registered: the face is not built");
        return false;
    }

    /* s_face_mode was read once by lvgl_port_start() before this task existed:
       the mode is an input to the build, not to the loop. */
    const esp_err_t err = ui_prayer_face_init(s_disp, s_face_mode);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "prayer face not built: %s -- panel stays blank",
                 esp_err_to_name(err));
        return false;
    }
    return true;
}

/* --- Wall clock feed ------------------------------------------------------ */

/* How often the wall clock is re-read. 200 ms against a label that can only
 * change once a second: five chances to catch the second turning, a worst-case
 * 200 ms lag on the glass, and five lock acquisitions a second instead of the
 * hundred a per-iteration read at the 10 ms loop period would cost -- the
 * drawing core should not contend for the time service's lock at 100 Hz for a
 * value that changes at 1 Hz. */
#define LVGL_CLOCK_POLL_MS      200
_Static_assert(pdMS_TO_TICKS(LVGL_CLOCK_POLL_MS) > 0,
               "LVGL_CLOCK_POLL_MS must be a whole tick at this "
               "configTICK_RATE_HZ or the throttle below is a no-op");

/* The panel IS the clock, so this task is where svc_time's epoch becomes label
 * text: one read of the service's cached snapshot, one call into the face.
 *
 * svc_time is started AFTER this port on the rig (main.c step 6 against step
 * 5: svc_time_start() follows lvgl_port_start()), so the first polls answer
 * ESP_ERR_INVALID_STATE. That is the placeholder staying on the glass, not an
 * error -- which is also why this is a poll in the loop and not a one-shot
 * call at build time.
 *
 * The clock stays a poll in Phase 2b: svc_time publishes EVENT_TIME_UPDATE only
 * on a successful NTP sync, never on the second turning, so there is no event
 * to subscribe to for a 1 Hz label. What the event bus does feed is the prayer
 * snapshot (lvgl_feed_prayers), which is the only other input the status line
 * needs. The cost of the poll is one throttled snapshot read five times a second
 * and -- because ui_prayer_face_update_time() compares the formatted string
 * before it draws -- one label invalidation per second. */
static void lvgl_feed_clock(bool face_ok, bool *warned_once)
{
    static bool       polled = false;
    static TickType_t last_poll = 0;

    if (!face_ok) {
        return;
    }

    const TickType_t now_tick = xTaskGetTickCount();
    if (polled && (now_tick - last_poll) < pdMS_TO_TICKS(LVGL_CLOCK_POLL_MS)) {
        return;
    }
    polled = true;
    last_poll = now_tick;

    /* Trust first, then the epoch. svc_time marks a snapshot valid even when the
       RTC lost power -- `s_snapshot.valid = true` sits beside `rtc_untrusted`
       (svc_time.c:999-1014) -- so reading only the epoch would paint an
       untrusted time on the wall. The legacy face draws "--:--" in that state
       (ui_producer.c:1728-1733); here nothing new is drawn and the placeholder
       stays. The epoch itself still comes from svc_time's own getter rather
       than a second timegm() in this file. */
    svc_time_snapshot_t snap;
    if (svc_time_get_snapshot(&snap) != ESP_OK || !snap.valid ||
        snap.rtc_untrusted) {
        return;   /* no trustworthy time yet: the face keeps its placeholder */
    }

    time_t now = 0;
    if (svc_time_get_epoch(&now) != ESP_OK) {
        return;
    }

    const esp_err_t err = ui_prayer_face_update_time((uint32_t)now);
    if (err != ESP_OK && !*warned_once) {
        *warned_once = true;
        ESP_LOGW(TAG, "ui_prayer_face_update_time() failed: %s (logged once)",
                 esp_err_to_name(err));
    }
}

/* --- Prayer times --------------------------------------------------------- */

/* How long a prayer snapshot may be held without a re-read when no signal
 * arrives. The service recomputes on EVENT_TIME_UPDATE, on date change and on a
 * 60 s cache-key poll of its own, and publishes after every recalculation, so
 * this is the safety net for a signal the subscriber queue dropped (a full
 * subscriber queue drops that copy and counts it, event_bus.c:142-151) -- not
 * the normal path. One mutex take and one 156-byte copy every 30 s. */
#define LVGL_PRAYER_POLL_MS     30000
_Static_assert(pdMS_TO_TICKS(LVGL_PRAYER_POLL_MS) > 0,
               "LVGL_PRAYER_POLL_MS must be a whole tick at this "
               "configTICK_RATE_HZ or the safety poll would run every pass");

/* Where the prayer payload enters this task. Everything here runs on lvgl_task
 * (core 1): the queue drain cannot block (timeout 0), the snapshot copy is the
 * service's own mutex-protected one, and the face refuses any other caller
 * anyway. Runs before lvgl_feed_clock() in the loop so the status line is
 * re-derived from fresh times in the same pass. */
static void lvgl_feed_prayers(bool face_ok, bool *warned_once)
{
    static bool       polled = false;
    static TickType_t last_poll = 0;

    if (!face_ok) {
        return;
    }

    bool refresh = false;

    /* The signal: one or more events queued since the last pass. Drain them all
       -- the newest snapshot is the one that matters. */
    if (s_prayer_q != NULL) {
        event_t evt;
        while (xQueueReceive(s_prayer_q, &evt, 0) == pdTRUE) {
            refresh = true;
        }
    }

    /* The safety poll, whether or not a signal arrived. */
    const TickType_t now_tick = xTaskGetTickCount();
    if (!polled || (now_tick - last_poll) >= pdMS_TO_TICKS(LVGL_PRAYER_POLL_MS)) {
        polled = true;
        last_poll = now_tick;
        refresh = true;
    }

    if (!refresh) {
        return;
    }

    svc_prayer_engine_times_t times;
    if (svc_prayer_engine_service_get_times(&times) != ESP_OK) {
        return;   /* no valid times yet: the face keeps its placeholders */
    }

    const esp_err_t err = ui_prayer_face_update_prayers(&times);
    if (err != ESP_OK && !*warned_once) {
        *warned_once = true;
        ESP_LOGW(TAG, "ui_prayer_face_update_prayers() failed: %s (logged once)",
                 esp_err_to_name(err));
    }
}

/* --- Sensors -------------------------------------------------------------- */

/* The chips are the most slowly changing thing on the panel and a read is an
 * I2C transaction on the bus svc_touch polls at 50 Hz from core 0, so this is
 * throttled hard: a reading every 5 s, on the drawing core, through the HIL.
 * The HAL answers false for a quantity with no driver compiled in or initialised
 * (hal_sensors.c:64-85 returns HAL_ERR_DEV when nothing is inited), which is
 * the case on the ES3C40P rig -- PDL_HAS_SENSOR_* are all 0 there -- and the
 * face hides the chip for every false. */
#define LVGL_SENSOR_POLL_MS     5000
_Static_assert(pdMS_TO_TICKS(LVGL_SENSOR_POLL_MS) > 0,
               "LVGL_SENSOR_POLL_MS must be a whole tick at this "
               "configTICK_RATE_HZ or the throttle would be a no-op");

static void lvgl_feed_sensors(bool face_ok, bool *warned_once)
{
    static bool       polled = false;
    static TickType_t last_poll = 0;

    if (!face_ok) {
        return;
    }

    const TickType_t now_tick = xTaskGetTickCount();
    if (polled && (now_tick - last_poll) < pdMS_TO_TICKS(LVGL_SENSOR_POLL_MS)) {
        return;
    }
    polled = true;
    last_poll = now_tick;

    /* Each getter sets *out = 0.0f on failure, so the bool -- never the value --
     * decides whether the chip is drawn. */
    float temp_c = 0.0f;
    float humidity_pct = 0.0f;
    const bool have_temp = sensor_get_temperature(&temp_c);
    const bool have_hum  = sensor_get_humidity(&humidity_pct);

    const esp_err_t err = ui_prayer_face_update_sensors(have_temp, temp_c,
                                                        have_hum, humidity_pct);
    if (err != ESP_OK && !*warned_once) {
        *warned_once = true;
        ESP_LOGW(TAG, "ui_prayer_face_update_sensors() failed: %s (logged once)",
                 esp_err_to_name(err));
    }
}

/* --- Hijri line (deviation 10, FIX 5b) ------------------------------------ */

/* The Hijri line is the one face field that does NOT come from the prayer
 * snapshot: the Islamic day turns at SUNSET, and the snapshot's hijri_* fields
 * are the conversion of the CIVIL date. This task therefore hands the face the
 * two Islamic days of the local date, converted here with
 * svc_config_get_hijri_date() on the snapshot's own hijri_offset_days and
 * hijri_calc_method:
 *
 *   today         the Islamic day of the local civil date
 *   after_sunset  the Islamic day of the local civil date + 1
 *
 * The face selects between them on the snapshot's astronomical sunset_sec and
 * swaps a cached string at that second (ui_prayer_face_update_hijri()).
 *
 * The offset is applied ONCE, inside svc_config_get_hijri_date()
 * (hijri_calendar.c: jd += offset_days), on both days; neither the face nor
 * this function adds it again. It is also pushed on its own
 * (ui_prayer_face_set_hijri_offset()) because the face holds it for the
 * offset-0 consistency check against the snapshot's own hijri_* fields.
 *
 * Edge-triggered, not timer-driven: the conversions and the renders run only
 * when the local date, hijri_offset_days or hijri_calc_method differs from the
 * last push. A 10 s poll that saw nothing move costs three comparisons on the
 * caller's snapshot and nothing else.
 *
 * The "+1 day" is a timegm()/gmtime_r() round trip on the LOCAL y/m/d carried
 * as UTC NOON: noon is 12 h from either midnight, so +86 400 s cannot land on
 * the wrong side of a day boundary, and timegm() applies no POSIX TZ or DST
 * rule (the same reason svc_time_get_epoch() builds its epoch with timegm()).
 *
 * Trust is the clock feed's test: svc_time marks a snapshot valid even for an
 * RTC that lost power (`rtc_untrusted` sits beside `valid`, svc_time.c), so
 * both are checked. With no trustworthy date the face is handed an invalid
 * pair and the label goes back to the placeholder instead of keeping a stale
 * date; the first tick with a real date replaces it. A failed read (lock
 * timeout) keeps the pair already on the glass and is retried next tick. */
static void lvgl_feed_hijri(const svc_config_t *cfg, bool *warned_once)
{
    /* What the face was last handed: the clock's local date as yyyymmdd, the
       two config fields that move the conversion, and whether that push was a
       real date or the placeholder. The edge trigger. */
    static bool     pushed        = false;
    static bool     pushed_real   = false;
    static uint32_t pushed_ymd    = 0;
    static int8_t   pushed_offset = 0;
    static uint8_t  pushed_method = 0;

    if (cfg == NULL) {
        return;
    }

    svc_time_snapshot_t snap;
    const bool trust = (svc_time_get_snapshot(&snap) == ESP_OK) && snap.valid &&
                       !snap.rtc_untrusted;
    if (!trust) {
        if (pushed && !pushed_real) {
            return;   /* the placeholder is already on the glass */
        }
        ui_prayer_face_hijri_t none;
        memset(&none, 0, sizeof none);
        const esp_err_t err = ui_prayer_face_update_hijri(&none, &none);
        if (err != ESP_OK) {
            if (!*warned_once) {
                *warned_once = true;
                ESP_LOGW(TAG, "ui_prayer_face_update_hijri() failed: %s "
                              "(logged once)", esp_err_to_name(err));
            }
            return;   /* not latched: retried on the next 10 s tick */
        }
        pushed = true;
        pushed_real = false;
        return;
    }

    const uint32_t ymd = (uint32_t)snap.local.year * 10000u +
                         (uint32_t)snap.local.month * 100u +
                         (uint32_t)snap.local.day;
    if (pushed && pushed_real && pushed_ymd == ymd &&
        pushed_offset == cfg->hijri_offset_days &&
        pushed_method == cfg->hijri_calc_method) {
        return;   /* date, offset and method unchanged: nothing to convert */
    }

    /* The display-only copy of the offset goes first: the face's offset-0 check
       runs inside the update below and has to see the current value. */
    const esp_err_t oerr =
        ui_prayer_face_set_hijri_offset(cfg->hijri_offset_days);
    if (oerr != ESP_OK && !*warned_once) {
        *warned_once = true;
        ESP_LOGW(TAG, "ui_prayer_face_set_hijri_offset() failed: %s "
                      "(logged once)", esp_err_to_name(oerr));
    }

    /* The civil date + 1: the date whose Islamic day begins at this one's
       sunset. */
    struct tm t;
    memset(&t, 0, sizeof t);
    t.tm_year  = (int)snap.local.year - 1900;
    t.tm_mon   = (int)snap.local.month - 1;
    t.tm_mday  = (int)snap.local.day;
    t.tm_hour  = 12;   /* UTC noon: 12 h away from either midnight */
    t.tm_isdst = 0;
    const time_t noon = timegm(&t);
    const time_t next = noon + 86400;
    struct tm nx;
    if (noon == (time_t)-1 || gmtime_r(&next, &nx) == NULL) {
        return;   /* not latched: retried on the next 10 s tick */
    }

    ui_prayer_face_hijri_t pair[2];
    memset(pair, 0, sizeof pair);
    int hy = 0, hm = 0, hd = 0;
    if (svc_config_get_hijri_date(cfg, (int)snap.local.year,
                                  (int)snap.local.month, (int)snap.local.day,
                                  &hy, &hm, &hd, pair[0].month_full,
                                  pair[0].month_short)) {
        pair[0].valid = true;
        pair[0].year  = (uint16_t)hy;
        pair[0].month = (uint8_t)hm;
        pair[0].day   = (uint8_t)hd;
    }
    if (svc_config_get_hijri_date(cfg, nx.tm_year + 1900, nx.tm_mon + 1,
                                  nx.tm_mday, &hy, &hm, &hd,
                                  pair[1].month_full, pair[1].month_short)) {
        pair[1].valid = true;
        pair[1].year  = (uint16_t)hy;
        pair[1].month = (uint8_t)hm;
        pair[1].day   = (uint8_t)hd;
    }
    /* A refused conversion leaves that variant zeroed, i.e. invalid, so the
       face draws the placeholder for it and never a partial date. The range
       rules are svc_config's; nothing is second-guessed here. */
    const esp_err_t err = ui_prayer_face_update_hijri(&pair[0], &pair[1]);
    if (err != ESP_OK) {
        if (!*warned_once) {
            *warned_once = true;
            ESP_LOGW(TAG, "ui_prayer_face_update_hijri() failed: %s "
                          "(logged once)", esp_err_to_name(err));
        }
        return;   /* not latched: retried on the next 10 s tick */
    }
    pushed = true;
    pushed_real = true;
    pushed_ymd = ymd;
    pushed_offset = cfg->hijri_offset_days;
    pushed_method = cfg->hijri_calc_method;
}

/* --- Status indicators (Phase 2c-2) --------------------------------------- */

/* The speaker glyph (adhan mute state) and the night-lamp dot are read ON THIS
 * TASK from the same core-1 poll path the clock and the sensors use: no new
 * cross-core call, and the face still refuses any caller that is not
 * lvgl_task. That is also why the getters run here and not on the service
 * tasks: each is a mutex-protected snapshot, safe from any task, and a lock
 * wait on this task stalls the UI rather than the service.
 *
 * The two reads get DIFFERENT cadences because their worst-case cost and their
 * change rate differ:
 *
 *   night lamp   1 s    svc_led_get_state(): 100 ms lock timeout, so the
 *                       worst case is a 100 ms stall of the 10 ms loop, once a
 *                       second. A lamp window boundary can move the state at
 *                       any second, so this stays at 1 s.
 *   adhan cfg   10 s    svc_config_get(): 1 s lock timeout, so a failed lock is
 *                       a 1 s UI stall. adhan_mode only changes when an
 *                       operator saves it on the web portal, so a 10 s lag on
 *                       the glyph costs nothing, while polling at 1 Hz would
 *                       put that 1 s stall in front of the loop ten times as
 *                       often. Hence the separate, slower counter. The same
 *                       snapshot's `location_name` feeds the header's place
 *                       label (ui_prayer_face_update_place(), verbatim) on the
 *                       same read and cadence: a name edited on the portal
 *                       shows within 10 s. The same snapshot also feeds the
 *                       Hijri pair (lvgl_feed_hijri(), above): `hijri_offset_days`
 *                       and `hijri_calc_method` are saved from the same portal,
 *                       so a save reaches the Hijri line within 10 s too.
 *
 * Both getters answer ESP_ERR_INVALID_STATE before their service starts --
 * main.c starts svc_led at step 9, AFTER this port at step 5, so the first lamp
 * polls leave the dot hidden and it appears the second svc_led starts; the
 * speaker's state stays absent (hidden) until the first successful config
 * read. A read that fails keeps the last reported state: a transient lock
 * timeout must not blink an indicator off.
 *
 * Board gating is compile-time on the board header's pins (pdl_pins.h ->
 * pdl_pins_<board>.h), never a runtime if: a board with no I2S output
 * (PDL_PIN_I2S_DOUT < 0) or no WS2812B (PDL_PIN_WS2812B_DIN < 0) reports the
 * feature absent for ever, so the face keeps that indicator hidden instead of
 * drawing an "off" state for hardware the board does not have. The config poll
 * itself is NOT gated: the place label and the Hijri pair are on every LVGL
 * board. The svc_config_t snapshot is function-static on purpose: it is
 * several hundred bytes and this task's stack is 8 KB, and only lvgl_task runs
 * this. */
#define LVGL_LAMP_POLL_MS       1000
#define LVGL_AUDIO_CFG_POLL_MS 10000
_Static_assert(pdMS_TO_TICKS(LVGL_LAMP_POLL_MS) > 0 &&
               pdMS_TO_TICKS(LVGL_AUDIO_CFG_POLL_MS) > 0,
               "both indicator cadences must be whole ticks at this "
               "configTICK_RATE_HZ or the throttle would be a no-op");
_Static_assert(LVGL_AUDIO_CFG_POLL_MS >= LVGL_LAMP_POLL_MS,
               "the config poll must not be faster than the lamp poll");

static void lvgl_feed_indicators(bool face_ok, bool *warned_once)
{
    /* Last reported state, kept across calls so a pass that refreshes only one
       source hands the face the other source's previous answer instead of a
       zeroed "absent". The face caches per indicator, so re-sending an
       unchanged pair restyles nothing and costs no draw. */
    static bool have_audio  = false;
    static bool audio_muted = false;
    static bool have_lamp   = false;
    static bool lamp_on     = false;

    if (!face_ok) {
        return;
    }

    const TickType_t now_tick = xTaskGetTickCount();
    bool due = false;

    /* The config snapshot: the ONLY svc_config read on this task, and the 10 s
       tick that carries all three config-driven face fields -- the adhan
       glyph's mute state, the header's place name and the Hijri pair (a saved
       offset or method moves the conversion). It is NOT gated on a pin: the
       place name and the Hijri line exist on every LVGL board, I2S or not, so
       only the mute state is gated below. */
    {
        static bool       cfg_polled = false;
        static TickType_t cfg_tick   = 0;

        if (!cfg_polled ||
            (now_tick - cfg_tick) >= pdMS_TO_TICKS(LVGL_AUDIO_CFG_POLL_MS)) {
            cfg_polled = true;
            cfg_tick = now_tick;
            /* lvgl_task-only, so no lock is needed for the buffer;
               svc_config_get itself takes the service lock (1 s timeout) for
               its copy. A failed read leaves the previous answers in place. */
            static svc_config_t cfg;
            if (svc_config_get(&cfg) == ESP_OK) {
#if (PDL_PIN_I2S_DOUT >= 0)
                have_audio  = true;
                audio_muted = (cfg.adhan_mode == SVC_CONFIG_ADHAN_OFF);
#endif
                /* The header's place name: svc_config's location_name,
                   VERBATIM (empty when unset -> the face hides the label).
                   Same task, same snapshot, same 10 s cadence. */
                const esp_err_t perr =
                    ui_prayer_face_update_place(cfg.location_name);
                if (perr != ESP_OK && !*warned_once) {
                    *warned_once = true;
                    ESP_LOGW(TAG, "ui_prayer_face_update_place() failed: %s "
                                  "(logged once)", esp_err_to_name(perr));
                }
                /* The two Islamic days of the local date: see
                   lvgl_feed_hijri(). Edge-triggered on the date, the offset
                   and the method, so a poll that saw nothing move converts
                   and renders nothing. */
                lvgl_feed_hijri(&cfg, warned_once);
            }
            due = true;
        }
    }

#if (PDL_PIN_WS2812B_DIN >= 0)
    {
        static bool       lamp_polled = false;
        static TickType_t lamp_tick   = 0;

        if (!lamp_polled ||
            (now_tick - lamp_tick) >= pdMS_TO_TICKS(LVGL_LAMP_POLL_MS)) {
            lamp_polled = true;
            lamp_tick = now_tick;
            svc_led_state_t led;
            if (svc_led_get_state(&led) == ESP_OK) {
                /* A lamp in mode OFF is the factory default and means the
                   feature is not configured: have_lamp stays false and the dot
                   is hidden, never drawn as a dark "off" lamp. */
                have_lamp = (led.mode != SVC_LED_MODE_OFF);
                lamp_on   = led.commanded_on;
            }
            due = true;
        }
    }
#endif

    if (!due) {
        return;
    }

    const esp_err_t err =
        ui_prayer_face_update_indicators(have_audio, audio_muted,
                                         have_lamp, lamp_on);
    if (err != ESP_OK && !*warned_once) {
        *warned_once = true;
        ESP_LOGW(TAG, "ui_prayer_face_update_indicators() failed: %s "
                      "(logged once)", esp_err_to_name(err));
    }
}

/* --- OOBE provisioning screen (WiFi setup QR) ------------------------------ */

/* The panel is the only screen an installer has before the clock is on a
 * network. While svc_network is in AP mode -- no credentials stored (first
 * boot) or a credential lockout, one identity for both since CR #4
 * (svc_network.h) -- this port loads a dedicated setup screen instead of
 * drawing the prayer face, and restores the face when the AP goes down.
 *
 * Everything here runs on lvgl_task (core 1): LVGL is not thread-safe and this
 * task is the single owner of the object tree, and the svc_network getters are
 * mutex-protected snapshot copies that are safe to call from any task (the
 * same reason lvgl_feed_indicators() reads svc_config here).
 *
 * The identity is READ, never cached: the passphrase is a per-entry random
 * draw that svc_network regenerates at every AP entry and clears in
 * svc_network_stop() ("read it, do not cache it", svc_network.h). Keeping a
 * copy in this file would survive a stop/start and show a passphrase the AP no
 * longer accepts. The screen is deleted the moment is_ap_mode() goes false and
 * rebuilt from the getters on the next entry, which makes "read on entry" true
 * by construction rather than by discipline.
 *
 * ESP_ERR_INVALID_STATE means the AP is up but its identity has not been
 * generated yet: the screen shows "Preparing setup..." and the getters are
 * retried on the next tick, so a half identity is never drawn (the same policy
 * the legacy AP screen follows, ui_producer.c render_ap_screen()).
 *
 * The WiFi credentials are shown in plain text on purpose -- they are what the
 * fallback is for, next to a QR a phone camera can read. The API token is NOT
 * shown here: this screen exists to join a network, not to run a web session.
 */

/* The QR widget is LVGL's lv_qrcode (CONFIG_LV_USE_QRCODE, sdkconfig.defaults).
 * LVGL's default for that symbol is n, and a missing widget would otherwise be
 * a link error at best or a silently missing QR at worst -- it is a #error
 * here, the way ui_prayer_face.c gates its fonts. */
#if !LV_USE_QRCODE
#error "lvgl_port.c's setup screen needs CONFIG_LV_USE_QRCODE=y (lv_qrcode_create / lv_qrcode_update) -- add it to sdkconfig.defaults and delete the persisted sdkconfig.<env> so it regenerates"
#endif

/* 180 px: with the 33x33 module grid a 49-byte join string lands on (version 4,
 * ECC M) that is 5 px modules and a 7 px quiet zone. The canvas behind it is an
 * INDEXED_1BIT buffer, ((180+7)>>3) * 180 + 8 B palette = 4,148 B of the 32 KB
 * LVGL pool, allocated only while the identity is known and freed with the
 * screen. The face is measured at ~15.4 KB free after it is built
 * (docs/STATUS.md "LVGL heap after the face is built"). */
#define LVGL_SETUP_QR_SIZE      180
#define LVGL_SETUP_QR_Y         44     /* below the title, above the two lines */

/* Buffer caps from svc_network.h: the SSID is "ChronoLink-<MAC4>" (15 chars)
 * but the API allows a 32-char 802.11 SSID, and the passphrase getter REQUIRES
 * a 17-byte buffer (16 hex chars + NUL) -- a smaller cap is ESP_ERR_INVALID_ARG,
 * not a short read. */
#define LVGL_SETUP_SSID_CAP     33
#define LVGL_SETUP_PASS_CAP     17

/* "WIFI:T:WPA;S:<ssid>;P:<pass>;;" -- the string a phone camera reads. 80 B is
 * 13 ("WIFI:T:WPA;S:") + 32 (SSID) + 3 (";P:") + 16 (passphrase) + 2 (";;") + NUL
 * = 67, rounded up. */
#define LVGL_SETUP_PAYLOAD_CAP  80

/* The face's palette (ui_prayer_face.c FACE_COLOR_*, not exported by its
 * header). Restated here so the setup screen and the face are the same panel:
 * the background and the title match what the screen returns to. */
#define LVGL_SETUP_COLOR_BG     0x0B101Bu   /* --night   the screen   */
#define LVGL_SETUP_COLOR_PAPER  0xF8FAFCu   /* --paper   title, SSID  */
#define LVGL_SETUP_COLOR_GOLD   0xF5B041u   /* --gold    passphrase   */
#define LVGL_SETUP_COLOR_MUTED  0x93A6C4u   /* --muted   hint, waiting */

/* Screen handles. Non-NULL s_setup_scr IS the "setup owns the panel" flag the
 * task loop tests (and lvgl_feed_setup()'s return value). s_setup_qr is NULL
 * until the identity has been read, which is also the "placeholder still on the
 * glass" flag lvgl_setup_fill() retries against. */
static lv_obj_t *s_setup_scr  = NULL;
static lv_obj_t *s_setup_qr   = NULL;
static lv_obj_t *s_setup_ssid = NULL;
static lv_obj_t *s_setup_pass = NULL;
static lv_obj_t *s_setup_wait = NULL;   /* "Preparing setup..." */
static lv_obj_t *s_face_scr   = NULL;   /* the face's screen, captured on entry */

/* Restore the face and free the setup screen.
 *
 * The face screen is loaded FIRST: lv_scr_load() on a deleted screen would
 * leave the display pointing at freed memory, and deleting the screen that is
 * still active leaves act_scr dangling in exactly the same way. lv_obj_del()
 * takes the QR canvas and the four labels with the screen, and the QR's
 * destructor releases its canvas buffer back to the LVGL heap
 * (lv_qrcode.c:205), so a stop/start cycle leaks nothing. */
static void lvgl_setup_teardown(void)
{
    if (s_setup_scr == NULL) {
        return;
    }
    if (s_face_scr != NULL) {
        lv_scr_load(s_face_scr);
    }
    lv_obj_del(s_setup_scr);
    s_setup_scr  = NULL;
    s_setup_qr   = NULL;
    s_setup_ssid = NULL;
    s_setup_pass = NULL;
    s_setup_wait = NULL;
    ESP_LOGI(TAG, "setup screen dismissed: provisioning AP down, face restored");
}

/* Build the setup screen with its placeholder: title, the "Preparing setup..."
 * line where the QR will go, the two credential lines (created empty so the
 * layout does not move when they fill) and the portal hint. The QR itself is
 * built by lvgl_setup_fill() once the identity has been read, so a 4.1 KB
 * canvas is never allocated for an AP that has not finished starting.
 *
 * Returns false when LVGL's heap refuses an object; the half-built screen is
 * deleted and the caller keeps the face and retries on its next tick. */
static bool lvgl_setup_build(bool *warned_once)
{
    if (s_disp == NULL) {
        return false;   /* no display registered: nothing to load */
    }

    lv_obj_t *scr = lv_obj_create(NULL);
    if (scr == NULL) {
        if (!*warned_once) {
            *warned_once = true;
            ESP_LOGE(TAG, "setup screen not created: LVGL heap exhausted "
                          "(CONFIG_LV_MEM_SIZE_KILOBYTES=%d)",
                     (int)CONFIG_LV_MEM_SIZE_KILOBYTES);
        }
        return false;
    }
    lv_obj_set_style_bg_color(scr, lv_color_hex(LVGL_SETUP_COLOR_BG), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, LV_PART_MAIN);

    lv_obj_t *title = lv_label_create(scr);
    lv_obj_t *wait  = lv_label_create(scr);
    lv_obj_t *ssid  = lv_label_create(scr);
    lv_obj_t *pass  = lv_label_create(scr);
    lv_obj_t *hint  = lv_label_create(scr);
    if (title == NULL || wait == NULL || ssid == NULL || pass == NULL ||
        hint == NULL) {
        if (!*warned_once) {
            *warned_once = true;
            ESP_LOGE(TAG, "setup screen not built: LVGL heap exhausted "
                          "(CONFIG_LV_MEM_SIZE_KILOBYTES=%d)",
                     (int)CONFIG_LV_MEM_SIZE_KILOBYTES);
        }
        lv_obj_del(scr);   /* takes whatever was created with it */
        return false;
    }

    /* Vertical stack on the 480x320 frame: title 8..36, QR 44..224, the two
       credential lines at 228 / 252, the hint at 286..301. */
    lv_label_set_text(title, "ChronoLink Setup");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_24, LV_PART_MAIN);
    lv_obj_set_style_text_color(title, lv_color_hex(LVGL_SETUP_COLOR_PAPER),
                                LV_PART_MAIN);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 8);

    lv_label_set_text(wait, "Preparing setup...");
    lv_obj_set_style_text_font(wait, &lv_font_montserrat_16, LV_PART_MAIN);
    lv_obj_set_style_text_color(wait, lv_color_hex(LVGL_SETUP_COLOR_MUTED),
                                LV_PART_MAIN);
    lv_obj_align(wait, LV_ALIGN_CENTER, 0, -16);

    /* An lv_label defaults to the text "Text", so the empty string is set
       explicitly; lvgl_setup_fill() writes the real lines. */
    lv_label_set_text(ssid, "");
    lv_obj_set_style_text_font(ssid, &lv_font_montserrat_16, LV_PART_MAIN);
    lv_obj_set_style_text_color(ssid, lv_color_hex(LVGL_SETUP_COLOR_PAPER),
                                LV_PART_MAIN);
    lv_obj_align(ssid, LV_ALIGN_TOP_MID, 0, 228);

    lv_label_set_text(pass, "");
    lv_obj_set_style_text_font(pass, &lv_font_montserrat_16, LV_PART_MAIN);
    lv_obj_set_style_text_color(pass, lv_color_hex(LVGL_SETUP_COLOR_GOLD),
                                LV_PART_MAIN);
    lv_obj_align(pass, LV_ALIGN_TOP_MID, 0, 252);

    /* The portal address is the same literal the legacy AP screen draws
       (ui_producer.c:1567-1570): svc_network has no getter for the AP's IP
       (svc_network_get_ip_str() is the STA address, NULL while the AP is up). */
    lv_label_set_text(hint, "Join this WiFi, then open 192.168.4.1");
    lv_obj_set_style_text_font(hint, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_set_style_text_color(hint, lv_color_hex(LVGL_SETUP_COLOR_MUTED),
                                LV_PART_MAIN);
    lv_obj_align(hint, LV_ALIGN_TOP_MID, 0, 286);

    /* The screen the face lives on, captured BEFORE the load: lv_scr_load() is
       what replaces the display's active screen, and this is the pointer the
       teardown loads back. */
    s_face_scr   = lv_disp_get_scr_act(s_disp);
    s_setup_scr  = scr;
    s_setup_wait = wait;
    s_setup_ssid = ssid;
    s_setup_pass = pass;
    s_setup_qr   = NULL;

    lv_scr_load(scr);
    ESP_LOGI(TAG, "setup screen loaded: waiting for the AP identity");
    return true;
}

/* Read the provisioning AP identity and complete the screen. Returns true once
 * the QR and both plain-text lines are on the glass; false means "not yet" (the
 * getters answer ESP_ERR_INVALID_STATE while the identity is being generated)
 * or a one-shot failure, and the caller retries on its next tick either way.
 *
 * The passphrase is read fresh on every attempt and kept nowhere in this file:
 * it reaches the QR canvas and the passphrase label, both owned by the setup
 * screen and freed with it. */
static bool lvgl_setup_fill(bool *warned_once)
{
    char ssid[LVGL_SETUP_SSID_CAP] = {0};
    char pass[LVGL_SETUP_PASS_CAP] = {0};

    const esp_err_t serr = svc_network_get_ap_ssid(ssid, sizeof ssid);
    if (serr != ESP_OK) {
        /* ESP_ERR_INVALID_STATE is the documented "not ready yet", expected on
           the first ticks after the AP comes up. Anything else (a cap too
           small) is API misuse and worth one log line. */
        if (serr != ESP_ERR_INVALID_STATE && !*warned_once) {
            *warned_once = true;
            ESP_LOGW(TAG, "svc_network_get_ap_ssid() failed: %s -- the setup "
                          "screen keeps \"Preparing setup...\" and retries",
                     esp_err_to_name(serr));
        }
        return false;
    }
    const esp_err_t perr = svc_network_get_ap_passphrase(pass, sizeof pass);
    if (perr != ESP_OK) {
        if (perr != ESP_ERR_INVALID_STATE && !*warned_once) {
            *warned_once = true;
            ESP_LOGW(TAG, "svc_network_get_ap_passphrase() failed: %s -- the "
                          "setup screen keeps \"Preparing setup...\" and retries",
                     esp_err_to_name(perr));
        }
        return false;
    }

    /* "WIFI:T:WPA;S:<ssid>;P:<pass>;;" -- what a phone camera reads. The
       identity svc_network generates is "ChronoLink-<MAC4>" and 16 uppercase
       hex characters, so no ';' ':' ',' or '"' can appear and the format's
       escaping has nothing to act on. That is a property of today's identity;
       an identity that could carry those bytes has to escape them here. */
    char payload[LVGL_SETUP_PAYLOAD_CAP];
    const int n = snprintf(payload, sizeof payload, "WIFI:T:WPA;S:%s;P:%s;;",
                           ssid, pass);
    if (n <= 0 || (size_t)n >= sizeof payload) {
        if (!*warned_once) {
            *warned_once = true;
            ESP_LOGW(TAG, "setup QR payload does not fit %u B (ssid %u chars)",
                     (unsigned)sizeof payload, (unsigned)strlen(ssid));
        }
        return false;
    }

    lv_obj_t *qr = lv_qrcode_create(s_setup_scr, LVGL_SETUP_QR_SIZE,
                                    lv_color_hex(0x000000u),
                                    lv_color_hex(0xFFFFFFu));
    if (qr == NULL) {
        if (!*warned_once) {
            *warned_once = true;
            ESP_LOGW(TAG, "setup QR not created: LVGL heap exhausted "
                          "(CONFIG_LV_MEM_SIZE_KILOBYTES=%d)",
                     (int)CONFIG_LV_MEM_SIZE_KILOBYTES);
        }
        return false;
    }
    if (lv_qrcode_update(qr, payload, (uint32_t)n) != LV_RES_OK) {
        /* LV_RES_INV: the string does not fit the canvas at ECC M, or the
           encoder's own buffers could not be allocated. The object is dropped
           so a retry next tick cannot pile canvases up. */
        lv_obj_del(qr);
        if (!*warned_once) {
            *warned_once = true;
            ESP_LOGW(TAG, "lv_qrcode_update() refused a %d-byte join string",
                     n);
        }
        return false;
    }
    lv_obj_align(qr, LV_ALIGN_TOP_MID, 0, LVGL_SETUP_QR_Y);

    lv_label_set_text_fmt(s_setup_ssid, "WiFi: %s", ssid);
    lv_label_set_text_fmt(s_setup_pass, "Password: %s", pass);

    /* The identity is on the glass: the placeholder goes. */
    if (s_setup_wait != NULL) {
        lv_obj_del(s_setup_wait);
        s_setup_wait = NULL;
    }
    s_setup_qr = qr;
    ESP_LOGI(TAG, "setup QR drawn: %d B join string for SSID %s", n, ssid);
    return true;
}

/* Poll the provisioning AP once per tick and keep the screen in step. The
 * predicate is svc_network's cached bool, read without a lock and documented as
 * callable at any rate (svc_network.c svc_network_is_ap_mode()), so this costs
 * nothing on the 10 ms loop; the passphrase getter is only reached while the QR
 * is still missing, i.e. for the first ticks of an AP session.
 *
 * Returns true while the setup screen owns the panel: the task loop then skips
 * every face feed, so nothing redraws under or over it. */
static bool lvgl_feed_setup(bool *warned_once)
{
    if (!svc_network_is_ap_mode()) {
        if (s_setup_scr != NULL) {
            lvgl_setup_teardown();
        }
        return false;
    }

    if (s_setup_scr == NULL) {
        if (!lvgl_setup_build(warned_once)) {
            return false;   /* heap refused it: the face stays, retried next tick */
        }
    }
    if (s_setup_qr == NULL) {
        (void)lvgl_setup_fill(warned_once);   /* not ready: retried next tick */
    }
    return true;
}

/* --- Touch feed (menu overlay) -------------------------------------------- */

/* Queue depth for the EVENT_TOUCH_INPUT subscription (see s_touch_q). 8 slots is
 * the depth ui_producer.c's touch queue uses: enough for ~2 s of MOVE traffic,
 * and the 10 ms drain keeps it near empty. A full queue drops the copy
 * (event_bus_dispatch() never blocks), which for touch means a missed MOVE at
 * worst -- the DOWN and the synthetic UP are 6 bytes each in a queue that is
 * drained 100 times a second. */
#define LVGL_TOUCH_QUEUE_DEPTH  8

/* Drain the touch queue and hand every event to the menu overlay (ui_menu.c),
 * then let the menu fire a pending long-press or its 10 s auto-dismiss. Called
 * once per iteration, on lvgl_task (core 1): nothing on core 0 touches LVGL.
 *
 * `feed` false means "discard": the provisioning AP's setup screen owns the
 * panel then, and a tap there must neither open the menu nor queue up for the
 * clock face when the face comes back. Draining still happens, so the queue
 * cannot stay full of events from before the setup screen. */
static void lvgl_feed_touch(bool feed, bool *warned_once)
{
    if (s_touch_q == NULL) {
        return;   /* the subscription failed at start: no touch menu, clock only */
    }

    event_t evt;
    while (xQueueReceive(s_touch_q, &evt, 0) == pdTRUE) {
        if (!feed) {
            continue;
        }
        /* event_init_payload() zeroes the tail of evt.data, so the copy is the
         * whole payload and nothing of an older event. */
        touch_event_payload_t touch;
        memcpy(&touch, evt.data, sizeof touch);
        const esp_err_t err = ui_menu_on_touch(&touch);
        if (err != ESP_OK && !*warned_once) {
            *warned_once = true;
            ESP_LOGW(TAG, "ui_menu_on_touch() failed: %s (logged once)",
                     esp_err_to_name(err));
        }
    }

    if (!feed) {
        return;
    }
    const esp_err_t err = ui_menu_poll();
    if (err != ESP_OK && !*warned_once) {
        *warned_once = true;
        ESP_LOGW(TAG, "ui_menu_poll() failed: %s (logged once)",
                 esp_err_to_name(err));
    }
}

/* --- Task ----------------------------------------------------------------- */

static void lvgl_task(void *arg)
{
    (void)arg;

    /* The EFFECTIVE period, not the requested one: the sleep is a whole number
       of FreeRTOS ticks, and at CONFIG_FREERTOS_HZ=100 that is 10 ms per tick.
       A line that printed a request the task does not honour would make the
       next bench reader trust the wrong number. */
    ESP_LOGI(TAG, "lvgl_task started: core %d, prio %d, stack %u B, %d ms period "
                  "(%u tick(s) of %d ms; requested %d ms)",
             LVGL_TASK_CORE, LVGL_TASK_PRIO, (unsigned)LVGL_TASK_STACK_BYTES,
             (int)(LVGL_TASK_PERIOD_TICKS * portTICK_PERIOD_MS),
             (unsigned)LVGL_TASK_PERIOD_TICKS, (int)portTICK_PERIOD_MS,
             LVGL_TASK_PERIOD_MS);

    lvgl_wdt_subscribe();
    const bool face_ok = lvgl_build_face();

    /* The menu overlay's owner-task record (ui_menu.c). ui_menu_init() creates
     * nothing; it only names THIS task as the one allowed to build and delete
     * the sheet, which is the run-time half of "all LVGL calls on lvgl_task". */
    const esp_err_t menu_err = ui_menu_init();
    if (menu_err != ESP_OK) {
        ESP_LOGW(TAG, "ui_menu_init() failed: %s -- the touch menu will refuse "
                      "its calls", esp_err_to_name(menu_err));
    }

    uint32_t frames = 0;
    bool wdt_warned = false;
    bool clock_warned = false;
    bool prayer_warned = false;
    bool sensor_warned = false;
    bool indicator_warned = false;
    bool setup_warned = false;
    bool touch_warned = false;

    for (;;) {
        /* The OOBE setup screen first, and it owns the pass when it is up: a
           provisioning AP replaces the face with the WiFi QR, and the feeds
           below are skipped so nothing redraws under or over it. Both edges
           happen here -- the screen is loaded on the tick the AP comes up and
           deleted on the tick it goes down, before the feeds run, so the face
           resumes in the same iteration the panel is handed back. */
        const bool setup = lvgl_feed_setup(&setup_warned);

        /* The setup screen and the touch menu are exclusive owners of the panel,
         * and the menu loses: it lives on the top layer, so it would sit ON the
         * setup QR. Close it on the tick the AP takes the panel; the setup
         * screen then owns the glass until it goes down again. */
        if (setup && ui_menu_is_open()) {
            const esp_err_t cerr = ui_menu_close("provisioning AP up");
            if (cerr != ESP_OK && !touch_warned) {
                touch_warned = true;
                ESP_LOGW(TAG, "ui_menu_close() failed: %s (logged once)",
                         esp_err_to_name(cerr));
            }
        }

        if (!setup) {
            /* Prayer times first: lvgl_feed_prayers() drains the signal queue
               and applies a snapshot, lvgl_feed_clock() then re-derives the
               status line from the fresh snapshot in the same pass. Both are
               throttled on their own clocks, so most iterations do nothing
               here. Every one of these calls is on this task (core 1): nothing
               on core 0 touches LVGL. */
            lvgl_feed_prayers(face_ok, &prayer_warned);

            /* Before the handler, so a second that has just turned is drawn in
               this iteration rather than the next one. */
            lvgl_feed_clock(face_ok, &clock_warned);

            /* Sensor chips, 5 s throttle; hidden for every false (see the
               function). */
            lvgl_feed_sensors(face_ok, &sensor_warned);

            /* Speaker + night-lamp indicators (Phase 2c-2): the same core-1 poll
               path, lamp every 1 s (100 ms getter timeout), adhan config every
               10 s (1 s getter timeout); each hidden until its source reports a
               live feature. */
            lvgl_feed_indicators(face_ok, &indicator_warned);
        }

        /* Touch, in both modes: drained always (so the 8-deep queue cannot fill
         * with events from before the setup screen), handed to the menu only
         * while the face owns the panel. The face's feeds above keep running
         * while the menu is open on purpose -- the clock keeps ticking behind
         * the translucent sheet instead of freezing. Before the handler, so a
         * button's new label is drawn in this iteration. */
        lvgl_feed_touch(!setup, &touch_warned);

        /* The only LVGL entry point called from this task. Returns once the
           timers that are due have run, which includes any pending flush --
           LVGL renders and calls flush_cb from inside this call, i.e. on THIS
           task, which is the property the driver's scratch assert checks. The
           return is the ms until LVGL's next timer is due, or LV_NO_TIMER_READY
           (0xFFFFFFFF) when no timer is armed -- that sentinel is not a
           duration and must never reach a delay or a "%u ms" log field. */
        uint32_t wait_ms = lv_timer_handler();

        /* Feed on work or on the bounded sleep, never on the clock: see the
           TWDT comment in core_os.c. */
        lvgl_wdt_feed(&wdt_warned);

        /* Both the sentinel and any long idle collapse to the poll period: the
           return is a hint from LVGL, not a deadline. Sleeping "until the next
           LVGL timer" would put this task to bed for a 30 s clock refresh --
           longer than the task watchdog budget it is subscribed to -- and the
           period is the only bound on how late a future input-driven
           invalidation is drawn. */
        const bool no_timer = (wait_ms == LV_NO_TIMER_READY);
        if (no_timer || wait_ms > LVGL_TASK_PERIOD_MS) {
            wait_ms = LVGL_TASK_PERIOD_MS;
        }

        if (++frames == LVGL_STACK_LOG_FRAMES) {
            if (no_timer) {
                /* The unfiltered sentinel logged as "waited 4294967295 ms":
                   it is a code, not a duration, so it is named, not printed. */
                ESP_LOGI(TAG, "lvgl_task stack high-water: %u B free of %u B "
                              "after %u handler calls (no timer ready on the "
                              "last one)",
                         (unsigned)uxTaskGetStackHighWaterMark(NULL),
                         (unsigned)LVGL_TASK_STACK_BYTES, (unsigned)frames);
            } else {
                ESP_LOGI(TAG, "lvgl_task stack high-water: %u B free of %u B "
                              "after %u handler calls (LVGL waited %u ms on the "
                              "last one)",
                         (unsigned)uxTaskGetStackHighWaterMark(NULL),
                         (unsigned)LVGL_TASK_STACK_BYTES, (unsigned)frames,
                         (unsigned)wait_ms);
            }
        }

        /* Always sleep: LVGL v8.3's lv_timer_handler() never waits -- it runs
           the timers that are due and returns, and the caller owns the delay
           (managed_components/lvgl__lvgl/src/misc/lv_timer.c:67-145). This
           delay is therefore the task's only pacing, and the only thing that
           keeps it off the SPI bus between frames. Never delay ZERO
           ticks: pdMS_TO_TICKS() rounds down, so at CONFIG_FREERTOS_HZ=100
           anything under 10 ms becomes 0, and vTaskDelay(0) does not block --
           it yields, and a prio-2 task that only yields starves IDLE1 (prio 0),
           which the task watchdog watches through the idle mask (0x03). That
           was the Phase 1 boot loop: TWDT abort every ~7.4 s (bench
           2026-12-18). The period is a whole number of ticks (asserted at the
           top of this file); this clamp is the belt for a wait_ms that is not
           one. */
        TickType_t ticks = pdMS_TO_TICKS(wait_ms);
        if (ticks == 0) {
            ticks = 1;
        }
        vTaskDelay(ticks);
    }
}

/* --- Start ---------------------------------------------------------------- */

esp_err_t lvgl_port_start(void)
{
    /* One display, one drawing task (plan section 5). A second call would
       register a second display driver and a second flush owner over the same
       panel -- the state the driver's scratch-ownership assert exists to catch,
       which is why it is refused here instead of asserted there. */
    if (s_disp != NULL) {
        ESP_LOGE(TAG, "lvgl_port_start() called twice: LVGL is already drawing");
        return ESP_ERR_INVALID_STATE;
    }

    /* The frame comes from the HAL, which already resolved this board's
       mounting: on the rig PDL_DISPLAY_ORIENTATION_LANDSCAPE makes it 480x320
       (pdl_pins_es3c40p.h -> hal_display_st7796s.c). 0 means the backend is
       headless or HAL_Display_Init() has not run -- there is no frame to
       register, and a display registered at 0x0 draws nothing. */
    const int hor = HAL_Display_GetWidth();
    const int ver = HAL_Display_GetHeight();
    if (hor <= 0 || ver <= 0) {
        ESP_LOGE(TAG, "display HAL reports no frame (%dx%d): HAL_Display_Init() "
                      "has not run -- no LVGL display registered", hor, ver);
        return ESP_ERR_INVALID_STATE;
    }

    /* The flush callback is a dense-rect blit and nothing else. A backend
       without that op (mock, remote) answers false here; this port has no
       second flush path to fall back to, and asking again per frame would log
       the same HAL_ERR_DEV a hundred times a second. */
    if (!HAL_Display_HasBlitRect()) {
        ESP_LOGE(TAG, "active display backend has no rect blit: the LVGL flush "
                      "path can only draw through HAL_Display_BlitRect()");
        return ESP_ERR_INVALID_STATE;
    }

    /* Two strips, internal SRAM, DMA-capable (plan section 4 -- the DMA
       engine cannot read PSRAM). Sized from the RESOLVED frame width, never
       from a literal: 480x40x2 = 38,400 B each on the rig, 320x40x2 = 25,600 B
       if this port is enabled on the V4 frame at the P4 cutover. */
    const size_t strip_px = (size_t)hor * (size_t)LVGL_STRIP_LINES;
    const size_t strip_bytes = strip_px * sizeof(lv_color_t);

    void *buf1 = heap_caps_malloc(strip_bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    void *buf2 = (buf1 != NULL)
                     ? heap_caps_malloc(strip_bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA)
                     : NULL;
    if (buf1 == NULL || buf2 == NULL) {
        /* Fatal for the UI, not for the clock: the caller reports it and the
           services still run. Both buffers are freed so a failed start leaks
           nothing -- the port cannot be retried after lv_init() anyway. */
        ESP_LOGE(TAG, "draw strips not allocated: %u B x 2 (internal|DMA), "
                      "buf1=%s buf2=%s -- internal SRAM exhausted",
                 (unsigned)strip_bytes, buf1 != NULL ? "ok" : "FAILED",
                 buf2 != NULL ? "ok" : "FAILED");
        if (buf1 != NULL) {
            heap_caps_free(buf1);
        }
        if (buf2 != NULL) {
            heap_caps_free(buf2);
        }
        return ESP_ERR_NO_MEM;
    }

    /* Report what the allocation actually got rather than what it asked for.
       The flush hands these pointers to the SPI DMA engine, so "internal" and
       "dma_capable" are the two properties that must be true on the bench, not
       two properties the allocator was merely asked for. */
    ESP_LOGI(TAG, "draw strips: %u B x 2 (%dx%d px each): buf1 %p internal=%d "
                  "dma=%d, buf2 %p internal=%d dma=%d",
             (unsigned)strip_bytes, hor, LVGL_STRIP_LINES,
             buf1, (int)esp_ptr_internal(buf1), (int)esp_ptr_dma_capable(buf1),
             buf2, (int)esp_ptr_internal(buf2), (int)esp_ptr_dma_capable(buf2));

    /* Order is LVGL's: init, draw buffer, driver, register. */
    lv_init();

    lv_disp_draw_buf_init(&s_draw_buf, buf1, buf2, (uint32_t)strip_px);

    /* full_refresh stays 0 and no rotated/offset field is touched: LVGL draws
       dirty zones into the strip and hands each one to the flush callback,
       which is what keeps a ticking second off the rest of the panel. */
    lv_disp_drv_init(&s_disp_drv);
    s_disp_drv.hor_res   = (lv_coord_t)hor;
    s_disp_drv.ver_res   = (lv_coord_t)ver;
    s_disp_drv.flush_cb  = lvgl_flush_cb;
    s_disp_drv.draw_buf  = &s_draw_buf;

    s_disp = lv_disp_drv_register(&s_disp_drv);
    if (s_disp == NULL) {
        ESP_LOGE(TAG, "lv_disp_drv_register() failed: LVGL heap exhausted "
                      "(CONFIG_LV_MEM_SIZE_KILOBYTES=%d)",
                 (int)CONFIG_LV_MEM_SIZE_KILOBYTES);
        heap_caps_free(buf1);
        heap_caps_free(buf2);
        return ESP_ERR_NO_MEM;
    }

    /* 1 ms tick from esp_timer (see lvgl_tick_cb). Created and started before
       the task: the task's first lv_timer_handler() must find a clock that is
       already running, or the first refresh period starts at 0. */
    const esp_timer_create_args_t tick_args = {
        .callback = &lvgl_tick_cb,
        .arg      = NULL,
        .name     = "lvgl_tick",
    };
    esp_err_t err = esp_timer_create(&tick_args, &s_tick_timer);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_timer_create(lvgl_tick) failed: %s", esp_err_to_name(err));
        return ESP_FAIL;
    }
    err = esp_timer_start_periodic(s_tick_timer, 1000u);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_timer_start_periodic(lvgl_tick, 1000 us) failed: %s",
                 esp_err_to_name(err));
        return ESP_FAIL;
    }

    /* The prayer-times subscription (Phase 2b), before the task that drains it
       exists: a rule registered late would miss an event, and the queue is
       what makes the hand-off thread-safe -- the bus fan-out runs on the
       dispatcher task on core 0 and only ever enqueues the signal; the LVGL
       task on core 1 drains it (lvgl_feed_prayers). Depth 4: a snapshot does
       not change more often than a few times a minute, and the drain collapses
       everything queued into one read.
     *
     * Failure is NOT fatal and NOT silent: a queue or a rule that cannot be
     * created leaves the face on its 30 s safety poll -- degraded (stale by up
     * to 30 s), never blind -- which is the fallback this project's subscriber
     * failure policy asks a feature service to document (event_bus.h). It is a
     * feature, not time-essential: the clock, the status line and the portal
     * are unaffected. */
    s_prayer_q = xQueueCreate(4, sizeof(event_t));
    if (s_prayer_q == NULL) {
        ESP_LOGW(TAG, "prayer event queue not created: prayer times refresh on "
                      "the %d s safety poll only",
                 LVGL_PRAYER_POLL_MS / 1000);
    } else if (!event_bus_subscribe(s_prayer_q, EVENT_PRAYER_TIMES_UPDATED)) {
        ESP_LOGW(TAG, "EVENT_PRAYER_TIMES_UPDATED not subscribed: prayer times "
                      "refresh on the %d s safety poll only "
                      "(event bus table full?)",
                 LVGL_PRAYER_POLL_MS / 1000);
    } else {
        ESP_LOGI(TAG, "subscribed to EVENT_PRAYER_TIMES_UPDATED (queue depth 4, "
                      "signal only; snapshot read on core 1)");
    }

    /* The touch subscription (touch menu), the same queue + rule shape as the
     * prayer one above and drained on the same task. A failure is NOT fatal and
     * not silent: without it the panel is a clock with no on-device menu (the
     * clock, the prayers and the web UI are unaffected), so the port logs the
     * consequence and carries on -- and the queue is deleted, so
     * lvgl_feed_touch() short-circuits instead of reading a dead queue. */
    s_touch_q = xQueueCreate(LVGL_TOUCH_QUEUE_DEPTH, sizeof(event_t));
    if (s_touch_q == NULL) {
        ESP_LOGW(TAG, "touch queue not created: the on-device menu is "
                      "unavailable (the clock face still runs)");
    } else if (!event_bus_subscribe(s_touch_q, EVENT_TOUCH_INPUT)) {
        ESP_LOGW(TAG, "EVENT_TOUCH_INPUT not subscribed: the on-device menu is "
                      "unavailable (event bus table full?)");
        vQueueDelete(s_touch_q);
        s_touch_q = NULL;
    } else {
        ESP_LOGI(TAG, "subscribed to EVENT_TOUCH_INPUT (queue depth %d) -- "
                      "long-press or a top-right tap opens the menu",
                 LVGL_TOUCH_QUEUE_DEPTH);
    }

    /* The face layout for this boot (Phase 2c-1): one NVS read of
       "ui_lvgl"/"face", with the bench-only UI_FACE_DEFAULT when the key is
       absent (ui_face_mode.h). Read here, before the task exists, so the log
       line lands in the start-up burst even if the face fails to build -- and
       this is the only NVS access in this file. */
    s_face_mode = ui_face_mode_load();

    /* The drawing task, created last: everything it touches is already
       registered, so it cannot observe a half-built port. Pinned to core 1
       (plan section 4: core 1 = LVGL, core 0 = Wi-Fi/sensors/services). */
    const BaseType_t res = xTaskCreatePinnedToCore(lvgl_task,
                                                   "lvgl_task",
                                                   LVGL_TASK_STACK_BYTES,
                                                   NULL,
                                                   LVGL_TASK_PRIO,
                                                   NULL,
                                                   LVGL_TASK_CORE);
    if (res != pdPASS) {
        /* FATAL for the UI: this task is the one drawing task on this board,
           so no frame is ever drawn without it. Named the way core_os.c names
           its own task-create failures. */
        ESP_LOGE(TAG, "FATAL: failed to create lvgl_task: res=%ld -- no frame "
                      "is ever drawn", (long)res);
        return ESP_FAIL;
    }

    /* The facts the compile-time gates above checked, read back from the built
       image so one bench log proves which configuration actually ran. */
    ESP_LOGI(TAG, "LVGL %d.%d.%d started: %dx%d, colour %u-bit, swap=%d, "
                  "full_refresh=0, strip %d lines, tick 1 ms (LV_TICK_CUSTOM=%d)",
             (int)LVGL_VERSION_MAJOR, (int)LVGL_VERSION_MINOR, (int)LVGL_VERSION_PATCH,
             hor, ver, (unsigned)(sizeof(lv_color_t) * 8u), (int)LV_COLOR_16_SWAP,
             LVGL_STRIP_LINES, (int)LV_TICK_CUSTOM);

    return ESP_OK;
}

#else /* !defined(PDL_UI_BACKEND_LVGL) */

/* Every board except the one that sets PDL_UI_BACKEND_LVGL (today: only
 * pdl_pins_es3c40p.h). This file compiles to an empty translation unit -- the
 * same shape as components/hil/src/hil_display_diag.c on a build without
 * CHRONOLINK_TEST_HOOKS. lvgl_port_start() is not defined here and nothing on
 * such a board calls it, so no LVGL archive member is pulled in by the linker
 * and the V4 image stays the pre-LVGL image byte for byte.
 *
 * The LVGL dependency itself is declared unconditionally in idf_component.yml.
 * That is deliberate: the board is chosen in pdl_pins.h (a compile-time header
 * inside the HAL), while CMake -- and the component manager's manifest rules --
 * run before any compiler sees that header, and PlatformIO does not forward
 * board flags into the CMake configure. A conditional requirement would
 * therefore need a second, parallel source of the board fact that can drift
 * from the header, which docs/CONFIGURATION_RULES.md section 1 forbids. The
 * cost of the unconditional declaration is compile time on the V4 env; the
 * cost of the second knob would be a build that disagrees with the board.
 */

#endif /* PDL_UI_BACKEND_LVGL */



