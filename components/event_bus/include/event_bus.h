#pragma once

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include "boot_events.h"

typedef enum {
    EVENT_NONE = 0,

    /* Application / service events */
    EVENT_TIME_UPDATE        = 1,
    EVENT_SENSOR_UPDATE      = 2,
    EVENT_PRAYER_UPDATE      = 3,
    EVENT_STATE_CHANGE       = 4,
    EVENT_UI_REQUEST         = 5,
    /* Published by svc_time when the local calendar date changes (or the
       effective timezone offset changes, e.g. DST transition). Consumers
       that cache times keyed on date/offset should recompute. */
    EVENT_TIME_DATE_CHANGED  = 6,

    /* Published by svc_touch on every touch edge: DOWN, MOVE (only when the
       coordinate changed) and the UP it synthesises from the controller's
       NONE report -- the FT6336U never reports a lift as UP. Payload:
       touch_event_payload_t, owned by components/svc_touch/include/
       svc_touch.h. The kernel only carries it; 7..31 are otherwise free. */
    EVENT_TOUCH_INPUT        = 7,

    /* Boot lifecycle events -- formerly EVENT_BOOT_* in boot_events.h,
       which collided with EVENT_STATE_CHANGE (4) and EVENT_UI_REQUEST (5).
       Names kept; values moved to the 32..63 range. */
    EVENT_BOOT_START       = 32,
    EVENT_BOOT_READY       = 33,
    EVENT_BOOT_ERROR       = 34,
    EVENT_BOOT_HEALTH      = 35,
    EVENT_BOOT_FAIL        = 36,
    EVENT_BOOT_STAGE       = 37,

    /* Network lifecycle events (svc_network). Range 64..95 reserved for
       network-related events. svc_http / svc_ota should use the 112..127
       band; the 96..111 band is reserved for prayer / audio scheduling. */
    EVENT_NETWORK_STARTING     = 64,
    EVENT_NETWORK_CONNECTED    = 65,  /* associated + got IP */
    EVENT_NETWORK_DISCONNECTED = 66,
    EVENT_NETWORK_ERROR        = 67,
    /* Prayer engine events (svc_prayer_engine_service). 96..111 is the
       prayer / audio scheduling band. */
    EVENT_PRAYER_TIMES_UPDATED = 96,
    /* Published by svc_scheduler when a prayer time is reached exactly once
       per prayer per day (epoch guard, see scheduler_logic.c). Payload:
       prayer_time_event_t in time_events.h. */
    EVENT_PRAYER_TIME_REACHED  = 97,
    /* svc_audio lifecycle. 98..100 sit inside the prayer / audio band
       (96..111); the 112..127 band belongs to svc_http / svc_ota and must
       not be used here. Payloads: audio_play_payload_t (98, 99) and
       audio_error_payload_t (100), defined below this enum. */
    EVENT_AUDIO_STARTED        = 98,
    EVENT_AUDIO_COMPLETED      = 99,
    EVENT_AUDIO_ERROR          = 100,
} event_type_t;

typedef struct {
    event_type_t type;
    uint8_t data[sizeof(boot_event_payload_u)];
} event_t;

_Static_assert(sizeof(((event_t*)0)->data) >= sizeof(boot_event_payload_u),
               "event_t.data too small for boot_event_payload_u");

/* ------------------------------------------------------------------------
 * svc_audio payloads (EVENT_AUDIO_STARTED 98 / EVENT_AUDIO_COMPLETED 99 /
 * EVENT_AUDIO_ERROR 100)
 *
 * Three events, two shapes: 98 and 99 share audio_play_payload_t, 100 uses
 * audio_error_payload_t. Consumers cast evt->data to the struct for the
 * event type they handle. Keep these in sync with components/svc_audio.
 * --------------------------------------------------------------------- */

/* 98 STARTED / 99 COMPLETED -- 16 B (int64_t forces 8-byte alignment). */
typedef struct {
    uint8_t prayer_id;
    uint8_t mode;            /* 1=FULL, 2=SHORT (0=OFF never starts) */
    uint8_t _reserved[6];    /* explicit pad: 2 + 6 = 8, then i64 at offset 8 */
    int64_t scheduled_epoch; /* original scheduler epoch, for correlation
                                with prayer_time_event_t */
} audio_play_payload_t;      /* sizeof == 16 */

/* 100 ERROR -- 8 B. `partial` carries the partial-playback indicator. */
typedef struct {
    uint8_t prayer_id;
    uint8_t stage;   /* 0=OPEN,1=READ,2=DECODE,3=HAL_INIT,4=HAL_WRITE
                        (values in svc_audio.h, SVC_AUDIO_STAGE_*) */
    uint8_t partial; /* 1 iff at least one PCM buffer was written before the
                        failure, else 0 (see svc_audio.c) */
    uint8_t _reserved;
    int32_t err;     /* SVC_AUDIO_ERR_* / HAL status, see svc_audio.h */
} audio_error_payload_t;     /* sizeof == 8 */

_Static_assert(sizeof(audio_play_payload_t) <= sizeof(((event_t*)0)->data),
               "audio_play_payload_t exceeds event_t.data size");
_Static_assert(sizeof(audio_play_payload_t) == 16,
               "audio_play_payload_t must be 16 bytes");
_Static_assert(sizeof(audio_error_payload_t) <= sizeof(((event_t*)0)->data),
               "audio_error_payload_t exceeds event_t.data size");
_Static_assert(sizeof(audio_error_payload_t) == 8,
               "audio_error_payload_t must be 8 bytes");

void event_bus_init(QueueHandle_t queue);
void event_bus_publish(const event_t *evt);

/* Checked variant of event_bus_publish() (CR #1).
 *
 * Returns true when the event was accepted into the kernel event queue
 * (including the "queue full -> evict oldest -> retry once" path), and
 * false when it was NOT enqueued: evt == NULL, no queue registered, or
 * the retry after eviction also failed. Callers that must not lose the
 * event (svc_scheduler's EVENT_PRAYER_TIME_REACHED) use this and retry
 * on false. All other callers keep using the void wrapper below.
 *
 * event_bus_publish() is now exactly (void)event_bus_publish_checked(). */
bool event_bus_publish_checked(const event_t *evt);

bool event_bus_receive(event_t *evt, TickType_t timeout);

/* ------------------------------------------------------------------------
 * Subscriber table capacity and the boot subscription budget
 * ------------------------------------------------------------------------
 *
 * The table is a fixed array in event_bus.c: no allocation, no growth, no
 * eviction, no event_bus_unsubscribe(). Capacity is therefore a compile-time
 * contract, so it lives here next to the list of rules it has to hold.
 *
 * The twelve rules registered during boot, by owner:
 *
 *   svc_time                   EVENT_NETWORK_CONNECTED      (2)
 *                              EVENT_NETWORK_DISCONNECTED
 *   svc_prayer_engine_service  EVENT_TIME_UPDATE             (2)
 *                              EVENT_TIME_DATE_CHANGED
 *   svc_led                    EVENT_PRAYER_TIMES_UPDATED    (2)
 *                              EVENT_TIME_DATE_CHANGED
 *   svc_scheduler              EVENT_TIME_DATE_CHANGED       (2)
 *                              EVENT_PRAYER_TIMES_UPDATED
 *   svc_audio                  EVENT_PRAYER_TIME_REACHED     (1)
 *   ui_producer                EVENT_TOUCH_INPUT             (1)
 *   ui_lvgl                    EVENT_PRAYER_TIMES_UPDATED    (1)
 *                              EVENT_TOUCH_INPUT             (1)
 *
 * The last two are rig-only (`PDL_UI_BACKEND_LVGL`): lvgl_port_start() registers
 * two queues owned by components/ui_lvgl and event_dispatch_task (core 0) only
 * ever ENQUEUES on them -- the prayer-times signal (Phase 2b) and the touch
 * events (the touch menu, 2026-12-26); the LVGL task on core 1 drains both and
 * makes every lv_* call. They are therefore registered on the rig and not on
 * V4 -- the budget below counts them either way, because the budget is the
 * compile-time capacity of the table, not a per-board tally.
 *
 * Each one is registered once -- from a start() guarded by its own started
 * flag (ui_producer_start() by its task handle, lvgl_port_start() by its
 * display handle) -- and nothing in the tree registers at run time. Four slots
 * stay spare. Adding a rule means raising EVENT_BUS_BOOT_SUBSCRIPTIONS in the
 * same change, and the equality assert below then forces the capacity up with
 * it (or the headroom down: 10 + 6 became 11 + 5, then 12 + 4 with the touch
 * menu, capacity unchanged).
 *
 * This budget has been wrong before: with 8 slots against 9 rules,
 * svc_scheduler's second rule was rejected at boot with a "table full" E
 * line in a log nobody read, until the table was raised to 16 on 2026-11-29.
 */
#define EVENT_BUS_MAX_SUBSCRIBERS    16
#define EVENT_BUS_BOOT_SUBSCRIPTIONS 12
#define EVENT_BUS_BOOT_HEADROOM      4

_Static_assert(EVENT_BUS_MAX_SUBSCRIBERS ==
                   EVENT_BUS_BOOT_SUBSCRIPTIONS + EVENT_BUS_BOOT_HEADROOM,
               "EVENT_BUS_MAX_SUBSCRIBERS must stay equal to the boot "
               "subscription budget plus its stated headroom: a service added "
               "a rule (raise the budget) or the capacity was trimmed "
               "(event_bus.h)");

/* Register ONE (queue, type) rule: the kernel dispatcher sends a copy of every
 * event of that type to q through event_bus_dispatch(). Call during init only
 * -- not thread-safe against event_bus_dispatch() -- and keep q alive forever:
 * there is no unsubscribe.
 *
 * Returns true on success, and also when (queue, type) is already registered
 * (idempotent: a repeated call is a no-op, not a second slot).
 *
 * Returns false for exactly two reasons, and neither is reachable at boot:
 *
 *   1. q == NULL. Every call site passes a queue it created a few statements
 *      earlier and bailed out of start() if that create failed, so q is
 *      non-NULL by construction.
 *   2. Table full. See the budget above: all twelve rules are boot-time, the
 *      array never grows, and the _Static_assert keeps capacity ahead of a
 *      stale budget.
 *
 * The type argument is not validated (it is an event_type_t enumerator; every
 * site passes a literal). A rule for a type nobody publishes is not a failure
 * the bus can detect -- it looks like an event that never arrives.
 *
 * Why no caller escalates a false (deliberate, keep it that way): every
 * service keeps working without its rule, with a documented fallback --
 *
 *   time-essential, each self-healing:
 *     svc_time                  backoff retry + manual sync
 *     svc_prayer_engine_service 60 s cache-key poll (prayer_task)
 *     svc_scheduler             1 Hz epoch poll
 *     svc_led                   30 s tick
 *   features, missed by design:
 *     svc_audio                 no adhan; "do NOT fail start()" (section 4.3)
 *     ui_producer               no tap control; the clock face still runs
 *     ui_lvgl                   no prayer-snapshot push (30 s safety poll) and
 *                               no touch menu (the clock face still runs, and
 *                               the web UI is unaffected)
 *
 * So each site logs the failure WITH its consequence (W for the self-healing
 * ones, E where the feature is simply gone) and carries on. Escalating a code
 * bug to a failed start() would trade a degraded clock for a rebooting one,
 * which is why the two failure modes are eliminated at compile time above
 * instead of escalated at run time. If a future change makes a false
 * reachable at boot -- a re-startable service creating its queue per start(),
 * say -- the rule is: log E naming owner and type at the call site, return an
 * error from start() for a time-essential service, and keep today's
 * warn-and-continue for the feature ones. */
bool event_bus_subscribe(QueueHandle_t q, event_type_t type);

/* Companion of event_bus_publish() / event_bus_receive(): the kernel
 * dispatcher calls this once per dequeued event to forward a copy to every
 * subscriber queue registered for evt->type. Never blocks -- a full
 * subscriber queue drops that copy. Safe with a NULL argument (no-op).
 * Do not register the kernel's own queue (the dispatcher's source): the
 * forwarded copy would be dequeued and forwarded again, forever. */
void event_bus_dispatch(const event_t *evt);

static inline void event_init_payload(event_t *evt, event_type_t type,
                                      const void *payload, size_t payload_len)
{
    size_t copy_len;

    if (!evt) {
        return;
    }

    /* CR S5: set the type before the payload guard. An event with no
       payload is still a valid event and needs its type; the old order
       returned first and left whatever the caller's stack held. */
    evt->type = type;

    if (!payload || payload_len == 0) {
        return;
    }

    /* Clear the tail first so bytes beyond payload_len are zeroes, not
       stale stack contents forwarded to subscribers. Never writes past
       sizeof(evt->data). */
    memset(evt->data, 0, sizeof(evt->data));

    copy_len = payload_len > sizeof(evt->data) ? sizeof(evt->data) : payload_len;
    memcpy(evt->data, payload, copy_len);
}