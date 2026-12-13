#ifndef HIL_LED_API_H
#define HIL_LED_API_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Night lamp: one WS2812B strip on PDL_PIN_WS2812B_DIN (GPIO1 via R26 100 R),
   driven through chronolink_hal's hal_ws2812b.h (RMT TX). The whole strip is
   set to one colour -- there is no per-LED API yet because nothing above
   this layer addresses individual pixels.

   LED count. The colour block is broadcast to all of them. Default 1: the V4
   PCB fits exactly one WS2812B (LED1) and its DOUT is NC, so no chain is
   possible and a longer count would only clock phantom pixels into an
   unconnected pad. The guard stays so an installation with a longer strip -- a
   strip clipped onto the ES3C40P rig, or a future board that routes DOUT -- can
   override the default with a build flag (e.g.
   -DHIL_NIGHTLAMP_LED_COUNT=30). Deliberately NOT a Kconfig entry: Kconfig in
   this project is for pins and driver selection, and the strip length is an
   installation property, not a board one. */
#ifndef HIL_NIGHTLAMP_LED_COUNT
#define HIL_NIGHTLAMP_LED_COUNT 1
#endif

/* Brings the RMT TX channel up on first use. Like audio, the lamp does not
   hold its peripheral from boot: nothing is drawn before a caller asks for
   a colour, and the strip is dark until then (a WS2812B only latches a
   level after a valid reset pulse). Call before the setters below. */
bool hil_nightlamp_init(void);

/* Releases the RMT channel. The strip keeps the last colour it latched --
   use hil_nightlamp_off() before this if the lamp must go dark. */
bool hil_nightlamp_deinit(void);

/* Set every LED to one 24-bit RGB colour (0xRRGGBB components). Converts to
   the WS2812B wire order (G,R,B) and blocks until the frame is clocked out. */
bool hil_nightlamp_set_color(uint8_t r, uint8_t g, uint8_t b);

/* All LEDs to 0x000000 and latched. */
bool hil_nightlamp_off(void);

#ifdef __cplusplus
}
#endif

#endif /* HIL_LED_API_H */
