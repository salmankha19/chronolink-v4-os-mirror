#ifndef CHRONOLINK_HAL_TOUCH_FT6336U_H
#define CHRONOLINK_HAL_TOUCH_FT6336U_H

#include <stdint.h>
#include <stdbool.h>
#include "hal.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Capacitive touch: FocalTech FT6336U self-capacitance controller.
 *
 * The controller sits on the shared I2C0 bus at 0x38 (SCL 17 / SDA 18, the
 * same bus as the RTC and the environmental sensors) and adds two GPIOs:
 * PDL_PIN_TOUCH_RST (GPIO3, active-low hardware reset, output) and
 * PDL_PIN_TOUCH_INT (GPIO5, active-low interrupt, input). Both are in
 * pdl_pins.h.
 *
 * This driver polls; it installs no GPIO interrupt. See docs/hal.md
 * "Capacitive touch FT6336U" for why, and for the reset timings. */

/* Touch report delivered by HAL_TOUCH_Read().
 *
 * The FT6336U reports one of four event codes in the high two bits of the
 * TOUCH1_XH register: 0 = press down, 1 = lift up, 2 = contact (still down),
 * 3 = reserved. They are mapped here to DOWN / UP / MOVE / NONE.
 *
 * Note that a release is normally NOT reported as an event: the controller
 * clears TD_STATUS (count 0) on the read after the finger leaves, and this
 * driver reports that as HAL_TOUCH_NONE. A consumer that needs an
 * edge-triggered release must track the DOWN -> NONE transition itself. */
typedef enum {
    HAL_TOUCH_NONE = 0,   /* no point in the report (finger not on the panel) */
    HAL_TOUCH_DOWN = 1,   /* finger newly on the panel */
    HAL_TOUCH_MOVE = 2,   /* finger still down ("contact") */
    HAL_TOUCH_UP   = 3,   /* finger lifted -- rare, see the note above */
} hal_touch_event_t;

/* Clamp bounds applied to the decoded point: the PANEL's own frame, 320 x 480
   portrait. **Measured on the ES3C40P rig, 2026-12-26** (docs/hardware.md 5.1):
   four taps on the menu's right-hand [+] buttons (row 0 Backlight, row 1 Adhan
   volume -- hit rect x 308..356) were reported as raw (53,135) (56,150)
   (99,144) (98,140). Read through a quarter turn (W-1-raw_y, raw_x) they land
   on (344,53) (329,56) (335,99) (339,98): row 0, row 1, inside the [+] rect.
   The bonded FT6336U answers in the panel's native portrait frame, not in the
   480x320 landscape frame the ST7796S is driven in (MADCTL MV, docs/hardware.md
   section 4).

   This pair is a hardware fact and is not an install setting. Which way those
   coordinates are turned for the display is `svc_config.touch_rotation`
   (svc_touch): on the rig the pair with rot 1, no mirror publishes
   (479 - raw_y, raw_x), 480x320 -- the point under the finger.

   Must stay equal to HIL_TOUCH_MAX_X/Y (touch_api.h), which is what svc_touch
   derives its PANEL_W/H from. */
#ifndef HAL_TOUCH_MAX_X
#define HAL_TOUCH_MAX_X 319u
#endif
#ifndef HAL_TOUCH_MAX_Y
#define HAL_TOUCH_MAX_Y 479u
#endif

/* 7-bit I2C address of the FT6336U (fixed by the part; A6..A0 strap = 0111000). */
#ifndef HAL_TOUCH_I2C_ADDR
#define HAL_TOUCH_I2C_ADDR 0x38
#endif

/* Register map used by this driver (FT6x36 datasheet, section "I2C interface").
   0x02 is the first register of the contiguous touch report block, so the whole
   report is one 5-byte burst read. */
#define HAL_TOUCH_REG_TD_STATUS   0x02  /* [3:0] number of touch points */
#define HAL_TOUCH_REG_TOUCH1_XH   0x03  /* [7:6] event, [3:0] X[11:8] */
#define HAL_TOUCH_REG_TOUCH1_XL   0x04  /* X[7:0] */
#define HAL_TOUCH_REG_TOUCH1_YH   0x05  /* [7:4] touch ID, [3:0] Y[11:8] */
#define HAL_TOUCH_REG_TOUCH1_YL   0x06  /* Y[7:0] */
#define HAL_TOUCH_REG_CHIP_ID     0xA3  /* chip ID (0x64 on FT6336U) */
#define HAL_TOUCH_REG_VENDOR_ID   0xA8  /* vendor ID (0x11 = FocalTech) */

/* Reset the controller and probe it.
 *
 * Sequence: RST configured as an output and driven high, INT configured as an
 * input with no pull, RST low for 10 ms, RST high, 300 ms settle, INT switched
 * to input with the internal pull-up, then HAL_I2C_Init() and up to three
 * presence probes 50 ms apart.
 *
 * Presence is an I2C ACK, not a register value: the IDs are logged but never
 * compared, so a module with a different ID revision still works. Returns
 * HAL_ERR_DEV only when every probe was NACKed; a bus-mutex timeout is
 * propagated as HAL_ERR_BUS (and HAL_ERR_INIT if the bus is misconfigured), so
 * a caller can tell "no controller" from "bus too contended". Idempotent, and a
 * failed call leaves RST high so it can simply be retried.
 *
 * Blocks for ~310 ms (10 ms reset + 300 ms settle) plus up to ~100 ms of probe
 * retries. Task context only; not called by HAL_Init(), and not re-entrant --
 * the owning service calls it once when it starts. */
hal_status_t HAL_TOUCH_Init(void);

/* Hold the controller in reset (RST low) and stop polling. Returns HAL_ERR_INIT
 * if the driver was not initialised. */
hal_status_t HAL_TOUCH_Deinit(void);

/* One 5-byte burst read of TD_STATUS..TOUCH1_YL on the shared bus.
 *
 * *ev is HAL_TOUCH_NONE when the report carries no point, and *x / *y are only
 * written when it does -- so a caller can keep the last seen coordinate across
 * a NONE report. With more than one point in the report only point 1 is
 * decoded (single-touch use).
 *
 * Returns HAL_ERR_BUS when the bus mutex timed out. That is contention on the
 * 400 kHz bus, not a missing controller: surface it to the caller (e.g. log or
 * skip this frame) rather than spinning on it. */
hal_status_t HAL_TOUCH_Read(uint16_t *x, uint16_t *y, hal_touch_event_t *ev);

/* True while the controller asserts INT (the line is active low). A cheap
 * level read, no I2C traffic -- use it to decide whether HAL_TOUCH_Read() is
 * worth the bus time. */
bool HAL_TOUCH_IsInterruptAsserted(void);

#ifdef __cplusplus
}
#endif

#endif /* CHRONOLINK_HAL_TOUCH_FT6336U_H */
