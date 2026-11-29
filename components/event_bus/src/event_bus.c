#include "event_bus.h"
#include "esp_log.h"
#include <string.h>
#include "boot_events.h"

static const char *TAG = "event_bus";
static QueueHandle_t g_event_queue = NULL;

/* Subscriber fan-out (PR 5b-1).
 *
 * Each entry is one (queue, type) rule, added by event_bus_subscribe() and
 * served by event_bus_dispatch(). Fixed size, no allocation. Registration is
 * expected during init only: it is not synchronised against dispatch.
 *
 * Raised 8 -> 16 on 2026-11-29, when ui_producer became the first touch
 * consumer. The tree already registered NINE rules before that (svc_time 2,
 * svc_prayer_engine_service 2, svc_led 2, svc_audio 1, svc_scheduler 2), so the
 * ninth was already being rejected with "table full" at boot -- a silent loss of
 * one of svc_scheduler's re-arm subscriptions. The tap subscription makes it
 * ten, ordered first because ui_producer_start() is called first in main.c,
 * which would otherwise have displaced two more. 16 keeps the ten live rules
 * plus six spare, at ~16 B per entry (~128 B of static RAM for the extra eight).
 *
 * Order still matters: when this table is full the events of the rejected rule
 * are simply not delivered, and nothing retries. Check the boot log for
 * "table full" whenever a new subscription is added. */
#define EVENT_BUS_MAX_SUBSCRIBERS 16

static struct {
    QueueHandle_t q;
    event_type_t  type;
    bool          used;
    uint32_t      drop_count;
} s_subs[EVENT_BUS_MAX_SUBSCRIBERS];

void event_bus_init(QueueHandle_t queue)
{
    g_event_queue = queue;
    if (queue) {
        ESP_LOGI(TAG, "Event Bus initialized (queue=%p)", (void*)g_event_queue);
    } else {
        /* The only expected caller is core_os.c passing the kernel event
           queue. A NULL here means a future caller forgot the argument;
           event_bus_publish() already handles a NULL queue by logging and
           dropping, so the device stays alive, but the log makes the
           mistake visible. */
        ESP_LOGE(TAG, "event_bus_init called with NULL queue");
    }
}

/* Publish policy: never block the caller.
 *
 * Old version waited up to 10 ms for space, which stalled the FreeRTOS
 * timer service task once the 32-slot queue filled (~32 s at 1 Hz).
 * New policy: zero-timeout send; on full, evict oldest and retry once. */
bool event_bus_publish_checked(const event_t *evt)
{
    if (!evt) return false;

    if (!g_event_queue) {
        ESP_LOGW(TAG, "event_bus_publish: no queue available, event dropped");
        return false;
    }

    static uint32_t s_drop_count = 0;

    if (xQueueSend(g_event_queue, evt, 0) == pdPASS) {
        return true;
    }

    event_t discarded;
    if (xQueueReceive(g_event_queue, &discarded, 0) == pdPASS) {
        s_drop_count++;
        if ((s_drop_count % 100U) == 1U) {
            ESP_LOGW(TAG, "event_bus_publish: queue full, dropped oldest "
                          "(total dropped=%lu, last dropped type=%d)",
                     (unsigned long)s_drop_count, (int)discarded.type);
        }
        if (xQueueSend(g_event_queue, evt, 0) == pdPASS) {
            return true;
        }
    }

    s_drop_count++;
    if ((s_drop_count % 100U) == 1U) {
        ESP_LOGD(TAG, "event_bus_publish: queue full, event dropped "
                      "(total dropped=%lu)", (unsigned long)s_drop_count);
    }
    return false;
}

void event_bus_publish(const event_t *evt)
{
    (void)event_bus_publish_checked(evt);
}

bool event_bus_receive(event_t *evt, TickType_t timeout)
{
    if (!evt || !g_event_queue)
        return false;
    return xQueueReceive(g_event_queue, evt, timeout) == pdPASS;
}

/* Register one (queue, type) rule. Idempotent: registering the same pair
 * twice succeeds and changes nothing. See event_bus.h for the threading
 * contract (call during init; not safe against event_bus_dispatch()). */
bool event_bus_subscribe(QueueHandle_t q, event_type_t type)
{
    if (!q) {
        ESP_LOGW(TAG, "event_bus_subscribe: NULL queue, type=%d rejected", (int)type);
        return false;
    }

    for (size_t i = 0; i < EVENT_BUS_MAX_SUBSCRIBERS; i++) {
        if (s_subs[i].used && s_subs[i].q == q && s_subs[i].type == type) {
            return true; /* already registered */
        }
    }

    for (size_t i = 0; i < EVENT_BUS_MAX_SUBSCRIBERS; i++) {
        if (!s_subs[i].used) {
            s_subs[i].q = q;
            s_subs[i].type = type;
            s_subs[i].drop_count = 0;
            s_subs[i].used = true;
            ESP_LOGI(TAG, "subscriber registered (queue=%p, type=%d, slot=%u)",
                     (void*)q, (int)type, (unsigned)i);
            return true;
        }
    }

    ESP_LOGE(TAG, "event_bus_subscribe: table full (%d), queue=%p type=%d rejected",
             EVENT_BUS_MAX_SUBSCRIBERS, (void*)q, (int)type);
    return false;
}

/* Forward a copy of evt to every subscriber queue registered for its type.
 * Never blocks: a full subscriber queue drops that copy and counts it. */
void event_bus_dispatch(const event_t *evt)
{
    if (!evt) return;

    for (size_t i = 0; i < EVENT_BUS_MAX_SUBSCRIBERS; i++) {
        if (!s_subs[i].used || s_subs[i].type != evt->type) {
            continue;
        }

        if (xQueueSend(s_subs[i].q, evt, 0) == pdPASS) {
            continue;
        }

        s_subs[i].drop_count++;
        if ((s_subs[i].drop_count % 100U) == 1U) {
            ESP_LOGW(TAG, "event_bus_dispatch: subscriber queue full "
                          "(queue=%p, type=%d, total dropped=%lu)",
                     (void*)s_subs[i].q, (int)evt->type,
                     (unsigned long)s_subs[i].drop_count);
        }
    }
}