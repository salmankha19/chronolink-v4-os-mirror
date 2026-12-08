#include "core_os.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_task_wdt.h"
#include "freertos/timers.h"
#include "event_bus.h"
#include "state_manager.h"
#include "display_manager.h"
#include "boot_events.h"
#include <stdbool.h>
#include <string.h>

static const char *TAG = "core_os";

/* --------------------------------------------------------------------------
 * Return-value contract -- the severity ladder, encoded once here and read by
 * boot_manager.c. Do not re-derive it per call site.
 *
 * core_os_init()
 *   either queue fails to be created  -> FATAL, ESP_ERR_NO_MEM.
 *       Returned before event_bus_init(), so the event bus, the state manager
 *       and the display manager do not exist -- and there is no queue on which
 *       to publish BOOT_STATUS_FAIL. The caller logs and aborts.
 *   heartbeat timer create or start   -> DEGRADED: ESP_LOGW, carry on,
 *       return ESP_OK. The bus, the state manager and the display manager are
 *       already up; a missing 1 Hz EVENT_BOOT_HEALTH is a lost signal, not a
 *       lost kernel, so it is not a reason to refuse to boot. Before this rule
 *       both timer failures returned early -- i.e. they aborted init AFTER the
 *       bus existed: the wrong severity attached to the wrong stage.
 *
 * core_os_start()
 *   any of the four task creates      -> FATAL, ESP_FAIL, and the log names
 *       the task. With no event dispatcher the 32-slot bus is never drained;
 *       with no core1 pump no frame is ever drawn. Either way the kernel is
 *       not running. Tasks created before the failing one keep running -- this
 *       file does not tear them down, the caller aborts the boot.
 *   BOOT_FLAG_SAFE_MODE               -> ESP_OK, no dispatcher, no pump.
 *       A deliberate skip, not a failure.
 *   task watchdog configure fails     -> DEGRADED: ESP_LOGE, carry on, ESP_OK.
 *       The TWDT is a safety net around the kernel, not a precondition for it.
 *       Refusing to boot because the net could not be raised would turn a
 *       missing guard into an outage. See "Task watchdog" below.
 *
 * Neither fatal path recovers here. The caller (app_main()) acts on the error:
 * it attempts an OTA rollback and halts only when there is no candidate to
 * revert to -- see docs/DEFERRED_WORK.md A4 for that no-candidate branch.
 * -------------------------------------------------------------------------- */

/* --------------------------------------------------------------------------
 * Task watchdog (TWDT) -- docs/DEFERRED_WORK.md B4
 *
 * What is watched: the four kernel tasks (event_disp, state_q, core0_task,
 * core1_task) plus -- untouched, exactly as IDF configured it at startup -- the
 * two idle tasks.
 *
 * Where they are fed: on *work*, not on the clock. A display that has not
 * changed in an hour is not frozen, so "my loop came round again" proves
 * nothing. "I finished a frame" and "I waited one bounded period and there was
 * nothing to do" both do. Each task therefore feeds at the one place it can
 * show progress:
 *
 *   event_disp   after event_bus_receive() returns, event or not
 *   state_q      after xQueueReceive() returns, message or not
 *   core0_task   after its 1 s sleep completes
 *   core1_task   after display_manager_process_frame_wait() returns, frame or not
 *
 * The second half of each pair is the fallback: an idle system still feeds, but
 * only because the bounded wait it was sitting in expired. A task wedged inside
 * a wait, a lock or a driver call never reaches its feed point -- which is the
 * condition a watchdog exists to catch, and the reason "feed on every wake"
 * (the tempting one-liner) is wrong: it feeds the wedge.
 *
 * Consequence for the two dispatchers: their waits must be bounded. The 1 Hz
 * heartbeat publishes every second, so `portMAX_DELAY` would appear to work --
 * right up to the moment that timer fails to start, which core_os_init()
 * explicitly allows as a degraded boot. There would then be no event at all,
 * the wait would never return, and with panic-on-timeout the device would
 * reboot every five seconds forever. A bounded receive removes that class.
 *
 * Configuration happens in core_os_start(), once the tasks exist. It goes
 * through esp_task_wdt_init() and falls back to esp_task_wdt_reconfigure():
 * CONFIG_ESP_TASK_WDT_INIT=y makes esp_system initialize the TWDT in
 * freertos/app_startup.c before app_main() runs, so a bare init() here would
 * return ESP_ERR_INVALID_STATE and leave trigger_panic at the Kconfig default
 * (n -- print and carry on, which does not reboot a frozen clock).
 *
 * What this changes, in one line: the TWDT already watches the two idle tasks
 * and already prints a backtrace when one starves; the only behavioural change
 * is that a trip now reboots. So the exposures worth knowing about are the ones
 * that already print today -- a ~300 ms panel re-init, the ~1 s background
 * timetable regen, flash writes during OTA. All sit inside a 5 s timeout with
 * room to spare, but none has been measured on hardware under load, and a
 * reboot loop is a much louder failure than a log line: verify on the bench,
 * and if a legitimate long compute ever starts tripping it, the fix is to make
 * that compute yield -- not to widen the timeout until the watchdog stops
 * noticing.
 * -------------------------------------------------------------------------- */

/* Timeout from the real Kconfig symbol; the 5000 fallback only matters if
 * CONFIG_ESP_TASK_WDT_TIMEOUT_S is absent (it is defined whenever
 * CONFIG_ESP_TASK_WDT_INIT=y, which is the only case where the code below is
 * reachable at all). 5 s is ~16x a full panel re-init (~300 ms) and 5x the
 * slowest feed point, so no legitimate frame can trip it. */
#if defined(CONFIG_ESP_TASK_WDT_TIMEOUT_S)
#define WDT_TIMEOUT_MS ((uint32_t)CONFIG_ESP_TASK_WDT_TIMEOUT_S * 1000u)
#else
#define WDT_TIMEOUT_MS 5000u
#endif

/* How long a core-0 dispatcher is prepared to wait with nothing to do. Bounded
 * for the watchdog reason above; 1 s keeps every feed point inside a fifth of
 * the timeout even when the waking event is late. */
#define CORE0_WAIT_TICKS pdMS_TO_TICKS(1000)

/* The idle-core mask IDF applied at startup, rebuilt from the same Kconfig
 * symbols freertos/app_startup.c uses. A reconfigure that passed a different
 * mask would silently add or drop idle-task coverage, and those entries are the
 * only CPU-starvation detector in the system. */
#if defined(CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU0)
#define WDT_IDLE_CPU0_BIT (1u << 0)
#else
#define WDT_IDLE_CPU0_BIT 0u
#endif
#if defined(CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU1)
#define WDT_IDLE_CPU1_BIT (1u << 1)
#else
#define WDT_IDLE_CPU1_BIT 0u
#endif
#define WDT_IDLE_CORE_MASK (WDT_IDLE_CPU0_BIT | WDT_IDLE_CPU1_BIT)

#if CONFIG_ESP_TASK_WDT_EN

/* Subscribe the calling task. esp_task_wdt_add(NULL) means "the current task",
 * which is why this runs inside each task and not in core_os_start(): four
 * calls there would subscribe core_os_start()'s own caller once and fail the
 * next three with ESP_ERR_INVALID_ARG, and the created task handles are not
 * kept. Subscribing from inside the task also removes the start-up race --
 * these tasks preempt the caller the moment xTaskCreatePinnedToCore() returns. */
static void wdt_subscribe_self(const char *task_name)
{
    esp_err_t err = esp_task_wdt_add(NULL);

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "%s subscribed to the task watchdog (%u ms timeout)",
                 task_name, (unsigned)WDT_TIMEOUT_MS);
        return;
    }

    /* Not fatal: a task that cannot be watched still does its job. The feed
     * that follows fails with ESP_ERR_NOT_FOUND and is logged once by
     * wdt_feed(). */
    ESP_LOGW(TAG, "%s could not subscribe to the task watchdog: %s -- running "
                  "unmonitored", task_name, esp_err_to_name(err));
}

/* Feed the watchdog on behalf of the calling task. A failure is logged once and
 * then sat on: repeating it every second would bury the console without making
 * the task any safer. */
static void wdt_feed(bool *warned_once)
{
    esp_err_t err = esp_task_wdt_reset();

    if (err == ESP_OK || *warned_once) {
        return;
    }

    *warned_once = true;
    ESP_LOGW(TAG, "task watchdog reset failed: %s -- this task is not being "
                  "fed (logged once)", esp_err_to_name(err));
}

#else /* !CONFIG_ESP_TASK_WDT_EN */

/* The driver is not compiled in, so there is nothing to subscribe to or feed.
 * Both helpers stay defined so the task loops below contain no #if: the
 * watchdog is an optional guard, and its absence must not fork the code that
 * actually draws the clock. */
static void wdt_subscribe_self(const char *task_name)
{
    ESP_LOGW(TAG, "%s not monitored: CONFIG_ESP_TASK_WDT_EN=n", task_name);
}

static void wdt_feed(bool *warned_once)
{
    (void)warned_once;
}

#endif /* CONFIG_ESP_TASK_WDT_EN */

/* Global handles for OS primitives */
static QueueHandle_t g_event_queue = NULL;
static QueueHandle_t g_state_queue = NULL;
static TimerHandle_t g_heartbeat_timer = NULL;

/* Cached boot flags */
static boot_flags_t g_boot_flags = 0;

/* Uptime helper: microseconds since boot, 64-bit.
 *
 * esp_timer_get_time() returns int64_t and is monotonic from boot; the cast to
 * uint64_t drops nothing because the value is never negative. This replaced
 * xTaskGetTickCount() * portTICK_PERIOD_MS held in a uint32_t, which wrapped
 * after ~2^32 ms = ~49.7 days -- on a clock that is meant to run for years.
 * The tick-derived value also carried a 10 ms resolution (CONFIG_FREERTOS_HZ is
 * 100) and would stop advancing during light sleep once CONFIG_PM_ENABLE is
 * turned on; esp_timer counts microseconds and is unaffected. */
static uint64_t get_uptime_us(void)
{
    return (uint64_t)esp_timer_get_time();
}

static void heartbeat_timer_cb(TimerHandle_t xTimer)
{
    (void)xTimer;
    ESP_LOGD(TAG, "Heartbeat timer tick");

    event_t evt;
    boot_event_payload_u p;
    boot_event_init_health(&p, BOOT_STAGE_NONE, 0, get_uptime_us(), 0);
    event_init_payload(&evt, EVENT_BOOT_HEALTH, &p, sizeof(p));
    event_bus_publish(&evt);

    if (g_state_queue) {
        os_state_msg_t msg = { .id = 0, .value = 0 };
        (void)xQueueSend(g_state_queue, &msg, 0);
    }
}

esp_err_t core_os_init(boot_flags_t boot_flags)
{
    ESP_LOGI(TAG, "Core OS init start");

    /* 1. Cache boot flags */
    g_boot_flags = boot_flags;
    ESP_LOGI(TAG,
             "Boot flags: safe_mode=%d factory_reset=%d ota_allowed=%d",
             (g_boot_flags & BOOT_FLAG_SAFE_MODE) != 0,
             (g_boot_flags & BOOT_FLAG_FACTORY_RESET) != 0,
             (g_boot_flags & BOOT_FLAG_OTA_ALLOWED) != 0);

    /* 2. Create queues */
    g_event_queue = xQueueCreate(32, sizeof(event_t));
    g_state_queue = xQueueCreate(8, sizeof(os_state_msg_t));

    if (!g_event_queue || !g_state_queue) {
        /* FATAL (see the severity table at the top). Nothing below this line
           runs, so event_bus_init() is never reached: there is no bus to
           publish a failure on -- only this log. */
        ESP_LOGE(TAG, "FATAL: failed to create OS queues: event=%p state=%p -- "
                      "no event bus, no state manager, no display manager",
                 (void*)g_event_queue, (void*)g_state_queue);
        return ESP_ERR_NO_MEM;
    }

    /* Initialize Event Bus with the created queue */
    event_bus_init(g_event_queue);

    /* Initialize State Manager with the state queue */
    state_manager_init(g_state_queue);

    /* Display Manager integration point: Core 1 consumes declarative JSON frames. */
    display_manager_init();

    /* 3. Create timers */
    g_heartbeat_timer = xTimerCreate("heartbeat",
                                     pdMS_TO_TICKS(1000),
                                     pdTRUE,
                                     NULL,
                                     heartbeat_timer_cb);
    /* DEGRADED, not fatal (see the severity table at the top): the bus, the
       state manager and the display manager are already up, so a missing 1 Hz
       EVENT_BOOT_HEALTH costs a signal, not the kernel. Log and carry on. */
    if (!g_heartbeat_timer) {
        ESP_LOGW(TAG, "heartbeat timer create failed -- continuing without a "
                      "1 Hz EVENT_BOOT_HEALTH");
    } else if (xTimerStart(g_heartbeat_timer, 0) != pdPASS) {
        ESP_LOGW(TAG, "heartbeat timer start failed -- continuing without a "
                      "1 Hz EVENT_BOOT_HEALTH");
    }

    /* 4. Safe mode handling (no services, minimal OS) */
    if (g_boot_flags & BOOT_FLAG_SAFE_MODE) {
        ESP_LOGW(TAG, "Safe mode active: core_os_start() will skip normal services");
    }

    ESP_LOGI(TAG, "Core OS init complete");
    return ESP_OK;
}

/* --------------------------------------------------------------------------
 * Event bus dispatcher task
 *
 * Drains the kernel event queue. Nothing consumed the bus before this task,
 * so the 32-slot queue filled up and event_bus_publish() evicted its oldest
 * entries (typically the 1 Hz heartbeat). Each event is logged at DEBUG and
 * then forwarded to any registered subscriber queues via event_bus_dispatch()
 * (mechanism only as of PR 5b-1; no subscriber is registered yet).
 * -------------------------------------------------------------------------- */
static void event_dispatch_task(void *arg)
{
    (void)arg;
    event_t e;
    bool wdt_warned = false;

    ESP_LOGI(TAG, "event_dispatch_task started");
    wdt_subscribe_self("event_disp");

    for (;;) {
        /* Bounded wait, not portMAX_DELAY: the feed point below is only a real
           fallback if this call can return with nothing to do. See "Task
           watchdog" at the top of this file. */
        if (event_bus_receive(&e, CORE0_WAIT_TICKS)) {
            ESP_LOGD(TAG, "event type=%d", (int)e.type);
            event_bus_dispatch(&e);
        }

        /* Work done: an event was dispatched, or the wait expired empty. */
        wdt_feed(&wdt_warned);
    }
}

/* --------------------------------------------------------------------------
 * State queue dispatcher task
 *
 * Reads os_state_msg_t items from g_state_queue and forwards them to the
 * state_manager reducer via state_manager_dispatch(). Keeps reducer calls
 * serialized and off the producers' context.
 * -------------------------------------------------------------------------- */
static void state_queue_task(void *arg)
{
    (void)arg;
    os_state_msg_t msg;
    bool wdt_warned = false;

    ESP_LOGI(TAG, "state_queue_task started");
    wdt_subscribe_self("state_q");

    for (;;) {
        if (g_state_queue == NULL) {
            vTaskDelay(CORE0_WAIT_TICKS);
            wdt_feed(&wdt_warned);
            continue;
        }

        /* Bounded wait, same rule as event_disp above: the reducer's feed point
           is only a fallback if this call can return empty. */
        if (xQueueReceive(g_state_queue, &msg, CORE0_WAIT_TICKS) == pdTRUE) {
            /* Dispatch into state manager */
            state_manager_dispatch(&msg);
        }

        /* Work done: a message was reduced, or the wait expired empty. */
        wdt_feed(&wdt_warned);
    }
}

/* --------------------------------------------------------------------------
 * Core tasks (placeholders)
 * -------------------------------------------------------------------------- */

/* core1_task is the display pump. Its configured stack is spelled once here so
 * the stack high-water log below reports against the same number the task was
 * created with. */
#define CORE1_TASK_STACK_BYTES 4096

/* How long the pump is prepared to sleep with nothing to draw. Bounded on
 * purpose: portMAX_DELAY would make a lost frame a silently frozen display,
 * and a wake every second is this task's task-watchdog fallback feed point
 * (see "Task watchdog" at the top of this file), without costing anything when
 * a frame arrives sooner (xQueueReceive returns the moment one is queued). */
#define CORE1_WAIT_TICKS pdMS_TO_TICKS(1000)

/* Frames to execute before the stack is sampled. One shot: after 64 frames the
 * deepest path (a 772 B frame on the stack, log formatting, the SPI call chain)
 * has certainly run. An estimate was all the review could offer; this is the
 * number for the bench to read off the log. */
#define CORE1_STACK_LOG_FRAMES 64u

static void core1_maybe_log_stack(uint32_t frames)
{
    static bool logged = false;

    if (logged || frames < CORE1_STACK_LOG_FRAMES) {
        return;
    }
    logged = true;

    ESP_LOGI(TAG, "core1_task stack high-water mark: %u B free of %u B after %u frames",
             (unsigned)uxTaskGetStackHighWaterMark(NULL),
             (unsigned)CORE1_TASK_STACK_BYTES,
             (unsigned)frames);
}

static void core0_task(void *arg)
{
    ESP_LOGI(TAG, "Core0 task started (system/network)");
    (void)arg;

    bool wdt_warned = false;
    wdt_subscribe_self("core0_task");

    for (;;) {
        /* Later: Time Engine, Network Service, OTA, storage background work */
        vTaskDelay(CORE0_WAIT_TICKS);

        /* Feed after the sleep, not before it: a completed delay is the proof
           that this task is not stuck. Nothing else runs on this loop yet, so
           the wake itself is the work. */
        wdt_feed(&wdt_warned);
    }
}

static void core1_task(void *arg)
{
    ESP_LOGI(TAG, "Core1 task started (UI/display)");
    (void)arg;

    uint32_t frames = 0;
    bool wdt_warned = false;
    wdt_subscribe_self("core1_task");

    for (;;) {
        /* Event-driven: block until a frame is queued, then execute exactly one
           and go back to sleep. The send itself unblocks the receive -- the
           producer's core-0 send dispatches this core-1 task -- so a submitted
           frame is drawn on that wake-up, not one tick later. The old loop slept
           a fixed 16 ms between polls, so a frame could sit that long; this one
           waits for no timer at all while frames keep arriving, and an idle
           system drops from about 62 wakes a second to one. The wait is bounded
           (CORE1_WAIT_TICKS, not portMAX_DELAY) so the pump cannot sleep forever
           if a frame is ever lost, and so there is a periodic wake point: that
           point is the task watchdog's fallback feed, below. */
        if (display_manager_process_frame_wait(CORE1_WAIT_TICKS)) {
            core1_maybe_log_stack(++frames);
        }

        /* Feed on both outcomes. true  = a frame was executed (work done).
           false = the bounded wait expired with nothing to draw (a full cycle
           of the loop completed). Either way this line proves the pump is
           turning; a pump wedged inside a SPI transfer, a panel re-init or a
           queue wait never reaches it, which is what the watchdog is for. A
           display that simply has nothing new to show still reaches it once a
           second. */
        wdt_feed(&wdt_warned);
    }
}

/* --------------------------------------------------------------------------
 * Start kernel tasks and the state queue dispatcher
 * -------------------------------------------------------------------------- */
esp_err_t core_os_start(void)
{
    ESP_LOGI(TAG, "Core OS start");

    if (g_boot_flags & BOOT_FLAG_SAFE_MODE) {
        /* Deliberate skip, not a failure: no dispatcher, no state pump, no
           core0/core1. ESP_OK, so boot_manager publishes its stages
           normally. See the severity table at the top of this file. */
        ESP_LOGW(TAG, "Safe mode: skipping normal service tasks (placeholder)");
        return ESP_OK;
    }

    /* Start the event bus dispatcher first. The heartbeat timer is already
       running (started in core_os_init) and boot_manager publishes the
       boot-stage and READY events around this call, so an undrained queue
       would evict its oldest entries. Created before state_q/core0/core1 so
       the queue is drained from the first event onward. */
    BaseType_t res_evt = xTaskCreatePinnedToCore(event_dispatch_task,
                                                 "event_disp",
                                                 3072,
                                                 NULL,
                                                 tskIDLE_PRIORITY + 4,
                                                 NULL,
                                                 0); /* pin to core 0 */
    if (res_evt != pdPASS) {
        /* FATAL: with no dispatcher nothing drains the 32-slot bus, so the
           boot-stage events published around this call evict the oldest
           entries instead of being consumed. */
        ESP_LOGE(TAG, "FATAL: failed to create event_dispatch_task: res=%ld",
                 (long)res_evt);
        return ESP_FAIL;
    }

    /* Start the state queue dispatcher next so posted events are handled */
    BaseType_t res_state = xTaskCreatePinnedToCore(state_queue_task,
                                                   "state_q",
                                                   4096,
                                                   NULL,
                                                   tskIDLE_PRIORITY + 3,
                                                   NULL,
                                                   0); /* pin to core 0 */
    if (res_state != pdPASS) {
        /* FATAL: no reducer dispatcher, so nothing posted on the state queue
           is ever consumed. */
        ESP_LOGE(TAG, "FATAL: failed to create state_queue_task: res=%ld",
                 (long)res_state);
        return ESP_FAIL;
    }

    BaseType_t res0 = xTaskCreatePinnedToCore(core0_task,
                                              "core0_task",
                                              4096,
                                              NULL,
                                              5,
                                              NULL,
                                              0);
    if (res0 != pdPASS) {
        /* FATAL, and named: without the system/network task the services that
           land on core 0 have no owner. */
        ESP_LOGE(TAG, "FATAL: failed to create core0_task: res=%ld", (long)res0);
        return ESP_FAIL;
    }

    BaseType_t res1 = xTaskCreatePinnedToCore(core1_task,
                                              "core1_task",
                                              CORE1_TASK_STACK_BYTES,
                                              NULL,
                                              5,
                                              NULL,
                                              1);
    if (res1 != pdPASS) {
        /* FATAL, and named: without the display pump no frame is ever drawn. */
        ESP_LOGE(TAG, "FATAL: failed to create core1_task: res=%ld", (long)res1);
        return ESP_FAIL;
    }

    /* Arm the task watchdog now that all four tasks exist.
       Order matters: the tasks subscribe themselves (wdt_subscribe_self() at
       the top of each loop) and start feeding against the TWDT esp_system
       already initialized before app_main(). This call only tightens it -- the
       timeout is the same 5 s it already had, but trigger_panic goes from the
       Kconfig default (n: print a backtrace and carry on, which a frozen clock
       reading its own backtrace survives) to true (reboot). Nothing between
       boot and here changes, so a failure below cannot leave the system less
       protected than it was a moment ago -- it leaves it as loosely protected
       as it has been all along, and says so.

       Reachable only when not in safe mode: the early return above has already
       skipped task creation, and a watchdog with nothing of ours subscribed is
       not worth arming. */
#if CONFIG_ESP_TASK_WDT_EN
    const esp_task_wdt_config_t wdt_cfg = {
        .timeout_ms = WDT_TIMEOUT_MS,
        .idle_core_mask = WDT_IDLE_CORE_MASK,
        .trigger_panic = true,
    };

    esp_err_t wdt_err = esp_task_wdt_init(&wdt_cfg);

    if (wdt_err == ESP_ERR_INVALID_STATE) {
        /* The expected path, not an error: CONFIG_ESP_TASK_WDT_INIT=y makes
           esp_system call esp_task_wdt_init() from app_startup.c before
           app_main() is entered, so the TWDT is already running and only a
           reconfigure can change it. */
        wdt_err = esp_task_wdt_reconfigure(&wdt_cfg);
    }

    if (wdt_err == ESP_OK) {
        ESP_LOGI(TAG, "Task watchdog armed: %u ms, panic on timeout, "
                      "idle mask 0x%02x",
                 (unsigned)WDT_TIMEOUT_MS, (unsigned)WDT_IDLE_CORE_MASK);
    } else {
        /* DEGRADED, not fatal -- see the severity table at the top of this
           file. The four tasks keep running; they are simply not watched. */
        ESP_LOGE(TAG, "Task watchdog configure failed: %s -- kernel tasks run "
                      "unmonitored", esp_err_to_name(wdt_err));
    }
#else
    ESP_LOGW(TAG, "Task watchdog unavailable (CONFIG_ESP_TASK_WDT_EN=n): "
                  "kernel tasks run unmonitored");
#endif

    ESP_LOGI(TAG, "Core OS start complete, tasks running");
    return ESP_OK;
}

/* --------------------------------------------------------------------------
 * Mailbox getter
 * -------------------------------------------------------------------------- */
QueueHandle_t core_os_get_state_queue(void)
{
    return g_state_queue;
}