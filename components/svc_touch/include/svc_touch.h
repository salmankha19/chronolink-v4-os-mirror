/*
 * svc_touch.h
 *
 * ChronoLink V4 OS -- capacitive touch input (service, layer 5).
 *
 * One task polls the FT6336U through the HIL (`touch_api.h`) at 50 Hz and
 * publishes one `EVENT_TOUCH_INPUT` (id 7, `components/event_bus`) per touch
 * edge, with a `touch_event_payload_t` as the payload:
 *
 *   HIL_TOUCH_EVENT_DOWN  finger newly on the panel
 *   HIL_TOUCH_EVENT_MOVE  finger still down AND the coordinate changed
 *   HIL_TOUCH_EVENT_UP    finger lifted -- synthesised here, see below
 *
 * **Why UP is synthetic.** The FT6336U clears its touch count on the read
 * after the finger leaves, so a release normally arrives as
 * `HIL_TOUCH_EVENT_NONE` (0), not as `HIL_TOUCH_EVENT_UP`. This service keeps
 * the previous sample and manufactures the UP on the DOWN/MOVE -> NONE
 * transition; without that a consumer would never see a release, and every
 * tap would look like a press that never ends. A consumer can therefore treat
 * DOWN and UP as a matched pair and never has to know about the controller.
 *
 * **Coordinates are raw panel coordinates** in the frame the controller
 * reports: 0..`HIL_TOUCH_MAX_X` and 0..`HIL_TOUCH_MAX_Y` (479 / 319 on this
 * build). Rotation / mirroring onto the display frame is deliberately NOT
 * applied here yet -- it belongs to this service (the owner of the touch
 * input, see `docs/hil.md`) and lands with the first consumer that hit-tests
 * against the panel. See `docs/STATUS.md`, section `svc_touch`.
 */
#pragma once

#include <stdint.h>
#include "esp_err.h"

/* HIL_TOUCH_EVENT_* and the HIL_TOUCH_MAX_* bounds are re-exported on
   purpose: a consumer switches on payload.event, and two copy-pasted copies
   of "0 = none, 1 = down, 2 = move, 3 = up" would drift apart silently. The
   service already depends on the HIL, so this costs nothing new. */
#include "touch_api.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Payload of EVENT_TOUCH_INPUT (7). Consumers cast evt->data to this type.
   6 bytes: x (2) + y (2) + event (1) + 1 pad. Fits event_t.data[32]. */
typedef struct {
    uint16_t x;     /* 0..HIL_TOUCH_MAX_X */
    uint16_t y;     /* 0..HIL_TOUCH_MAX_Y */
    uint8_t  event; /* HIL_TOUCH_EVENT_DOWN / _MOVE / _UP -- never _NONE */
} touch_event_payload_t;

/*
 * Reset and probe the controller through `hil_touch_init()`.
 *
 * Blocks ~310 ms (10 ms reset low + 300 ms settle) plus up to ~100 ms of
 * probe retries, so call it from a task, not from the boot path -- exactly
 * like the other services' init. Idempotent.
 *
 * Returns ESP_OK on success, ESP_ERR_NOT_FOUND when the controller did not
 * ACK (no touch panel fitted, wiring fault, dead part), or the HIL's failure
 * has no finer code to report. Non-fatal for the system: the clock runs
 * without touch input.
 */
esp_err_t svc_touch_init(void);

/*
 * Create the 50 Hz poll task (`touch`, 4 KB stack, `tskIDLE_PRIORITY + 2`,
 * core 0). Non-blocking and idempotent; calls `svc_touch_init()` first if it
 * has not succeeded yet.
 *
 * Returns ESP_ERR_NOT_FOUND when the controller is absent (the service does
 * not start a task that could only ever log read failures), or
 * ESP_ERR_NO_MEM when the task cannot be created.
 */
esp_err_t svc_touch_start(void);

#ifdef __cplusplus
}
#endif
