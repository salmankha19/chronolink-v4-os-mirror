/* --------------------------------------------------------------------------
 * lvgl_port.c -- LVGL v8 drawing backend. Rig only (`PDL_UI_BACKEND_LVGL`).
 *
 * LVGL_MIGRATION_PLAN.md P1 (the port) and P2a (the face it builds). App band
 * (layer 6): owns the LVGL task, the draw strips, the display driver
 * registration and the 1 ms tick. The LVGL flush callback is the ONLY caller of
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
#include "svc_time.h"
#include "ui_prayer_face.h"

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

    const esp_err_t err = ui_prayer_face_init(s_disp);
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
 * Phase 2b replaces the poll with the event-bus wiring the rest of the face
 * needs (EVENT_TIME_UPDATE, the prayer snapshots). The cost until then is one
 * throttled snapshot read five times a second and -- because
 * ui_prayer_face_update_time() compares the formatted string before it draws --
 * one label invalidation per second. */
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

    time_t now = 0;
    if (svc_time_get_epoch(&now) != ESP_OK) {
        return;   /* no valid time yet: the face keeps its placeholder */
    }

    const esp_err_t err = ui_prayer_face_update_time((uint32_t)now);
    if (err != ESP_OK && !*warned_once) {
        *warned_once = true;
        ESP_LOGW(TAG, "ui_prayer_face_update_time() failed: %s (logged once)",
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

    uint32_t frames = 0;
    bool wdt_warned = false;
    bool clock_warned = false;

    for (;;) {
        /* Before the handler, so a second that has just turned is drawn in
           this iteration rather than the next one. */
        lvgl_feed_clock(face_ok, &clock_warned);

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



