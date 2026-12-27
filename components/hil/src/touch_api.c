/*
 * touch_api.c
 *
 * Thin adapter over chronolink_hal's HAL_TOUCH_* (hal_touch_ft6336u.h). The HAL
 * owns the reset sequence, the shared I2C bus and the coordinate clamp; this
 * layer adds the enum flattening and the cached "finger down" flag, and nothing
 * else. No ESP-IDF or driver header: a service that includes touch_api.h must
 * not learn anything about the bus.
 */
#include "touch_api.h"
#include "hal_touch_ft6336u.h"

/* The panel's own frame is one fact written twice -- HIL_TOUCH_MAX_X/Y for the
   consumers that hit-test against it, HAL_TOUCH_MAX_X/Y for the clamp that
   produces it. Both headers say "must stay equal"; this makes the build say it
   too, instead of leaving the drift to a one-pixel edge mismatch on glass. */
_Static_assert(HIL_TOUCH_MAX_X == HAL_TOUCH_MAX_X,
               "HIL_TOUCH_MAX_X must equal HAL_TOUCH_MAX_X (hal_touch_ft6336u.h)");
_Static_assert(HIL_TOUCH_MAX_Y == HAL_TOUCH_MAX_Y,
               "HIL_TOUCH_MAX_Y must equal HAL_TOUCH_MAX_Y (hal_touch_ft6336u.h)");

/* Last event a read reported, for hil_touch_pressed(). Written only by
   hil_touch_read() / init / deinit, so it never claims a press the caller has
   not seen. */
static uint8_t s_last_event = HIL_TOUCH_EVENT_NONE;

bool hil_touch_init(void)
{
    const bool ok = (HAL_TOUCH_Init() == HAL_OK);
    s_last_event = HIL_TOUCH_EVENT_NONE;
    return ok;
}

bool hil_touch_deinit(void)
{
    const bool ok = (HAL_TOUCH_Deinit() == HAL_OK);
    s_last_event = HIL_TOUCH_EVENT_NONE;
    return ok;
}

bool hil_touch_read(uint16_t *x, uint16_t *y, uint8_t *event)
{
    if (!x || !y || !event) {
        return false;
    }

    uint16_t hx = 0;
    uint16_t hy = 0;
    hal_touch_event_t hev = HAL_TOUCH_NONE;

    if (HAL_TOUCH_Read(&hx, &hy, &hev) != HAL_OK) {
        /* "No reading" is not "no touch": report the failure and leave the
           caller with no event, instead of a zeroed sample that looks like a
           finger lifted off the panel.
           s_last_event is deliberately left alone: hil_touch_pressed() promises
           the last *successful* read, and a bus hiccup must not manufacture a
           release edge. The caller sees the failure in the false return. */
        *x = 0;
        *y = 0;
        *event = HIL_TOUCH_EVENT_NONE;
        return false;
    }

    uint8_t mapped;
    switch (hev) {
    case HAL_TOUCH_DOWN: mapped = HIL_TOUCH_EVENT_DOWN; break;
    case HAL_TOUCH_MOVE: mapped = HIL_TOUCH_EVENT_MOVE; break;
    case HAL_TOUCH_UP:   mapped = HIL_TOUCH_EVENT_UP;   break;
    case HAL_TOUCH_NONE:
    default:             mapped = HIL_TOUCH_EVENT_NONE; break;
    }

    /* The HAL leaves x/y alone on a NONE report (so a consumer can keep the last
       position). The HIL contract is stricter -- zero on NONE -- so that a
       caller which ignores `event` cannot read a stale coordinate as a live
       one. */
    *x = (mapped == HIL_TOUCH_EVENT_NONE) ? 0u : hx;
    *y = (mapped == HIL_TOUCH_EVENT_NONE) ? 0u : hy;
    *event = mapped;
    s_last_event = mapped;
    return true;
}

bool hil_touch_pressed(void)
{
    return s_last_event == HIL_TOUCH_EVENT_DOWN || s_last_event == HIL_TOUCH_EVENT_MOVE;
}
