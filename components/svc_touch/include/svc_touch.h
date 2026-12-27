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
 * **Coordinates are display-space.** Every published coordinate has had the
 * panel orientation applied: `touch_rotation` (0..3 quarter turns clockwise)
 * first, then `touch_mirror_x` / `touch_mirror_y`, then a clamp. The three live
 * in `svc_config` (keys `touch_rotation`, `touch_mirror_x`, `touch_mirror_y`,
 * written from POST /api/config) and are re-read once a second, so a change
 * takes effect without a reboot. With the defaults (rotation 0, no mirror) the
 * transform is the identity -- the published coordinate is the one the FT6336U
 * reported.
 *
 * The published frame is 320 x 480 for rotation 0 / 180 and 480 x 320 for
 * rotation 90 / 270, derived from `HIL_TOUCH_MAX_X` / `HIL_TOUCH_MAX_Y` -- this
 * service never includes `HAL_GFX` or `display_manager`, so the HIL stays the
 * only geometry source. A consumer therefore hit-tests the frame the display
 * shows without knowing the panel's own axes. See `docs/hil.md`.
 *
 * The panel's own frame is 320 x 480 portrait (measured, docs/hardware.md 5.1),
 * so on the ES3C40P rig -- whose display is 480 x 320 -- the installed setting
 * is **rotation 1, no mirror**, which publishes (479 - raw_y, raw_x): the
 * native frame turned a quarter turn clockwise.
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
   6 bytes: x (2) + y (2) + event (1) + 1 pad. Fits event_t.data[32].

   x / y are published coordinates: 0..published_width-1 and
   0..published_height-1, where the published frame is the panel frame (320 x
   480 portrait) turned by touch_rotation (so 480 x 320 at 90 / 270 deg) and
   optionally mirrored. That is the frame the display shows, not the panel's
   own axes. */
typedef struct {
    uint16_t x;     /* 0..319 at rot 0/2, 0..479 at rot 1/3 (published frame) */
    uint16_t y;     /* 0..479 at rot 0/2, 0..319 at rot 1/3 (published frame) */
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
