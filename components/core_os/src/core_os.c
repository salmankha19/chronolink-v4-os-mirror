#include "core_os.h"
#include "esp_log.h"
#include "freertos/timers.h"
#include "event_bus.h"
#include "state_manager.h"
#include "display_manager.h"
#include "boot_events.h"
#include <stdbool.h>
#include <string.h>

static const char *TAG = "core_os";

/* Global handles for OS primitives */
static QueueHandle_t g_event_queue = NULL;
static QueueHandle_t g_state_queue = NULL;
static TimerHandle_t g_heartbeat_timer = NULL;

/* Cached boot flags */
static boot_flags_t g_boot_flags = 0;

/* Simple uptime helper (ms) */
static uint32_t get_uptime_ms(void)
{
    return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

static void heartbeat_timer_cb(TimerHandle_t xTimer)
{
    (void)xTimer;
    ESP_LOGD(TAG, "Heartbeat timer tick");

    event_t evt;
    boot_event_payload_u p;
    boot_event_init_health(&p, BOOT_STAGE_NONE, 0, get_uptime_ms(), 0);
    event_init_payload(&evt, EVENT_BOOT_HEALTH, &p, sizeof(p));
    event_bus_publish(&evt);

    if (g_state_queue) {
        os_state_msg_t msg = { .id = 0, .value = 0 };
        (void)xQueueSend(g_state_queue, &msg, 0);
    }
}

void core_os_init(boot_flags_t boot_flags)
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
        ESP_LOGE(TAG, "Failed to create OS queues: event=%p state=%p", (void*)g_event_queue, (void*)g_state_queue);
        return;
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
    if (!g_heartbeat_timer) {
        ESP_LOGE(TAG, "Failed to create heartbeat timer");
        return;
    }

    if (xTimerStart(g_heartbeat_timer, 0) != pdPASS) {
        ESP_LOGE(TAG, "Failed to start heartbeat timer");
        return;
    }

    /* 4. Safe mode handling (no services, minimal OS) */
    if (g_boot_flags & BOOT_FLAG_SAFE_MODE) {
        ESP_LOGW(TAG, "Safe mode active: core_os_start() will skip normal services");
    }

    ESP_LOGI(TAG, "Core OS init complete");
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

    ESP_LOGI(TAG, "event_dispatch_task started");

    for (;;) {
        if (event_bus_receive(&e, portMAX_DELAY)) {
            ESP_LOGD(TAG, "event type=%d", (int)e.type);
            event_bus_dispatch(&e);
        }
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

    ESP_LOGI(TAG, "state_queue_task started");

    for (;;) {
        if (g_state_queue == NULL) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        if (xQueueReceive(g_state_queue, &msg, portMAX_DELAY) == pdTRUE) {
            /* Dispatch into state manager */
            state_manager_dispatch(&msg);
        }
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
 * and a wake every second gives a future watchdog / housekeeping hook a
 * periodic point to hang off without costing anything when a frame arrives
 * sooner (xQueueReceive returns the moment one is queued). */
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

    for (;;) {
        /* Later: Time Engine, Network Service, OTA, storage background work */
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

static void core1_task(void *arg)
{
    ESP_LOGI(TAG, "Core1 task started (UI/display)");
    (void)arg;

    uint32_t frames = 0;

    for (;;) {
        /* Event-driven: block until a frame is queued, then execute exactly one
           and go back to sleep. The send itself unblocks the receive -- the
           producer's core-0 send dispatches this core-1 task -- so a submitted
           frame is drawn on that wake-up, not one tick later. The old loop slept
           a fixed 16 ms between polls, so a frame could sit that long; this one
           waits for no timer at all while frames keep arriving, and an idle
           system drops from about 62 wakes a second to one. The wait is bounded
           (CORE1_WAIT_TICKS, not portMAX_DELAY) so the pump cannot sleep forever
           if a frame is ever lost, and so there is a periodic wake point to hang
           a watchdog or housekeeping hook off later. */
        if (display_manager_process_frame_wait(CORE1_WAIT_TICKS)) {
            core1_maybe_log_stack(++frames);
        }
    }
}

/* --------------------------------------------------------------------------
 * Start kernel tasks and the state queue dispatcher
 * -------------------------------------------------------------------------- */
void core_os_start(void)
{
    ESP_LOGI(TAG, "Core OS start");

    if (g_boot_flags & BOOT_FLAG_SAFE_MODE) {
        ESP_LOGW(TAG, "Safe mode: skipping normal service tasks (placeholder)");
        return;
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
        ESP_LOGE(TAG, "Failed to create event_dispatch_task: res=%ld", (long)res_evt);
        return;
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
        ESP_LOGE(TAG, "Failed to create state_queue_task: res=%ld", (long)res_state);
        return;
    }

    BaseType_t res0 = xTaskCreatePinnedToCore(core0_task,
                                              "core0_task",
                                              4096,
                                              NULL,
                                              5,
                                              NULL,
                                              0);

    BaseType_t res1 = xTaskCreatePinnedToCore(core1_task,
                                              "core1_task",
                                              CORE1_TASK_STACK_BYTES,
                                              NULL,
                                              5,
                                              NULL,
                                              1);

    if (res0 != pdPASS || res1 != pdPASS) {
        ESP_LOGE(TAG, "Failed to create core tasks: res0=%ld res1=%ld",
                 (long)res0, (long)res1);
        return;
    }

    ESP_LOGI(TAG, "Core OS start complete, tasks running");
}

/* --------------------------------------------------------------------------
 * Mailbox getter
 * -------------------------------------------------------------------------- */
QueueHandle_t core_os_get_state_queue(void)
{
    return g_state_queue;
}