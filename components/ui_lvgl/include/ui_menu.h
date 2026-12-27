#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "svc_touch.h"   /* touch_event_payload_t: the payload of EVENT_TOUCH_INPUT */

/* Touch menu overlay + Device Info screen (ChronoLink V4 OS, rig only,
 * `PDL_UI_BACKEND_LVGL`).
 *
 * App band (layer 6). A semi-transparent settings sheet drawn on LVGL's TOP
 * LAYER (lv_layer_top()) over the Solar Prayer Panel, so the face's screen, its
 * widget tree and its layout constants (ui_prayer_face.c) are untouched: the
 * overlay is a sibling of the screen, not a child of it, and the face keeps
 * updating behind it. The sheet's background is LVGL opacity 240/255 -- 94 % --
 * so the face is only a faint background behind the rows; that number is pinned
 * in ui_menu.c (UI_MENU_ROOT_OPA) and printed in the `menu opened` log line.
 * Nothing here builds the face, and the face never learns this file exists.
 *
 * WHY THE TOP LAYER AND NOT A SCREEN. lv_scr_load() would replace the display's
 * active screen, and the face's screen is the one the setup screen's teardown
 * loads back (lvgl_port.c lvgl_setup_teardown()) -- loading a third screen here
 * would break that hand-back. lv_layer_top() sits above every screen, which is
 * also the one property this file has to compensate for: the provisioning AP's
 * setup screen is a screen, so the overlay would be drawn ON it. lvgl_port.c
 * therefore closes the menu the tick the setup screen takes the panel
 * (ui_menu_close()) and feeds no touch to it while the setup screen owns the
 * glass.
 *
 * TOUCH MODEL: raw events, no LVGL input device (the same shape ui_producer.c
 * uses for its control page). svc_touch owns the FT6336U poll and publishes
 * EVENT_TOUCH_INPUT with coordinates ALREADY in display space (touch_rotation /
 * touch_mirror_x / _y applied), so this file has no geometry code and cannot
 * disagree with what the panel shows. lvgl_port.c subscribes on lvgl_task and
 * hands every event to ui_menu_on_touch(); ui_menu_poll() is called once per
 * iteration for the two things that need a clock rather than an event.
 *
 * A gesture is decided while the menu is CLOSED, and an action runs on DOWN
 * while it is OPEN:
 *
 *   long-press    finger down >= 500 ms anywhere on the clock face opens the
 *                 menu (fired by ui_menu_poll() as soon as the 500 ms pass, so
 *                 the menu appears while the finger is still down)
 *   corner tap    DOWN and UP both inside the top-right 50 x 50 px corner and
 *                 the press under 500 ms opens the menu
 *   cancel        a MOVE more than 24 px from the DOWN point abandons the press
 *   action        HIL_TOUCH_EVENT_DOWN on an open page hit-tests the page's
 *                 button rects and runs exactly one action. The hit test is
 *                 STRICT: a point counts only if it is inside one button's rect
 *                 (half-open on every edge), the control belongs to the page
 *                 that is up, and the point is inside the display frame the
 *                 sheet was drawn in. A point on no button -- bare sheet, the
 *                 air between rows, off-frame -- is the BACKGROUND: it runs
 *                 nothing (it does not close the menu either). Every DOWN logs
 *                 `touch DOWN (x,y) -> <name> (btn N, <page> page)` with
 *                 `background` for a miss, so a bench can tell a tap that missed
 *                 from a coordinate that arrived in another frame.
 *
 * Actions run on DOWN, never on UP, which is what makes a long-press that
 * opened the menu unable to click the button under the finger when it lifts:
 * the DOWN that started the press was consumed before the overlay existed, and
 * the page marks its own DOWNs as spent so a press that closed the menu cannot
 * re-open it (holding the Close button down) once it lifts mid-press.
 *
 * AUTO-DISMISS. Every touch event restarts a 10 s timer while the menu is open;
 * when it expires ui_menu_poll() closes the overlay. A finger held down without
 * moving still counts as no touch after the initial DOWN, so the sheet cannot be
 * parked open by resting a hand on the panel.
 *
 * THE MENU PAGE (the overlay's default page):
 *
 *   Backlight     - / +   svc_backlight_get_percent() /
 *                         svc_backlight_set_percent(), 10 % per tap. In AUTO
 *                         mode the setter persists the number and does not
 *                         move the pad (svc_backlight.h), so the status line
 *                         says so instead of pretending the screen dimmed.
 *   Adhan volume  - / +   svc_config_get() -> adhan_volume, then
 *                         svc_config_set_adhan_volume(), 10 % per tap.
 *   Adhan mode            cycles OFF -> FULL -> SHORT -> OFF through
 *                         svc_config_set_adhan_mode() and shows the state on
 *                         the button (a 3-state cycle, not a 2-state switch:
 *                         SVC_CONFIG_ADHAN_MODE_COUNT is 3 and hiding SHORT
 *                         would make it unreachable from the panel).
 *   Night lamp            cycles OFF -> MANUAL -> AUTO -> OFF through
 *                         svc_led_set_mode() and shows the state on the button
 *                         (`led_mode`, the WS2812B strip -- NOT svc_config's
 *                         night_lamp_enable, the LCD night mode). MANUAL is the
 *                         "on" state and it is the manual window
 *                         (led_manual_on_min..led_manual_off_min, default
 *                         20:00-07:00) that lights the strip; the schema has no
 *                         forced-on override, so the status line prints the
 *                         window with the state. svc_led_set_mode() persists
 *                         through svc_config and wakes svc_led's task, so the
 *                         lamp follows in well under a second (not on the 30 s
 *                         tick), and a tap, a web write and the legacy control
 *                         page all land on the same one key.
 *   Test adhan            svc_audio_play_asset("/storage/adhan.mp3"): a FULL
 *                         manual playback. adhan_mode OFF does not silence it --
 *                         OFF is a scheduling policy, not a mute (svc_audio.h).
 *   Device info           swaps the page (see below).
 *   Close                 deletes the overlay.
 *
 * THE DEVICE INFO PAGE (a page inside the same overlay, not a second screen):
 *
 *   IP          svc_network_get_ip_str(), or "IP: not connected" when the
 *               service answers NULL (it never fakes an address)
 *   Firmware    esp_app_get_description()->version + the descriptor's own date
 *               and time -- the same strings the OTA image and
 *               esp_ota_get_partition_description() report, so what the screen
 *               says is what an update would replace
 *   API token   svc_http_get_api_token() (the read-only accessor) as text AND
 *               as a QR encoding "CHRONOLINK_TOKEN:<token>" so an external app
 *               can read the credential by camera instead of retyping it.
 *               ESP_ERR_INVALID_STATE (server not up) draws "unavailable
 *               (<code>)" and NO QR -- never a placeholder QR that would scan
 *               as a wrong token.
 *
 * The token is the one every state-changing HTTP request carries
 * (X-Chronolink-Auth: Bearer <token>). Showing it on the glass is the same
 * physical-possession argument the provisioning AP and the bench console
 * already rest on: whoever can touch this panel can already read the setup QR,
 * and the page exists only on the rig (this component is an empty translation
 * unit on V4). The token lives only in label text and the QR canvas, both
 * children of the overlay, and both freed with it.
 *
 * LVGL HEAP. The overlay, its page and the QR canvas exist only while the menu
 * is open; every close is a lv_obj_del() of the overlay root, which takes the
 * body, the page, the labels and the QR canvas with it (lv_qrcode.c's
 * destructor frees the canvas buffer). Open and close each log one
 * `lvgl heap: free ...` line, the same shape ui_prayer_face.c's face_log_heap()
 * prints, so the bench can compare the free figure before the first open, while
 * open and after the close. Peak cost is the main page (~17 objects) or the info
 * page (one 174 px INDEXED_1BIT canvas, ((174+7)>>3) * 174 + 8 = 3,836 B, plus
 * its labels) -- never both, because switching pages deletes the previous
 * page's children first.
 *
 * NOT THREAD-SAFE, BY CONTRACT. Every function here must be called from the
 * LVGL task -- the task lvgl_port_start() creates -- and never from the touch
 * service, an event subscriber or app_main(). LVGL is not thread-safe and that
 * task is the single owner of the widget tree. ui_menu_init() records the
 * calling task's handle and every other entry point refuses a caller from any
 * other task (ESP_ERR_INVALID_STATE, one warning per boot), the same run-time
 * check ui_prayer_face.c applies.
 *
 * OUT OF SCOPE, deliberately: no keyboard, no WiFi join, no reboot and no
 * factory reset -- those stay on the web UI (the portal has the forms, the
 * confirmations and the CSRF token for them), and a mis-tap on a 480 x 320
 * panel must never be able to wipe an installation. The one control that writes
 * a secret's worth of state is Test adhan, which is a playback, not a change.
 */

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Record the LVGL task as this module's owner.
 *
 * Called once from `lvgl_task`, before any touch can reach the menu. Idempotent
 * for the owning task; a call from any other task is refused
 * (ESP_ERR_INVALID_STATE) and leaves the recorded owner alone.
 *
 * No LVGL object is created here: the overlay is built on the first open and
 * deleted on every close, so a boot that never opens the menu costs no LVGL
 * heap at all.
 *
 * @return ESP_OK when this task owns the menu; ESP_ERR_INVALID_STATE when
 *         another task owns it already.
 */
esp_err_t ui_menu_init(void);

/**
 * @brief Hand one touch event to the menu (gesture detection + button actions).
 *
 * Must be called from the LVGL task, once per drained `EVENT_TOUCH_INPUT`.
 *
 * While the menu is closed the event only feeds the gesture detector (press
 * record, 24 px slop, 500 ms long-press, top-right 50 x 50 corner tap). While
 * the menu is open every event restarts the 10 s auto-dismiss timer, and a
 * `HIL_TOUCH_EVENT_DOWN` runs exactly one button action when it lands on a
 * button; a DOWN or MOVE anywhere else is a no-op.
 *
 * `HIL_TOUCH_EVENT_NONE` is never published by svc_touch and is rejected.
 *
 * @param touch The payload from `EVENT_TOUCH_INPUT` (display-space x / y).
 * @return ESP_OK when applied; ESP_ERR_INVALID_ARG for NULL or an event code
 *         outside DOWN / MOVE / UP; ESP_ERR_INVALID_STATE when the caller is
 *         not the LVGL task (`ui_menu_init()` has not run, or another task).
 */
esp_err_t ui_menu_on_touch(const touch_event_payload_t *touch);

/**
 * @brief Fire the time-driven half of the menu. Call once per task iteration.
 *
 * Two things are decided here and nowhere else, because they are clocks rather
 * than events:
 *
 *   - a press held for 500 ms while the menu is closed opens it (the DOWN that
 *     started the press may still be down -- see the "action on DOWN" rule in
 *     the file header);
 *   - an open menu with no touch for 10 s closes itself.
 *
 * Cheap enough for the 10 ms loop: two tick comparisons when the menu is closed
 * and no press is armed, one when it is open.
 *
 * @return ESP_OK; ESP_ERR_INVALID_STATE when the caller is not the LVGL task.
 */
esp_err_t ui_menu_poll(void);

/**
 * @brief True while the overlay is on the glass.
 *
 * LVGL task only (it reads the page state the other entry points write). Used
 * by lvgl_port.c to decide whether the setup screen has to close the menu when
 * the provisioning AP comes up.
 */
bool ui_menu_is_open(void);

/**
 * @brief Close the overlay from outside (the port's setup-screen hand-over).
 *
 * `reason` is logged (`menu closed (<reason>)`) and must be a short literal.
 * A no-op when the menu is not open (returns ESP_OK), so the port can call it
 * unconditionally on the setup-screen edge.
 *
 * @param reason Non-NULL reason for the log line.
 * @return ESP_OK; ESP_ERR_INVALID_ARG for a NULL reason; ESP_ERR_INVALID_STATE
 *         when the caller is not the LVGL task.
 */
esp_err_t ui_menu_close(const char *reason);

#ifdef __cplusplus
}
#endif
