/*
 * svc_touch.c
 *
 * ChronoLink V4 OS -- capacitive touch input (service, layer 5).
 *
 * Polls the FT6336U through the HIL only (`touch_api.h`): this file includes
 * no HAL header and no ESP-IDF driver header, so the shared I2C0 bus stays
 * invisible above the HIL (Constitution: services use HIL, never HAL).
 *
 * The one thing the HIL does not do for its caller is the release edge. The
 * controller clears its touch count on the read after the finger leaves, so a
 * lift normally arrives as HIL_TOUCH_EVENT_NONE (0), not as
 * HIL_TOUCH_EVENT_UP. handle_sample() below is the whole reason this service
 * exists: it keeps the previous sample and synthesises the missing UP, so a
 * consumer sees DOWN/UP as a matched pair.
 */
#include "svc_touch.h"

#include "event_bus.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <string.h>

static const char *TAG = "svc_touch";

#define TOUCH_POLL_MS         20     /* 50 Hz */
#define TOUCH_TASK_STACK      4096
#define TOUCH_TASK_PRIO       (tskIDLE_PRIORITY + 2)
#define TOUCH_TASK_CORE       0
#define TOUCH_FAIL_LOG_EVERY  100    /* ~2 s at 50 Hz */

/* The payload must fit event_t.data: event_init_payload() clamps to that size
   and would otherwise truncate the edge silently. 6 bytes today, data[] is 32. */
_Static_assert(sizeof(touch_event_payload_t) <= sizeof(((event_t *)0)->data),
               "touch_event_payload_t exceeds event_t.data size");

static bool          s_inited  = false;
static bool          s_started = false;
static volatile bool s_running = false;
static TaskHandle_t  s_task    = NULL;

/* Edge-detection state, owned by the poll task once start() has returned.
   init() and start() run in the caller's task before it exists, so there is
   never more than one writer and no lock is needed.

   s_last_state never holds HIL_TOUCH_EVENT_UP: a genuine UP is published and
   then normalised to NONE, so the NONE report that follows it cannot repeat
   the release. */
static uint8_t  s_last_state = HIL_TOUCH_EVENT_NONE;
static uint16_t s_last_x     = 0;
static uint16_t s_last_y     = 0;
static uint32_t s_fail_count = 0;

static void touch_task(void *arg);

/* Pack and publish one edge.

   event_bus_publish() never blocks the caller: on a full queue it evicts the
   oldest entry and retries once, so a stalled consumer costs the bus one
   event, never this task's 20 ms deadline. */
static void publish_edge(uint16_t x, uint16_t y, uint8_t event)
{
    touch_event_payload_t payload = { 0 };   /* pad byte stays 0, not stack */
    event_t evt;

    payload.x     = x;
    payload.y     = y;
    payload.event = event;

    memset(&evt, 0, sizeof(evt));
    event_init_payload(&evt, EVENT_TOUCH_INPUT, &payload, sizeof(payload));
    event_bus_publish(&evt);
}

/* Turn one successful sample into at most one edge.
 *
 * Rules, in the order they are applied:
 *
 *   DOWN  -> publish only when the previous state was NONE (press edge).
 *            The controller repeats DOWN while a finger rests without moving;
 *            none of those repeats is a new press.
 *   MOVE  -> publish only when x or y actually changed, so a motionless
 *            finger produces no 50 Hz traffic. A MOVE with no press edge in
 *            between (the DOWN sample was missed) is published as DOWN, so a
 *            consumer never has to handle a drag that started without a
 *            press.
 *   UP    -> publish with that sample's coordinates (the release point), then
 *            normalise the state to NONE. Rare: see touch_api.h.
 *   NONE  -> the normal release report. Publish a synthetic UP carrying
 *            s_last_x / s_last_y, because hil_touch_read() zeroes x and y on
 *            a NONE report. This is the quirk this service exists for.
 *   else  -> not a code touch_api.c can produce; ignore the sample and keep
 *            the previous state instead of guessing an edge from it.
 */
static void handle_sample(uint16_t x, uint16_t y, uint8_t event)
{
    switch (event) {
    case HIL_TOUCH_EVENT_DOWN:
        if (s_last_state == HIL_TOUCH_EVENT_NONE) {
            publish_edge(x, y, HIL_TOUCH_EVENT_DOWN);
        }
        s_last_x     = x;
        s_last_y     = y;
        s_last_state = HIL_TOUCH_EVENT_DOWN;
        return;

    case HIL_TOUCH_EVENT_MOVE:
        if (s_last_state == HIL_TOUCH_EVENT_NONE) {
            publish_edge(x, y, HIL_TOUCH_EVENT_DOWN);
        } else if (x != s_last_x || y != s_last_y) {
            publish_edge(x, y, HIL_TOUCH_EVENT_MOVE);
        }
        s_last_x     = x;
        s_last_y     = y;
        s_last_state = HIL_TOUCH_EVENT_MOVE;
        return;

    case HIL_TOUCH_EVENT_UP:
        if (s_last_state != HIL_TOUCH_EVENT_NONE) {
            publish_edge(x, y, HIL_TOUCH_EVENT_UP);
        }
        s_last_x     = x;
        s_last_y     = y;
        s_last_state = HIL_TOUCH_EVENT_NONE;   /* normalise: no second UP */
        return;

    case HIL_TOUCH_EVENT_NONE:
        if (s_last_state != HIL_TOUCH_EVENT_NONE) {
            publish_edge(s_last_x, s_last_y, HIL_TOUCH_EVENT_UP);
        }
        s_last_state = HIL_TOUCH_EVENT_NONE;
        return;

    default:
        ESP_LOGW(TAG, "unknown touch event %u ignored", (unsigned)event);
        return;
    }
}

static void touch_task(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "task started (%d ms poll, core %d)",
             TOUCH_POLL_MS, TOUCH_TASK_CORE);

    TickType_t last_wake = xTaskGetTickCount();

    while (s_running) {
        uint16_t x   = 0;
        uint16_t y   = 0;
        uint8_t  evt = HIL_TOUCH_EVENT_NONE;

        if (!hil_touch_read(&x, &y, &evt)) {
            /* A failed read is NOT a release. touch_api.c zeroes x/y and sets
               _NONE on failure, so feeding that sample to handle_sample()
               would emit a phantom UP (and a phantom DOWN on the next read).
               Keep the edge state untouched and retry on the next poll. */
            s_fail_count++;
            if ((s_fail_count % TOUCH_FAIL_LOG_EVERY) == 1U) {
                ESP_LOGW(TAG, "%lu consecutive read failures (shared I2C0 "
                              "contention, or the controller stopped answering)",
                         (unsigned long)s_fail_count);
            }
        } else {
            if (s_fail_count != 0U) {
                ESP_LOGI(TAG, "touch reads recovered after %lu failures",
                         (unsigned long)s_fail_count);
                s_fail_count = 0;
            }
            handle_sample(x, y, evt);
        }

        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(TOUCH_POLL_MS));
    }

    s_task = NULL;
    ESP_LOGI(TAG, "task stopped");
    vTaskDelete(NULL);
}

esp_err_t svc_touch_init(void)
{
    if (s_inited) {
        return ESP_OK;
    }

    /* Blocks ~310 ms for the reset sequence (10 ms low + 300 ms settle) plus
       up to ~100 ms of probes. That is why it runs here, once, in the
       caller's task, and never inside the poll loop. */
    if (!hil_touch_init()) {
        ESP_LOGE(TAG, "FT6336U did not respond -- no touch input");
        return ESP_ERR_NOT_FOUND;
    }

    s_last_state = HIL_TOUCH_EVENT_NONE;
    s_last_x     = 0;
    s_last_y     = 0;
    s_fail_count = 0;
    s_inited     = true;

    ESP_LOGI(TAG, "initialised (panel frame %ux%u)",
             (unsigned)(HIL_TOUCH_MAX_X + 1u),
             (unsigned)(HIL_TOUCH_MAX_Y + 1u));
    return ESP_OK;
}

esp_err_t svc_touch_start(void)
{
    if (s_started) {
        return ESP_OK;
    }
    if (!s_inited) {
        esp_err_t err = svc_touch_init();
        if (err != ESP_OK) {
            return err;
        }
    }

    s_running = true;
    if (xTaskCreatePinnedToCore(touch_task, "touch", TOUCH_TASK_STACK, NULL,
                                TOUCH_TASK_PRIO, &s_task,
                                TOUCH_TASK_CORE) != pdPASS) {
        ESP_LOGE(TAG, "failed to create task");
        s_running = false;
        return ESP_ERR_NO_MEM;
    }

    s_started = true;
    ESP_LOGI(TAG, "started");
    return ESP_OK;
}

