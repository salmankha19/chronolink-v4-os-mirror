#pragma once

#include <stddef.h>

#include "esp_err.h"

/* Face selection -- adhan or iqamah -- and the one place it is stored.
 *
 * App band (layer 6), rig only: every function here is compiled only on a
 * board whose header defines PDL_UI_BACKEND_LVGL (ui_face_mode.c has the same
 * empty-translation-unit #else arm as lvgl_port.c), and ui_face_mode.c is the
 * only file in this component that names NVS.
 *
 * The layout `ui_prayer_face.c` builds is chosen at boot from one NVS string
 * (namespace "ui_lvgl", key "face", value "adhan" or "iqamah"):
 * `lvgl_port_start()` reads it once with `ui_face_mode_load()` and passes the
 * answer to `ui_prayer_face_init()`. A change takes effect on the next boot --
 * the widget tree is built once, on lvgl_task, and this release has no
 * hot-swap path (LVGL_MIGRATION_PLAN.md section 5).
 *
 * There is NO transport here. `ui_face_cmd()` is the pure command core a REPL
 * or an HTTP route would call; this component installs neither (no
 * esp_console, no usb_serial_jtag, no route). The transport is recorded as
 * deferred in docs/DEFERRED_WORK.md: the product path is the web UI at Phase 4
 * (the clock has no buttons), the debug path an UART0 REPL behind a compile
 * gate (rig_test only), and the product image ships no serial console at all.
 * `ui_face_cmd()` touches no LVGL object and may be called from any task --
 * unlike everything in ui_prayer_face.h.
 *
 * Bench override: UI_FACE_DEFAULT (defined in ui_face_mode.c) is a
 * compile-time default used ONLY when the NVS key is absent -- flip it to
 * "iqamah" for a photograph, revert before committing. It is not a product
 * setting, needs no build flag, and a stored NVS value always wins over it. */

typedef enum {
    UI_FACE_ADHAN = 0,  /* the cards show adhan times; the status windows run on them */
    UI_FACE_IQAMAH,     /* the cards show jamat (large) over adhan (small) */
} ui_face_mode_t;

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief The stored/command name of a mode.
 *
 * @param mode UI_FACE_ADHAN or UI_FACE_IQAMAH.
 * @return "adhan" or "iqamah"; any out-of-range value answers "adhan" rather
 *         than NULL (the name is only ever logged or printed, never parsed
 *         back).
 */
const char *ui_face_mode_name(ui_face_mode_t mode);

/**
 * @brief The face mode for this boot.
 *
 * The stored NVS string "ui_lvgl"/"face" when it is "adhan" or "iqamah";
 * otherwise UI_FACE_DEFAULT when that is one of the two (the bench override,
 * used only when the key is absent); otherwise "adhan". Never fails: an
 * unreadable or invalid store is a warning and answers adhan, so a bad NVS
 * cannot keep the panel from starting.
 *
 * Called once, from `lvgl_port_start()` before lvgl_task exists. The answer is
 * remembered so `ui_face_cmd("show")` can say whether a stored value still
 * needs a reboot.
 *
 * @return The mode ui_prayer_face_init() should be given.
 */
ui_face_mode_t ui_face_mode_load(void);

/**
 * @brief Pure command core for face selection: "adhan" | "iqamah" | "show".
 *
 *   "adhan" / "iqamah"  validate, write NVS "ui_lvgl"/"face", commit, and
 *                       describe the result in `out` ("... reboot to apply").
 *   "show"              report the value the next boot will use -- from NVS,
 *                       or the default when the key is absent -- and say so
 *                       when it differs from the mode this boot is running.
 *
 * No LVGL, no task, no queue, no transport: it reads/writes NVS and formats
 * one line of text, so it is safe from any task. `out` is always
 * NUL-terminated when `out_len > 0`.
 *
 * @param arg     Command word; NULL is ESP_ERR_INVALID_ARG.
 * @param out     Buffer for the human-readable result (truncated to fit).
 * @param out_len Size of `out`; 0 or a NULL `out` is ESP_ERR_INVALID_ARG.
 * @return ESP_OK for a valid command that completed (including "show" when
 *         the namespace or key is absent, or the stored value is invalid);
 *         ESP_ERR_INVALID_ARG for an unknown command (the usage line is
 *         written to `out`); the NVS error otherwise.
 */
esp_err_t ui_face_cmd(const char *arg, char *out, size_t out_len);

#ifdef __cplusplus
}
#endif
