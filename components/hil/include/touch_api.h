#ifndef HIL_TOUCH_API_H
#define HIL_TOUCH_API_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Capacitive touch: FT6336U on the shared I2C0 bus at 0x38, reset on GPIO3
   and interrupt on GPIO5 (PDL_PIN_TOUCH_RST / PDL_PIN_TOUCH_INT). Everything
   here forwards to chronolink_hal's hal_touch_ft6336u.h; this layer only
   flattens the HAL event enum into plain numbers and keeps the "is a finger
   down?" flag.

   No ESP-IDF or driver header is included on purpose, so a service can use
   this file without seeing the bus.

   Out of scope here, deliberately: mapping raw panel coordinates onto the
   display (rotation, mirror, scaling) and publishing touch events on the
   kernel event bus. Both belong to the service that owns the touch input --
   `svc_touch` publishes `EVENT_TOUCH_INPUT` and applies the configurable
   rotation / mirror from `svc_config` before it does, so nothing above this
   layer ever sees a raw panel coordinate. */

/* Values written to *event by hil_touch_read(). Plain numbers rather than an
   enum so the HIL owns no HAL type; they match HAL_TOUCH_* by construction via
   the explicit mapping in touch_api.c, not by cast. */
#define HIL_TOUCH_EVENT_NONE  ((uint8_t)0)
#define HIL_TOUCH_EVENT_DOWN  ((uint8_t)1)  /* finger newly on the panel */
#define HIL_TOUCH_EVENT_MOVE  ((uint8_t)2)  /* finger still down */
#define HIL_TOUCH_EVENT_UP    ((uint8_t)3)  /* finger lifted (rare, see below) */

/* Coordinate bounds the HAL clamps to. Must stay equal to HAL_TOUCH_MAX_X/Y in
   hal_touch_ft6336u.h: a consumer hit-tests against these, so a silent drift
   between the two would put the touch targets off by one panel edge.

   320 x 480 is the PANEL's own frame -- the bonded FT6336U reports in the
   native portrait axes, measured on the ES3C40P rig 2026-12-26
   (docs/hardware.md 5.1), not in the 480x320 the ST7796S is driven in. It is
   therefore an input frame, not the published one: `svc_touch` turns it by
   `svc_config.touch_rotation` (rot 1, no mirror on the rig -> 480x320) before
   publishing. */
#define HIL_TOUCH_MAX_X       319u
#define HIL_TOUCH_MAX_Y       479u

/* Resets and probes the controller (RST low 10 ms, high, 300 ms settle, then up
   to three I2C probes). Blocks for ~310 ms, so call it from a task at service
   start, not from the boot path. Returns false if the controller did not ACK
   (or if the I2C bus is unavailable) -- there is no mock fallback. */
bool hil_touch_init(void);

/* Holds the controller in reset. Returns false if it was not initialised. */
bool hil_touch_deinit(void);

/* Reads one touch sample.
   Returns false on an I2C failure (busy bus, missing controller) and then
   writes 0 to *x, *y and *event. On success *event is one of HIL_TOUCH_EVENT_*
   and, when it is HIL_TOUCH_EVENT_NONE, *x and *y are 0 -- keep the last
   position yourself if you need it.

   A release is normally reported as HIL_TOUCH_EVENT_NONE rather than _UP: the
   FT6336U clears its touch count on the read after the finger leaves. Track the
   DOWN -> NONE transition for a release edge. */
bool hil_touch_read(uint16_t *x, uint16_t *y, uint8_t *event);

/* True when the last successful hil_touch_read() reported DOWN or MOVE.
   This is a cached flag, not an I2C read: it only changes when
   hil_touch_read() runs. */
bool hil_touch_pressed(void);

#ifdef __cplusplus
}
#endif

#endif /* HIL_TOUCH_API_H */
