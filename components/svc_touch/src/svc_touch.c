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
 *
 * Coordinates are published in the frame the *display* shows, not the frame the
 * panel reports (svc_config's touch_rotation / touch_mirror_x / touch_mirror_y
 * are applied to every edge, rotation first, then the mirrors). With the
 * defaults (rotation 0, no mirror) that transform is the identity, so a fresh
 * board behaves exactly as it did before the transform existed. The output
 * dimensions are derived from the HIL's panel bounds -- this file still includes
 * no HAL header and no display_manager header, so the HIL stays the only source
 * of geometry here (docs/hil.md).
 */
#include "svc_touch.h"

#include "svc_config.h"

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
/* Re-read the orientation from svc_config once a second rather than every poll:
   a web write then takes effect within ~1 s without a reboot, and the config
   mutex is taken 1x/s instead of 50x/s. */
#define TOUCH_ORIENT_REFRESH_FRAMES  (1000 / TOUCH_POLL_MS)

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

/* --------------------------------------------------------------------------
 * Orientation: raw panel frame -> published display frame
 *
 * Geometry comes from the HIL only. HIL_TOUCH_MAX_X/Y are the panel's own
 * bounds (319 / 479 -- the FT6336U reports the native 320x480 portrait axes,
 * measured on the ES3C40P rig 2026-12-26, docs/hardware.md 5.1), so the panel
 * frame is 320 x 480 and a quarter turn publishes 480 x 320 -- derived here,
 * never read from HAL_GFX or the display manager (this file must stay free of
 * HAL headers).
 *
 * Transform order, fixed and documented in docs/hil.md:
 *   1. rotation, clockwise, in the panel frame
 *   2. mirror X / mirror Y, in the ROTATED frame (the frame the user sees, so it
 *      is the frame an installer wants to flip)
 *   3. clamp to the published frame (unreachable while the HAL clamps to the
 *      panel bounds, kept because a consumer must never be handed an
 *      out-of-frame coordinate)
 *
 * The rig's installed setting is rot 1, no mirror: (479 - raw_y, raw_x), the
 * 480x320 the ST7796S is driven in. rot 0 is the identity, which is what a
 * board whose display is driven in the panel's own portrait axes wants.
 * -------------------------------------------------------------------------- */
#define PANEL_W  (HIL_TOUCH_MAX_X + 1u)   /* 320 on this build */
#define PANEL_H  (HIL_TOUCH_MAX_Y + 1u)   /* 480 on this build */

typedef struct {
    uint8_t rot;         /* 0..3 quarter turns clockwise */
    bool    mirror_x;    /* mirror the rotated frame along X */
    bool    mirror_y;    /* mirror the rotated frame along Y */
} touch_orient_t;

/* Identity until the first refresh, so a config that is not up yet publishes
   exactly what the panel reports instead of a guessed quarter turn. Written
   only by touch_orient_refresh(), which runs in the poll task. */
static touch_orient_t s_orient = { 0, false, false };

/* Published frame size for the current rotation. 90 / 270 swap the axes. */
static void orient_out_dims(uint16_t *w, uint16_t *h)
{
    if ((s_orient.rot & 1u) != 0u) {
        *w = (uint16_t)PANEL_H;
        *h = (uint16_t)PANEL_W;
    } else {
        *w = (uint16_t)PANEL_W;
        *h = (uint16_t)PANEL_H;
    }
}

/* Re-read the orientation from svc_config and log the frame it publishes when it
   changes. A missing config service is not an error worth 50 Hz of logging:
   svc_config_start() runs earlier in the boot order (main.c step 3, well before
   svc_touch_init()), so the only way to get here without one is a caller that
   started the service by hand. */
static void touch_orient_refresh(void)
{
    svc_config_t cfg;
    if (svc_config_get(&cfg) != ESP_OK) {
        return;
    }

    touch_orient_t next;
    next.rot      = cfg.touch_rotation;      /* 0..3 enforced by the setter and load */
    next.mirror_x = cfg.touch_mirror_x;
    next.mirror_y = cfg.touch_mirror_y;
    if (next.rot > 3u) {
        next.rot = 0;                        /* defence in depth, never the wire path */
    }

    if (next.rot == s_orient.rot
        && next.mirror_x == s_orient.mirror_x
        && next.mirror_y == s_orient.mirror_y) {
        return;
    }

    s_orient = next;

    uint16_t w = 0;
    uint16_t h = 0;
    orient_out_dims(&w, &h);
    ESP_LOGI(TAG, "orientation rot=%u mirror_x=%d mirror_y=%d -> publishes %ux%u",
             (unsigned)s_orient.rot, (int)s_orient.mirror_x, (int)s_orient.mirror_y,
             (unsigned)w, (unsigned)h);
}

/* Raw panel coordinate -> published coordinate. Integer only. */
static void touch_transform(uint16_t raw_x, uint16_t raw_y,
                           uint16_t *out_x, uint16_t *out_y)
{
    uint16_t x = raw_x;
    uint16_t y = raw_y;

    /* 1. Rotation, clockwise. A point (x, y) of a W x H frame becomes
          (H-1-y, x), (W-1-x, H-1-y), (y, W-1-x) for 90 / 180 / 270 deg. */
    switch (s_orient.rot) {
    case 1u:
        x = (uint16_t)(PANEL_H - 1u - raw_y);
        y = raw_x;
        break;
    case 2u:
        x = (uint16_t)(PANEL_W - 1u - raw_x);
        y = (uint16_t)(PANEL_H - 1u - raw_y);
        break;
    case 3u:
        x = raw_y;
        y = (uint16_t)(PANEL_W - 1u - raw_x);
        break;
    default:                              /* 0: as reported */
        break;
    }

    /* 2. Mirrors, in the rotated frame. */
    uint16_t out_w = 0;
    uint16_t out_h = 0;
    orient_out_dims(&out_w, &out_h);
    if (s_orient.mirror_x) {
        x = (uint16_t)(out_w - 1u - x);
    }
    if (s_orient.mirror_y) {
        y = (uint16_t)(out_h - 1u - y);
    }

    /* 3. Clamp. */
    if (x >= out_w) {
        x = (uint16_t)(out_w - 1u);
    }
    if (y >= out_h) {
        y = (uint16_t)(out_h - 1u);
    }

    *out_x = x;
    *out_y = y;
}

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
 *            none of those repeats is a new press. The DOWN is also the one
 *            place the raw and the published coordinate are logged together,
 *            because that pair is all an installer needs to pick the right
 *            rotation / mirror, and all it takes to confirm the panel's own
 *            frame under a finger -- docs/hil.md.
 *
 *            The pair is logged at INFO, not DEBUG: it is ONE line per press
 *            (never per sample), and the persisted sdkconfig.single_mcu has
 *            CONFIG_LOG_MAXIMUM_LEVEL=3 (INFO), so an ESP_LOGD here is compiled
 *            out of the shipped image -- an on-glass session would need a
 *            sdkconfig edit and a full rebuild just to read four numbers.
 *            MOVE and the synthetic UP stay silent.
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
 *
 * s_last_x / s_last_y hold PUBLISHED coordinates, so the synthetic UP carries
 * exactly the point the consumer last saw -- never a raw one. Every comparison
 * below is between published coordinates for the same reason: a MOVE test
 * against a raw value would re-publish the same display point every poll while a
 * rotation folds two raw axes onto one.
 */
static void handle_sample(uint16_t raw_x, uint16_t raw_y, uint8_t event)
{
    uint16_t x = 0;
    uint16_t y = 0;
    touch_transform(raw_x, raw_y, &x, &y);

    switch (event) {
    case HIL_TOUCH_EVENT_DOWN:
        if (s_last_state == HIL_TOUCH_EVENT_NONE) {
            ESP_LOGI(TAG, "DOWN raw (%u,%u) -> display (%u,%u)",
                     (unsigned)raw_x, (unsigned)raw_y,
                     (unsigned)x, (unsigned)y);
            publish_edge(x, y, HIL_TOUCH_EVENT_DOWN);
        }
        s_last_x     = x;
        s_last_y     = y;
        s_last_state = HIL_TOUCH_EVENT_DOWN;
        return;

    case HIL_TOUCH_EVENT_MOVE:
        if (s_last_state == HIL_TOUCH_EVENT_NONE) {
            ESP_LOGI(TAG, "DOWN (from MOVE) raw (%u,%u) -> display (%u,%u)",
                     (unsigned)raw_x, (unsigned)raw_y,
                     (unsigned)x, (unsigned)y);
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
    uint32_t   frame     = 0;

    while (s_running) {
        uint16_t x   = 0;
        uint16_t y   = 0;
        uint8_t  evt = HIL_TOUCH_EVENT_NONE;

        /* Orientation once a second, before the read, so a rotation written from
           the web applies to the very sample that follows it. */
        if ((frame % (uint32_t)TOUCH_ORIENT_REFRESH_FRAMES) == 0u) {
            touch_orient_refresh();
        }
        frame++;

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
        /* Expected on a board without the panel fitted: an absence, not a
           fault. W to match HAL_RTC and HAL_SENSORS (and the HAL_TOUCH probe
           verdict above); the return code still tells the caller exactly what
           happened, and main.c already logs it at W. */
        ESP_LOGW(TAG, "FT6336U did not respond -- continuing without touch input");
        return ESP_ERR_NOT_FOUND;
    }

    s_last_state = HIL_TOUCH_EVENT_NONE;
    s_last_x     = 0;
    s_last_y     = 0;
    s_fail_count = 0;

    /* Pick up the stored orientation before the first sample, so the task never
       publishes one edge in the panel frame and the next one in the display
       frame. svc_config_start() runs first in the boot order (main.c step 3), so
       this normally succeeds; a failure leaves the identity mapping in place. */
    touch_orient_refresh();

    uint16_t out_w = 0;
    uint16_t out_h = 0;
    orient_out_dims(&out_w, &out_h);

    s_inited     = true;

    ESP_LOGI(TAG, "initialised (panel frame %ux%u -> publishes %ux%u, rot=%u "
                  "mirror_x=%d mirror_y=%d)",
             (unsigned)(HIL_TOUCH_MAX_X + 1u),
             (unsigned)(HIL_TOUCH_MAX_Y + 1u),
             (unsigned)out_w, (unsigned)out_h,
             (unsigned)s_orient.rot, (int)s_orient.mirror_x, (int)s_orient.mirror_y);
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

