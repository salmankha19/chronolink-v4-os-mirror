/*
 * ui_producer.c
 *
 * ChronoLink V4 OS -- live clock face (H:MM AM/PM)
 *
 * Application band (layer 6, Constitution section 11): this file owns UI and
 * display logic, uses the svc_time service, and never calls the HAL directly.
 *
 * Design: poll, do not subscribe. The face is a consumer of the clock, so it
 * calls svc_time_get_snapshot() from its own task -- svc_time.h licenses the
 * getters from any task -- and renders only when the formatted local
 * H:MM AM/PM changes. See docs/pr6-preflight.md sections 1 and 3 for the full
 * reasoning.
 *
 *   - 250 ms poll. Bounds the display lag to <250 ms and removes the 1 Hz
 *     beat between two independent second boundaries (the same second shown
 *     twice, or skipped entirely) that a plain 1 Hz poll would produce. Four
 *     cheap getter calls per second cost nothing.
 *   - Render on change. An unchanged string submits nothing, so roughly one
 *     frame per second reaches the 3-slot queue and it cannot fill.
 *   - Clear the screen on the first frame only. A full-screen DM_CMD_CLEAR
 *     costs ~15-20 ms of DMA and lazily allocates the driver's 8 kB fill
 *     buffer, so it happens once. Each frame contains the clock string and the
 *     lamp badge (one DM_CMD_DRAW_TEXT_SCALED each), the two date lines, plus
 *     an optional red banner (fill + 2 text commands) when the RTC is
 *     untrusted. No per-frame erase: each scaled glyph blit paints its full
 *     rect including background, which is also why the badge is padded to a
 *     fixed column count. Maximum is 1 clear + 2 + 2 + 3 = 8 commands against
 *     DM_MAX_CMDS_PER_FRAME 16.
 *
 * The submit runs in this task, never in an esp_timer callback or the kernel
 * dispatcher: display_manager_submit_frame() can block for ~10 ms worst case
 * (5 ms mutex + 5 ms queue). The task is pinned to core 0, leaving core 1 to
 * the 60 Hz display pump in core1_task.
 *
 * The task owns two screens: the provisioning AP screen (one unified layout
 * for both entry scenarios -- no credentials stored, and credential lockout)
 * and the clock face.
 * While the AP screen is up the loop submits one self-contained layout
 * (leading DM_CMD_CLEAR) and skips the clock work entirely. s_last_text holds
 * the draw key of whatever is on the panel -- "AP_<ssid>_<passphrase>" or the
 * clock key -- so a mode change, a passphrase rotation, or a time/date change
 * always forces a re-render.
 *
 * Touch (Slice 1 of the night-lamp UI, see docs/night-lamp-design.md). The face
 * carries one interactive control: a whole-screen tap cycles the WS2812B lamp
 * mode OFF -> MANUAL -> AUTO -> OFF through svc_led_set_mode(), and a 16-column
 * badge at the top of the face shows the mode plus whether the lamp is
 * commanded on. Touch arrives as EVENT_TOUCH_INPUT on an 8-deep subscriber
 * queue that ui_producer_start() creates and registers; the loop drains it
 * non-blocking once per poll, after the AP branch, so a tap is ignored while
 * the provisioning screen owns the panel and the queue is flushed when that
 * screen goes away. Only HIL_TOUCH_EVENT_DOWN is a tap (the service already
 * collapses a held finger into one DOWN), and taps closer than 300 ms are
 * dropped. This is still one producer and one task: the badge is just another
 * command in the same frame, and the call is application -> service, never the
 * HAL.
 */
#include "ui_producer.h"
#include "display_manager.h"
#include "svc_time.h"
#include "svc_network.h"
#include "svc_prayer_engine_service.h"
#include "svc_led.h"
#include "svc_touch.h"   /* touch_event_payload_t + the HIL_TOUCH_EVENT_* codes */
#include "event_bus.h"   /* EVENT_TOUCH_INPUT, event_bus_subscribe() */
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "font_ui_sans.h"

static const char *TAG = "ui_producer";

/* Layout: portrait 320x480, font_id 1 (FONT_UI_SANS, RGB565); font_id 0
   (FONT_BUILTIN_8X8) remains the mono path for 1-bit panels.
   8 glyphs = 64 px wide. */
#define UI_CLOCK_X 128   /* (320 - 8*8) / 2 */
#define UI_CLOCK_Y 232

#define UI_POLL_PERIOD_MS 250

/* Lamp badge (Slice 1 touch feedback). Fixed column count on purpose: the
   scaled-glyph blit paints its whole rect including background, so a shorter
   string drawn over a longer one would leave the tail of the old one visible.
   16 columns covers the longest label, "LAMP MANUAL OFF" (15 chars), so the
   pad is always a pad and never a truncation; at h=18 a column is ~12 px, i.e.
   192 px of 320 -- centred, and clear of the red banner (H-70 .. H-10). */
#define UI_LAMP_LABEL_W 16
#define UI_LAMP_LABEL_Y 16   /* top of the face; the clock starts at y ~197 */

/* Touch input. 8 slots is ~2 s of MOVE traffic: the loop drains every 250 ms,
   and event_bus_dispatch() drops a copy rather than blocking when a subscriber
   queue is full, so the depth only has to survive one poll. */
#define UI_TOUCH_QUEUE_DEPTH 8

/* Minimum spacing between two accepted taps. A finger that taps twice inside
   300 ms is one gesture, not two mode changes; it also hides the contact
   bounce the controller reports as a DOWN/UP/DOWN burst. */
#define UI_TAP_DEBOUNCE_MS 300

/* hal_gfx_color_t is RGB565, so pack the channels instead of passing a 24-bit
   literal (0xFFFFFF would be truncated to 0xFFFF). */
#define UI_COLOR_BLACK HAL_GFX_ColorFromRGB(0x00, 0x00, 0x00)
#define UI_COLOR_WHITE HAL_GFX_ColorFromRGB(0xFF, 0xFF, 0xFF)

/* The payload is memcpy'd out of evt.data, so it must fit; event_init_payload()
   would otherwise truncate the edge silently. 6 bytes today, data[] is 32. */
_Static_assert(sizeof(touch_event_payload_t) <= sizeof(((event_t *)0)->data),
               "touch_event_payload_t exceeds event_t.data size");

static TaskHandle_t s_producer_task = NULL;
static char s_last_text[160] = {0};   /* draw_key[160]; see the clock path */

/* Touch subscription. Created and registered by ui_producer_start() before the
   task exists; only the producer task reads it afterwards. */
static QueueHandle_t s_touch_q = NULL;

/* Tap debounce, owned by the producer task. s_have_last_tap exists because
   tick 0 is a legal timestamp (right after boot): without the flag the first
   tap would be compared against an uninitialised baseline. */
static TickType_t s_last_tap_tick = 0;
static bool       s_have_last_tap = false;

/* Padded badge text, owned by the producer task. It is both drawn and folded
   into the draw key, so the rect can never shrink without a redraw. */
static char s_lamp_label[UI_LAMP_LABEL_W + 1] = {0};
static bool s_lamp_known = false;



/* --------------------------------------------------------------------------
 * Lamp badge text + tap handling
 * -------------------------------------------------------------------------- */

static const char *lamp_mode_name(uint8_t mode)
{
    switch (mode) {
    case SVC_LED_MODE_OFF:    return "OFF";
    case SVC_LED_MODE_MANUAL: return "MANUAL";
    case SVC_LED_MODE_AUTO:   return "AUTO";
    default:                  return "?";
    }
}

/* Write `raw` into the badge as exactly UI_LAMP_LABEL_W columns: padded with
   spaces, or cut if it were ever longer than the field. Explicit rather than
   snprintf("%-*s") so the width is a property of this function, not of the
   format string, and so a longer label can never produce a wider rect. */
static void set_lamp_label(const char *raw)
{
    size_t len = strlen(raw);

    if (len > (size_t)UI_LAMP_LABEL_W) {
        len = (size_t)UI_LAMP_LABEL_W;
    }
    memcpy(s_lamp_label, raw, len);
    for (size_t i = len; i < (size_t)UI_LAMP_LABEL_W; i++) {
        s_lamp_label[i] = ' ';
    }
    s_lamp_label[UI_LAMP_LABEL_W] = '\0';
}

/* Re-read the lamp state and rebuild the padded badge.

   Called on every poll, not only when a tap happens: svc_led decides on its own
   tick (window, lux dwell, brightness), so the badge can change with no event
   to tell us. svc_led_start() runs *after* this task in main.c and fails closed
   with ESP_ERR_INVALID_STATE until then, so the first polls get a placeholder;
   after one successful read a failed read (snapshot lock timeout) holds the
   last badge instead of flapping the panel between two states. */
static void refresh_lamp_label(void)
{
    svc_led_state_t led;

    if (svc_led_get_state(&led) == ESP_OK) {
        /* Longest form is "LAMP MANUAL OFF" (15 of the 16 columns). */
        char raw[24];
        snprintf(raw, sizeof raw, "LAMP %s %s",
                 lamp_mode_name(led.mode), led.commanded_on ? "ON" : "OFF");
        set_lamp_label(raw);
        s_lamp_known = true;
        return;
    }

    if (!s_lamp_known) {
        set_lamp_label("LAMP --");
    }
}

/* Drain the touch queue without blocking and turn press edges into mode changes.

   Slice 1 is a whole-screen control: every tap advances the mode, whatever the
   coordinates. Slice 2 replaces this with positioned buttons (docs/STATUS.md,
   docs/night-lamp-design.md), which is why the coordinates are logged now --
   svc_touch publishes display-space coordinates (its own rotation/mirror from
   svc_config already applied), so Slice 2 can hit-test the frame it draws in.

   Only HIL_TOUCH_EVENT_DOWN is accepted. svc_touch emits exactly one DOWN per
   press (the controller repeats DOWN while a finger rests) and pairs it with a
   synthetic UP, so acting on DOWN makes the response immediate instead of
   waiting for the lift while a held finger still cycles only once. The UP that
   follows is drained and ignored: acting on it would double-count the tap, and
   a drag (DOWN, MOVE, MOVE, UP) must still be one mode change, not four. */
static void poll_touch_taps(void)
{
    if (!s_touch_q) {
        return;   /* the queue could not be allocated at start */
    }

    event_t evt;
    touch_event_payload_t touch;

    while (xQueueReceive(s_touch_q, &evt, 0) == pdTRUE) {
        if (evt.type != EVENT_TOUCH_INPUT) {
            continue;   /* one subscription, one type: defensive only */
        }
        /* memcpy, not a cast: evt.data is a uint8_t[] and the payload holds
           uint16_t members, so its natural offset inside the struct is not
           something this file should assume. The compiler folds this to two
           loads anyway. */
        memcpy(&touch, evt.data, sizeof touch);

        if (touch.event != HIL_TOUCH_EVENT_DOWN) {
            continue;
        }

        TickType_t now = xTaskGetTickCount();
        if (s_have_last_tap &&
            (now - s_last_tap_tick) < pdMS_TO_TICKS(UI_TAP_DEBOUNCE_MS)) {
            ESP_LOGD(TAG, "tap at (%u,%u) ignored: within %d ms debounce",
                     (unsigned)touch.x, (unsigned)touch.y, UI_TAP_DEBOUNCE_MS);
            continue;
        }
        s_last_tap_tick = now;
        s_have_last_tap = true;

        svc_led_state_t led;
        if (svc_led_get_state(&led) != ESP_OK) {
            /* svc_led is not up yet (main.c starts it after this task) or its
               snapshot lock timed out. There is no mode to advance: drop the
               tap rather than guess, and never assume OFF. */
            ESP_LOGD(TAG, "tap dropped: lamp state unavailable");
            continue;
        }

        /* A mode outside the enum can only come from a corrupted NVS image
           (svc_config validates on load as well); treat it as OFF instead of
           letting the modulo land anywhere. */
        unsigned cur = ((unsigned)led.mode < (unsigned)SVC_LED_MODE_COUNT)
                       ? (unsigned)led.mode
                       : (unsigned)SVC_LED_MODE_OFF;
        svc_led_mode_t next =
            (svc_led_mode_t)((cur + 1u) % (unsigned)SVC_LED_MODE_COUNT);

        esp_err_t err = svc_led_set_mode(next);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "tap at (%u,%u): set_mode(%u) failed: %s",
                     (unsigned)touch.x, (unsigned)touch.y,
                     (unsigned)next, esp_err_to_name(err));
        } else {
            ESP_LOGI(TAG, "tap at (%u,%u): lamp mode %u -> %u",
                     (unsigned)touch.x, (unsigned)touch.y,
                     cur, (unsigned)next);
        }
    }
}

/* --------------------------------------------------------------------------
 * Producer task (core 0)
 * -------------------------------------------------------------------------- */

static void ui_producer_task(void *arg)
{
    (void)arg;

    bool first_frame = true;
    bool was_valid = false;
    TickType_t boot_tick = xTaskGetTickCount();

    /* Startup splash: immediate feedback before time is ready. */
    {
        dm_frame_t splash;
        memset(&splash, 0, sizeof splash);
        splash.flags = DM_FRAME_FLAG_NONE;
        uint8_t n = 0;
        dm_cmd_clear(&splash.cmds[n++], UI_COLOR_BLACK);
        dm_cmd_draw_text_scaled(&splash.cmds[n++], 80, 200, 1, 24, "Starting...");
        splash.cmd_count = n;
        display_manager_submit_frame(&splash);
    }

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(UI_POLL_PERIOD_MS));

        /* CR #4: single provisioning AP screen. svc_network_is_ap_mode() covers
           both entry scenarios -- no credentials stored at boot, and credential
           lockout -- and the identity is "ChronoLink-<MAC4>" either way, so
           there is one branch, not two. */
        if (svc_network_is_ap_mode()) {
            /* 33 = worst-case 802.11 SSID (32) + NUL; 17 = the 16-char
               passphrase + NUL. Both getters fail closed on a too-small buffer
               and while the identity is not ready, so a partial identity can
               never be drawn. */
            char ssid[33] = {0};
            char pass[17] = {0};

            /* AP mode can end between the predicate above and these calls
               (recovery idle/absolute timeout, stop from a worker); both then
               return ESP_ERR_INVALID_STATE. Skip the frame and retry next
               poll -- never draw stale or empty strings, and never build a key
               from half an identity. */
            if (svc_network_get_ap_ssid(ssid, sizeof(ssid)) != ESP_OK ||
                svc_network_get_ap_passphrase(pass, sizeof(pass)) != ESP_OK) {
                continue;
            }

            char draw_key[128];
            snprintf(draw_key, sizeof(draw_key), "AP_%s_%s", ssid, pass);

            if (strcmp(draw_key, s_last_text) != 0) {
                dm_frame_t frame;
                memset(&frame, 0, sizeof(frame));
                frame.flags = DM_FRAME_FLAG_NONE;

                /* 9 commands (1 clear + 8 text) against
                   DM_MAX_CMDS_PER_FRAME 16. Longest string is the 15-char
                   SSID; DM_MAX_TEXT_LEN is 32, i.e. 31 usable chars. */
                uint8_t n = 0;
                dm_cmd_clear(&frame.cmds[n++], UI_COLOR_BLACK);
                dm_cmd_draw_text_scaled(&frame.cmds[n++], 10, 30, 1, 24,
                                        "WiFi Provisioning Mode");
                dm_cmd_draw_text_scaled(&frame.cmds[n++], 10, 70, 1, 18,
                                        "Connect to:");
                dm_cmd_draw_text_scaled(&frame.cmds[n++], 10, 95, 1, 18, ssid);
                dm_cmd_draw_text_scaled(&frame.cmds[n++], 10, 125, 1, 18,
                                        "Password:");
                dm_cmd_draw_text_scaled(&frame.cmds[n++], 10, 150, 1, 18, pass);
                dm_cmd_draw_text_scaled(&frame.cmds[n++], 10, 180, 1, 18,
                                        "Open Browser:");
                dm_cmd_draw_text_scaled(&frame.cmds[n++], 10, 205, 1, 18,
                                        "192.168.4.1");
                dm_cmd_draw_text_scaled(&frame.cmds[n++], 10, 235, 1, 16,
                                        "Auto-exits when idle");
                frame.cmd_count = n;

                if (!display_manager_submit_frame(&frame)) {
                    ESP_LOGW(TAG, "AP frame submit failed");
                } else {
                    /* Copy only after a successful submit, so a dropped frame
                       is retried on the next poll (same as the clock path). */
                    strncpy(s_last_text, draw_key, sizeof(s_last_text) - 1);
                    s_last_text[sizeof(s_last_text) - 1] = '\0';
                }
            }
            continue; /* Skip the clock logic below */
        }

        /* If we just left AP mode, force a full clock redraw. first_frame
           matters here: it is what emits the DM_CMD_CLEAR, and the AP screen
           paints outside the clock's own rects (down to y=235), so without the
           clear its lines would survive underneath the clock. The AP key is
           compared by prefix because it embeds the SSID and passphrase. */
        if (strncmp(s_last_text, "AP_", 3) == 0) {
            s_last_text[0] = '\0';
            first_frame = true;
            /* Taps made at the provisioning screen are not commands to the
               clock face: drop whatever queued while the AP screen owned the
               panel (at most UI_TOUCH_QUEUE_DEPTH stale presses) instead of
               replaying them here and cycling the lamp on the way out.
               xQueueReset() never blocks. */
            if (s_touch_q) {
                xQueueReset(s_touch_q);
            }
        }

        /* Touch (Slice 1): one tap cycles the lamp mode. Drained after the AP
           handling so a tap never acts while provisioning is on screen, and so
           the flush above always wins on the transition poll. Non-blocking: no
           event means the queue is empty and the poll continues immediately. */
        poll_touch_taps();

        svc_time_snapshot_t snap;
        if (svc_time_get_snapshot(&snap) != ESP_OK || !snap.valid) {
            /* Tolerated, not fatal: svc_time_start() runs after
               ui_producer_start(), and the clock is unset until an RTC read
               or an NTP sync lands. Log the transition, not every poll. */
            if (was_valid) {
                ESP_LOGW(TAG, "time not yet valid");
                was_valid = false;
            }
            continue;
        }
        if (!was_valid) {
            ESP_LOGI(TAG, "time valid, producing");
            was_valid = true;
        }

        bool regen = svc_prayer_engine_service_is_regenerating();
        bool untrusted = snap.rtc_untrusted;
        bool show_banner = untrusted && ((xTaskGetTickCount() - boot_tick) > pdMS_TO_TICKS(60000));

        char buf[48];
        if (untrusted) {
            snprintf(buf, sizeof buf, "--:--%s", regen ? " *upd" : "");
        } else {
            int h12 = snap.local.hours % 12;
            if (h12 == 0) h12 = 12;
            const char *mer = (snap.local.hours < 12) ? "AM" : "PM";
            const char *sync = (snap.state != SVC_TIME_STATE_NTP_SYNCED) ? " *no sync" : "";
            snprintf(buf, sizeof buf, "%d:%02d%s%s%s",
                     h12, (unsigned)snap.local.minutes, mer,
                     sync, regen ? " *upd" : "");
        }

        /* Gregorian and Hijri date strings for the two lines below the
           clock. Both empty when untrusted — the red banner covers that
           state. */
        char greg_date[24]  = {0};
        char hijri_date[32] = {0};
        if (!untrusted) {
            time_t epoch = 0;
            struct tm tm_local;
            if (svc_time_get_epoch(&epoch) == ESP_OK &&
                localtime_r(&epoch, &tm_local) != NULL) {
                strftime(greg_date, sizeof(greg_date), "%a %d %b %Y", &tm_local);
            }
            svc_prayer_engine_times_t times;
            if (svc_prayer_engine_service_get_times(&times) == ESP_OK &&
                times.hijri_year != 0) {
                /* Numeric DD/MM/YYYY, all digits. Uniform 10 chars
                   regardless of month name; language-agnostic (05 is 05
                   in every script); keeps the panel's date line the
                   same width every month. Web UI keeps the word form
                   from the API's full `month_name` field. */
                snprintf(hijri_date, sizeof(hijri_date), "%02u/%02u/%u",
                         (unsigned)times.hijri_day,
                         (unsigned)times.hijri_month,
                         (unsigned)times.hijri_year);
            }
        }

        /* Lamp badge text: refreshed every poll because svc_led changes state on
           its own tick with no event to announce it. */
        refresh_lamp_label();

        /* Unique hash including dates, banner state and the lamp badge forces
           redraws on transitions (midnight, RTC trust change, banner
           show/hide, a tap, svc_led switching the lamp on or off).
           160 bytes covers the type-level worst case: buf[48] +
           greg_date[24] + hijri_date[32] + s_lamp_label[17] + separators +
           %d + NUL = 126, with headroom for future growth. */
        char draw_key[160];
        snprintf(draw_key, sizeof(draw_key), "%s|%s|%s|%d|%s",
                 buf, greg_date, hijri_date, (int)show_banner, s_lamp_label);

        if (strcmp(draw_key, s_last_text) == 0) {
            continue;
        }

        int W = HAL_GFX_GetDisplayWidth();
        int H = HAL_GFX_GetDisplayHeight();
        /* Fit H:MM within 80% of panel width. The real (Inter SemiBold)
           font's digits are ~2:3 (w:h) and the colon ~1:3, so H:MM
           spans about 3 × target_h. Panel height bounds the size too:
           5/16 of H is the designed proportion. Take the smaller.
           The RGB565 placeholder's glyphs are square (8x8 native), so
           they overflow this box until the real font is generated;
           the pipeline still executes and clips cleanly. */
        uint16_t target_h_by_h = (uint16_t)(H * 5 / 16);
        uint16_t target_h_by_w = (uint16_t)((W * 8 / 10) / 3);
        uint16_t target_h = (target_h_by_h < target_h_by_w)
                            ? target_h_by_h : target_h_by_w;

        dm_frame_t frame;
        memset(&frame, 0, sizeof frame);
        frame.flags = DM_FRAME_FLAG_NONE;

        uint8_t n = 0;

        if (first_frame) {
            dm_cmd_clear(&frame.cmds[n++], UI_COLOR_BLACK);
            first_frame = false;
        }

        /* Center the clock string based on its actual width. */
        int16_t glyph_w = (int16_t)(target_h * 2 / 3);
        int16_t time_w  = (int16_t)(strlen(buf) * glyph_w);
        int16_t x0 = (int16_t)((W - time_w) / 2);
        int16_t y0 = (int16_t)((H - target_h) / 2);

        if (show_banner) {
            y0 -= (int16_t)(target_h / 3); /* shift time up to make room */
        }

        dm_cmd_draw_text_scaled(&frame.cmds[n++], x0, y0,
                                /* font_id */ 1, target_h, buf);

        /* Lamp badge: fixed 16 columns at h=18, centred at the top of the face
           (UI_LAMP_LABEL_Y). That strip is the only one no other element uses
           -- the date lines start below the clock, and the red banner owns the
           bottom 60 px at H-70, so the badge stays visible in every state,
           including untrusted-time. Same 2:3 glyph aspect as the clock and the
           dates; the string is padded to full width, so the rect never shrinks
           and no residue is left behind. */
        {
            const uint16_t lamp_h  = 18;
            const int16_t  lamp_gw = (int16_t)(lamp_h * 2 / 3);   /* 12 px */
            int16_t lamp_x = (int16_t)((W - (int)(UI_LAMP_LABEL_W * lamp_gw)) / 2);

            if (lamp_x < 0) {
                lamp_x = 0;
            }
            dm_cmd_draw_text_scaled(&frame.cmds[n++], lamp_x, UI_LAMP_LABEL_Y,
                                    /* font_id */ 1, lamp_h, s_lamp_label);
        }

        /* Two lines below the clock: Gregorian, then Hijri. Both at h=22,
           centred. 14 px/glyph at h=22 matches the 2:3 aspect used for
           the clock. Skipped entirely when untrusted — the banner covers
           that state. */
        if (greg_date[0] || hijri_date[0]) {
            const uint16_t small_h  = 22;
            const int16_t  small_gw = 14;
            int16_t y_dates = y0 + (int16_t)target_h + 8;

            if (greg_date[0]) {
                int16_t g_w = (int16_t)(strlen(greg_date) * small_gw);
                int16_t g_x = (int16_t)((W - g_w) / 2);
                dm_cmd_draw_text_scaled(&frame.cmds[n++], g_x, y_dates,
                                        /* font_id */ 1, small_h, greg_date);
                y_dates += 26;
            }
            if (hijri_date[0]) {
                int16_t h_w = (int16_t)(strlen(hijri_date) * small_gw);
                int16_t h_x = (int16_t)((W - h_w) / 2);
                dm_cmd_draw_text_scaled(&frame.cmds[n++], h_x, y_dates,
                                        /* font_id */ 1, small_h, hijri_date);
            }
        }

        if (show_banner) {
            /* Two-line red banner at the bottom. */
            int16_t banner_y = (int16_t)(H - 70);
            dm_cmd_fill_rect(&frame.cmds[n++], 0, banner_y, (int16_t)W, 60,
                             HAL_GFX_ColorFromRGB(0xC0, 0x39, 0x2B));
            dm_cmd_draw_text_scaled(&frame.cmds[n++], 10, (int16_t)(banner_y + 6),
                                    /* font_id */ 1, 22, "Time invalid");
            dm_cmd_draw_text_scaled(&frame.cmds[n++], 10, (int16_t)(banner_y + 32),
                                    /* font_id */ 1, 16, "Check internet");
        }

        frame.cmd_count = n;

        if (!display_manager_submit_frame(&frame)) {
            ESP_LOGW(TAG, "frame submit failed");
        } else {
            strncpy(s_last_text, draw_key, sizeof s_last_text - 1);
            s_last_text[sizeof(s_last_text) - 1] = '\0';
        }
    }
}

void ui_producer_start(void)
{
    if (s_producer_task) {
        return;   /* idempotent */
    }

    /* display_manager_init() is deliberately NOT called here: core_os_init()
       already initialised it, and the second call only logs "Already
       initialized". */

    /* Register the scalable UI font (id 1) before the task can
       submit any frame. font_engine_register() is idempotent on
       a given id; a second call after a soft restart harmlessly
       fails and is ignored. */
    if (!font_engine_register(&FONT_UI_SANS)) {
        ESP_LOGD(TAG, "scalable font register skipped (already registered or invalid)");
    }

    /* Touch subscription. Created and registered here, before the task exists,
       for two reasons: only the task drains it afterwards (one writer, no
       lock), and event_bus_subscribe() is documented as init-time only -- it is
       not safe against event_bus_dispatch(). svc_touch_start() runs much later
       in main.c, so no EVENT_TOUCH_INPUT can be in flight for the queue to be
       registered against; a failed queue leaves the clock running without touch
       control, exactly as if the panel were absent. */
    s_touch_q = xQueueCreate(UI_TOUCH_QUEUE_DEPTH, sizeof(event_t));
    if (!s_touch_q) {
        ESP_LOGE(TAG, "touch queue allocation failed -- no tap control");
    } else if (!event_bus_subscribe(s_touch_q, EVENT_TOUCH_INPUT)) {
        ESP_LOGE(TAG, "event_bus_subscribe(EVENT_TOUCH_INPUT) failed -- no tap control");
        vQueueDelete(s_touch_q);
        s_touch_q = NULL;
    }

    /* 4096 B, not the original 3072: the task holds a whole dm_frame_t (~700 B)
       plus the draw key and the label/date strings, and it now also drains an
       event_t and a svc_led_state_t snapshot. Nothing measures the high-water
       mark, and an overflow here reboots the clock, so the margin is deliberate. */
    if (xTaskCreatePinnedToCore(ui_producer_task, "ui_prod", 4096, NULL,
                                tskIDLE_PRIORITY + 2, &s_producer_task, 0) != pdPASS) {
        ESP_LOGE(TAG, "failed to create producer task");
        s_producer_task = NULL;
        return;
    }

    ESP_LOGI(TAG, "UI producer started (poll %d ms, touch %s)",
             UI_POLL_PERIOD_MS, s_touch_q ? "subscribed" : "unavailable");
}
