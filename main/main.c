/*
 * main.c
 *
 * ChronoLink V4 OS — Application Entry Point
 *
 * Boot sequence:
 *   1. boot_manager_init()  — NVS, FATFS, HAL, Core OS. A non-zero return is
 *      FATAL: app_main() publishes a banner, calls
 *      esp_ota_mark_app_invalid_rollback_and_reboot() -- which reverts to the
 *      previous OTA slot and does not return when one exists -- and, when that
 *      does return (no rollback candidate), drives the WS2812B night lamp
 *      solid red through the HIL and halts in a delay loop. No service is
 *      started and the image is never marked valid on this path. Rationale at
 *      the call site and in docs/DEFERRED_WORK.md A4.
 *   2. font_engine_register() — Register built-in 8×8 font (id = 0)
 *   3. svc_config_start()   — Configuration service (NVS namespace "config")
 *   4. svc_backlight_start() — LCD backlight: LEDC owns GPIO8, persisted level
 *      applied immediately (the HAL starts at duty 0, i.e. dark)
 *   5. ui_producer_start()  — Start declarative UI frame producer (legacy path;
 *      on the ES3C40P rig, whose board header sets PDL_UI_BACKEND_LVGL, the
 *      LVGL port `lvgl_port_start()` takes this slot: ui_lvgl, LVGL v8)
 *   6. svc_time_start()     — RTC + NTP time service (first event-bus subscriber)
 *   7. svc_timetable_init() — Load year timetable from /storage (if present)
 *   8. svc_prayer_engine_service_start() — Prayer times + EVENT_PRAYER_TIMES_UPDATED
 *   9. svc_led_start()      — Night lamp (OFF/MANUAL/AUTO, lux hysteresis)
 *  10. svc_network_start()  — WiFi station; publishes EVENT_NETWORK_CONNECTED
 *  11. svc_http_start()     — HTTP server (REST + web UI + OTA)
 *  12. svc_audio_start()    — Adhan playback (after svc_http success)
 *  13. svc_scheduler_init/start() — 1 Hz prayer poll, EVENT_PRAYER_TIME_REACHED
 *  14. svc_touch_init/start()   — FT6336U poll, EVENT_TOUCH_INPUT (id 7),
 *      consumed by `ui_producer`'s tap handler (registered at step 5)
 *  15. audio_test_init()    — Initialize audio (if enabled), then the boot
 *      chime: one 440 Hz / 1 s tone at half the configured adhan_volume,
 *      restored as soon as the tone ends (rig only, CONFIG_AUDIO_TEST_ENABLE)
 *  16. esp_ota_mark_app_valid_cancel_rollback() — mark new OTA image valid
 *      only after all services above are running (#129 R2: was previously
 *      called inside boot_manager_init(), before any service started).
 *
 * Copyright (c) 2026 ChronoLink Project
 */
#include "core_os.h"
#include "esp_log.h"
#include "esp_ota_ops.h"       /* #129 (R2): rollback mark-valid/invalid */
#include "boot_manager.h"
#include "ui_producer.h"
#include "font_engine.h"
#include "font_builtin_8x8.h"
#include "svc_time.h"
#include "svc_network.h"
#include "svc_config.h"
#include "svc_backlight.h"
#include "svc_prayer_engine_service.h"
#include "svc_timetable.h"
#include "svc_scheduler.h"
#include "svc_touch.h"
#include "svc_led.h"
#include "svc_http.h"
#include "svc_audio.h"
#include "led_api.h"           /* A4: HIL fault indication, fatal path only */
#include "audio_api.h"         /* HIL: audio_set_volume() — the boot chime's
                                  half-volume bracket (CONFIG_AUDIO_TEST_ENABLE
                                  builds only; see the chime at step 15)       */
#include "pdl_pins.h"          /* PDL_BOARD_NAME — board identity for the boot banner */

/* LVGL port (components/ui_lvgl). The board header above decides: the rig sets
   PDL_UI_BACKEND_LVGL (pdl_pins_es3c40p.h) and gets lvgl_port_start() at the
   ui_producer_start() slot below; V4 does not define it and the preprocessed
   text of this file is unchanged there. docs/LVGL_MIGRATION_PLAN.md P1. */
#if defined(PDL_UI_BACKEND_LVGL) && (PDL_UI_BACKEND_LVGL)
#include "lvgl_port.h"
#endif

#ifdef CONFIG_AUDIO_TEST_ENABLE
#include "audio_test.h"
#endif

/* Compile-time gate: the V4 PCB's only populated serial path is native
 * USB-Serial-JTAG (IO19/20 -- USB-C J1 through U1). UART0 reaches IO43/44
 * only on J2, which is DNI, so a UART primary console sends ROM,
 * second-stage bootloader and app output into an unpopulated header and the
 * board looks dead on the bench. sdkconfig.defaults selects
 * CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG; if a persisted sdkconfig still holds
 * CONFIG_ESP_CONSOLE_UART_DEFAULT (or NONE/USB_CDC), fail the build instead
 * of shipping a silent image. TRM 4.1 / 4.5; docs/bringup.md 0.1. */
#if !defined(CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG)
#error "Console must be USB-Serial-JTAG: UART0 (IO43/44) reaches only DNI J2. Keep CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y and regenerate sdkconfig.single_mcu*."
#endif

static const char *TAG = "main";

void app_main(void)
{
    ESP_LOGI(TAG, "ChronoLink v4 OS - ESP32-S3 Starting");
    /* Which hardware target this image was built for. PDL_BOARD_NAME comes from
     * the board header selected by pdl_pins.h's dispatcher (-D BOARD_V4 or
     * -D BOARD_ES3C40P_RIG in the env's build_flags; see docs/boards.md). Printed
     * first so a log capture from a bench rig is unambiguous about its target. */
    ESP_LOGI(TAG, "Board: %s", PDL_BOARD_NAME);

    if (boot_manager_init(0) != 0) {
        /* FATAL. boot_manager_init() returns -1 for a failed NVS init, FATFS
           mount, HAL_Init(), event/state queue creation, or kernel task
           creation -- and in those cases it publishes no OK / HANDOFF OK /
           READY, because nothing behind the failed stage is running. Three
           consequences, all deliberate:

             - No service_start() below may run. Every one of them needs the
               event bus, the display pump or the HAL that just failed; running
               them produces dozens of "failed" warnings for a kernel that does
               not exist.
             - esp_ota_mark_app_valid_cancel_rollback() is NOT reached on this
               path, so the image is never marked valid. The new image is
               treated as bad instead of being given the benefit of the doubt.
             - Recovery is attempted now, not left to a later reset:
               esp_ota_mark_app_invalid_rollback_and_reboot() below reverts to
               the previous OTA slot and reboots into it. That call does NOT
               return when a rollback candidate exists -- reverting is the
               field recovery we want, and it must not be dropped again.

           It returns only when no rollback happened: no bootable previous
           slot (factory-fresh device that was never OTA'd), or rollback is
           disabled in this build. That branch is handled below. Which of
           halt / bounded restart / visible fault indication is right for a
           device with no candidate is still open: see
           docs/DEFERRED_WORK.md A4. */
        ESP_LOGE(TAG, "========================================================");
        ESP_LOGE(TAG, "FATAL: boot_manager_init() failed -- boot aborted");
        ESP_LOGE(TAG, "No service started. Image NOT marked valid.");
        ESP_LOGE(TAG, "Attempting rollback to the previous OTA slot...");
        ESP_LOGE(TAG, "========================================================");

        esp_err_t rollback_err = esp_ota_mark_app_invalid_rollback_and_reboot();

        /* Reached only if the rollback did not happen -- see the comment
           above. There is no image to fall back to and no service running, so
           the boot ends here. */
        ESP_LOGE(TAG, "FATAL: rollback did not happen (%s) -- halting; "
                      "serial recovery (USB reflash) required",
                 esp_err_to_name(rollback_err));

        /* Visible fault indication: the WS2812B night lamp solid red. On the V4
           PCB that is the single fitted LED1 (DOUT is NC, so one LED is the
           whole lamp); a strip clipped onto the rig gets the same frame. The
           console lines above are enough on a bench, but a deployed clock in
           an enclosure that halts with a dark panel and a dark lamp is
           indistinguishable from a dead power supply -- and this is the last
           code that will ever run on this device, so the state has to be
           something a person can see.

           Why the HIL and not svc_led or the HAL:
             - svc_led cannot be started from here (no service is started on
               this path), and that is also why a plain latched frame is safe:
               nothing else can ever change the colour again.
             - hil led_api.h is the adapter that owns the "whole strip, one
               colour" policy and the RGB -> GRB conversion. hal_ws2812b.h
               takes raw GRB bytes and has no pixel-count constant, so calling
               it here would duplicate HIL_NIGHTLAMP_LED_COUNT in the app and
               put the wire-order conversion in the wrong layer.

           Why it can work this early: the RMT channel sits below HAL_Init()
           and below every stage that can fail on this path, so no service, no
           event bus and no task is needed. HAL_WS2812B_SetPixels() does take
           the channel mutex, but nothing else has started, so nothing else
           can hold it and the 500 ms bound (hal_ws2812b.h) is never spent.

           No #ifdef gate: there is no WS2812B Kconfig symbol and no PDL_HAS_*
           for the lamp, and PDL_PIN_WS2812B_DIN must keep its single source.
           The HIL already answers "this board has no lamp pin" at runtime
           (HAL_ERR_DEV -> false), so each call's bool is checked and a failure
           is logged, not escalated -- the boot is over either way. */
        if (!hil_nightlamp_init()) {
            ESP_LOGE(TAG, "Fault indication unavailable: WS2812B init failed");
        } else if (!hil_nightlamp_set_color(255, 0, 0)) {
            ESP_LOGE(TAG, "Fault indication unavailable: lamp write failed");
        } else {
            ESP_LOGE(TAG, "Fault indication: night lamp solid red (%d LED%s)",
                     (int)HIL_NIGHTLAMP_LED_COUNT,
                     HIL_NIGHTLAMP_LED_COUNT == 1 ? "" : "s");
        }

        /* Deliberate halt, not a silent spin: the lines above and the banner
           are on the console, the lamp shows red, the panel never gets a
           frame, and nothing else runs. No restart here -- with no candidate
           every restart fails identically, so it would only hide the failure.
           Alternatives in DEFERRED_WORK A4. */
        while (1) {
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }

    /* Register built-in font before any UI producer uses it */
    font_engine_register(&FONT_BUILTIN_8X8);

    /* svc_config is a data-only service: no background task, no events.
       Start it before anything that needs location/calculation inputs.
       Non-fatal: on failure, defaults are used and setters return
       ESP_ERR_INVALID_STATE. */
    esp_err_t config_err = svc_config_start();
    if (config_err != ESP_OK) {
        ESP_LOGW(TAG, "svc_config_start failed: %s -- running on defaults",
                 esp_err_to_name(config_err));
    }

    /* LCD backlight (svc_backlight, layer 5). Here, and not later, for two
       reasons:
         - boot_manager_init() already ran HAL_Init(), so the panel exists and
           a lit backlight shows something instead of a grey rectangle;
         - pdl_board_init() no longer drives GPIO8 -- LEDC owns the pad from
           this call on -- and HAL_Backlight_Init() starts at duty 0, so the
           panel is DARK until svc_backlight_start() applies a level. It reads
           `backlight_percent` from svc_config (hence after svc_config_start)
           and writes it before returning, which is what closes that window.
       Before the UI start below (ui_producer_start(), or lvgl_port_start() on
       the rig) so the first frame is never produced for a
       dark panel. Non-fatal: a board without the pin keeps time, and svc_http
       keeps working (the portal still stores the level). */
    esp_err_t bl_err = svc_backlight_start();
    if (bl_err != ESP_OK) {
        ESP_LOGW(TAG, "svc_backlight_start failed: %s -- panel backlight not driven",
                 esp_err_to_name(bl_err));
    }

#if defined(PDL_UI_BACKEND_LVGL) && (PDL_UI_BACKEND_LVGL)
    /* ES3C40P rig: LVGL owns the panel. lvgl_port_start() creates lvgl_task and
       registers the display driver, so its flush callback is the only caller of
       HAL_Display_BlitRect() and the LVGL task is the ONE drawing task
       (docs/LVGL_MIGRATION_PLAN.md section 5). ui_producer_start() is NOT called
       on this board: it is the only caller of display_manager_submit_frame(), so
       with no producer the kernel's core1_task pump (core_os.c:413) blocks on an
       empty queue and never draws. The legacy path is retired here by having
       nothing to render, not by a second switch -- core_os.c is untouched and
       stays backend-agnostic (kernel, layer 4, never reads a board's UI choice).
       Non-fatal, like every other UI start in this function: a failed port
       means a blank panel while the clock, Wi-Fi and the portal keep running.
       The CR #3 rollback gate below stays on svc_http alone. */
    esp_err_t lvgl_err = lvgl_port_start();
    if (lvgl_err != ESP_OK) {
        ESP_LOGE(TAG, "lvgl_port_start failed: %s -- no UI frames, services continue",
                 esp_err_to_name(lvgl_err));
    }
#else
    ui_producer_start();
#endif

    /* svc_time subscribes to EVENT_NETWORK_CONNECTED, so it has to be up
       before svc_network can publish one. Non-fatal: without a network (or
       without an RTC) the clock still runs, it just is not NTP-synced. */
    esp_err_t time_err = svc_time_start();
    if (time_err != ESP_OK) {
        ESP_LOGW(TAG, "svc_time_start failed: %s -- continuing without NTP",
                 esp_err_to_name(time_err));
    }

    /* svc_prayer_engine_service reads svc_config and svc_time, so it
       must start AFTER svc_time_start(). Its initial calculation will
       succeed if svc_time already has a valid time (RTC present).
       Otherwise it starts in "not valid" state and warms up on the
       first EVENT_TIME_UPDATE (successful NTP sync).
       Non-fatal on failure. */
    /* Initialise timetable BEFORE the prayer service starts, so the first
       recalculation can use the file if present. */
    {
        esp_err_t tt_err = svc_timetable_init();
        if (tt_err != ESP_OK) {
            ESP_LOGI(TAG, "svc_timetable_init: %s (will regenerate)",
                     esp_err_to_name(tt_err));
        }
    }

    esp_err_t prayer_err = svc_prayer_engine_service_start();
    if (prayer_err != ESP_OK) {
        ESP_LOGW(TAG, "svc_prayer_engine_service_start failed: %s",
                 esp_err_to_name(prayer_err));
    }

    /* Night lamp automation (svc_led, layer 5). Started after svc_config,
       svc_time and svc_prayer_engine_service, because its AUTO window is built
       from their snapshots (Maghrib -> sunrise, falling back to 18:00-06:00).
       Non-blocking and non-fatal exactly like svc_touch: it claims no
       peripheral until the lamp is actually lit, the factory default mode is
       OFF (so a fresh board transmits no frame at all), and a missing VEML7700
       or a dead RMT channel only leaves the lamp dark. Not part of the CR #3
       rollback gate below, which stays on svc_http alone. */
    esp_err_t led_err = svc_led_start();
    if (led_err != ESP_OK) {
        ESP_LOGW(TAG, "svc_led_start failed: %s -- continuing without the night lamp",
                 esp_err_to_name(led_err));
    }

    /* svc_network is non-fatal: no AP reachable still leaves the clock
       running off the RTC. Errors surface via EVENT_NETWORK_ERROR. */
    esp_err_t net_err = svc_network_start();
    
    if (net_err != ESP_OK) {
        ESP_LOGW(TAG, "svc_network_start failed: %s -- continuing without WiFi",
                 esp_err_to_name(net_err));
    }

    /* Start HTTP server (PR 4.1 - Backend APIs only) */
    esp_err_t http_err = svc_http_start();
    if (http_err != ESP_OK) {
        ESP_LOGW(TAG, "svc_http_start failed: %s", esp_err_to_name(http_err));
    }

    /* Adhan playback (svc_audio v1). Started on svc_http_start()'s SUCCESS
       path and BEFORE svc_scheduler_init(), so the very first
       EVENT_PRAYER_TIME_REACHED already has a subscriber (the same ordering
       argument as svc_time -> svc_network). Non-fatal, exactly like
       svc_scheduler_start(): a missing asset or a dead amp must never stop
       the clock. No rollback gate here -- the CR #3 gate below stays on
       http_err alone, because every other service degrades gracefully and
       this one has no recovery role. */
    if (http_err == ESP_OK) {
        esp_err_t audio_err = svc_audio_start();
        if (audio_err != ESP_OK) {
            ESP_LOGW(TAG, "svc_audio_start failed: %s -- no adhan playback",
                     esp_err_to_name(audio_err));
        }
    }

    /* Prayer scheduler (PR 5.6). Runs after the prayer service so the first
       get_times() has a chance to succeed; it is non-fatal either way --
       until location and a trusted time exist the state stays empty and the
       1 Hz poll fills it in later. init() marks the prayers that already
       passed today, so a mid-day boot does not replay them. */
    esp_err_t sched_err = svc_scheduler_init();
    if (sched_err != ESP_OK) {
        ESP_LOGW(TAG, "svc_scheduler_init failed: %s", esp_err_to_name(sched_err));
    }
    sched_err = svc_scheduler_start();
    if (sched_err != ESP_OK) {
        ESP_LOGW(TAG, "svc_scheduler_start failed: %s", esp_err_to_name(sched_err));
    }

    /* Touch input (svc_touch, layer 5). Started last because svc_touch_init()
       blocks ~310 ms for the FT6336U reset, so it must not sit between the
       event bus coming up and the services that need it. Its only consumer is
       ui_producer's tap handler, which registers its EVENT_TOUCH_INPUT
       subscription in ui_producer_start() at step 5 -- long before this point,
       so no event of the first presses can be missed. (On the rig, where LVGL
       holds the step-5 slot instead, no one subscribes yet: svc_touch still
       polls and publishes, the events are simply consumed by nobody until a
       later phase gives the LVGL UI a touch consumer.) Non-fatal in both
       directions -- a controller that does not ACK means no touch input, and
       the clock is unaffected; that is why it is not part of the CR #3 gate
       below (which stays on svc_http alone). */
    esp_err_t touch_err = svc_touch_init();
    if (touch_err != ESP_OK) {
        ESP_LOGW(TAG, "svc_touch_init failed: %s -- continuing without touch",
                 esp_err_to_name(touch_err));
    } else {
        touch_err = svc_touch_start();
        if (touch_err != ESP_OK) {
            ESP_LOGW(TAG, "svc_touch_start failed: %s -- continuing without touch",
                     esp_err_to_name(touch_err));
        }
    }

    ESP_LOGI(TAG, "ChronoLink initialized successfully");

#ifdef CONFIG_AUDIO_TEST_ENABLE
    /* Audio test - runs after system is fully initialized */
    ESP_LOGI(TAG, "Audio test enabled - initializing...");
    
    esp_err_t err = audio_test_init();
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Audio test initialized successfully ✅");
        
        /* The boot chime: ONE 440 Hz / 1 s tone at half the configured adhan
           volume, restored as soon as the tone ends. The three 880 Hz beeps
           that used to follow it were bring-up scaffolding and are gone
           (2026-12-28); this is the only sound a boot makes.

           The bracket lives here, not in audio_test.c: the reference level is
           an application fact (svc_config's adhan_volume -- the number the
           operator set, and the same one svc_audio samples at step 6b of every
           playback), and this file is what already holds svc_config. audio_test
           stays a bench harness: it plays the tone it is handed, at whatever
           volume the output is at.

           It is NOT the HAL's bring-up level (80 % on the rig's ES8311,
           100 % on the V4 MAX98357A): that one is per-board and has NO getter
           (HAL_Audio_SetVolume() is write-only -- hal_audio.h), so "half of
           what is playing now" is not a fact this file can read. Halving the
           percentage is what was asked for; the codec's curve is linear in dB
           (0 % = -50 dB, 100 % = 0 dB + the hw_gain term), so half the number
           sits ~25 dB below the configured level -- much quieter than "half as
           loud". At adhan_volume 0 the chime is silent (0 % is the codec's mute
           on the rig) and the restore puts 0 back: an operator who muted the
           device is not surprised by a boot tone.

           audio_set_volume() is the HIL verb (audio_api.h): on the rig it is
           HAL_Audio_SetVolume() -> esp_codec_dev_set_out_vol() on the output
           audio_test_init() has just opened, which is the order that codec
           needs; on the V4 MAX98357A it is state only. That is why this sits
           inside the audio_test_init() success branch: a set before
           audio_output_start() is refused by the HAL, and both return codes are
           checked rather than assumed.

           The restore runs whatever the tone did: a failed audio_play_pcm()
           must not leave the output at the chime level. It is belt-and-braces
           for the adhan (svc_audio sets the volume at every playback), but "the
           boot path leaves the volume where it found it" is an invariant worth
           keeping here instead of relying on another file's habits. */
        svc_config_t boot_cfg;
        esp_err_t cfg_err = svc_config_get(&boot_cfg);
        if (cfg_err == ESP_OK) {
            const uint8_t level = (boot_cfg.adhan_volume > 100) ? 100 : boot_cfg.adhan_volume;
            const uint8_t chime = (uint8_t)(level / 2u);

            ESP_LOGI(TAG, "Boot chime: volume %u %% -> %u %% (half the configured adhan_volume)",
                     (unsigned)level, (unsigned)chime);
            if (!audio_set_volume(chime)) {
                ESP_LOGW(TAG, "Boot chime: audio_set_volume(%u) refused -- this board has no "
                              "volume path; the HAL refuses the write too",
                         (unsigned)chime);
            }

            err = audio_test_play_tone(440, 1000);

            if (audio_set_volume(level)) {
                ESP_LOGI(TAG, "Boot chime: volume restored to %u %%", (unsigned)level);
            } else {
                ESP_LOGE(TAG, "Boot chime: restore audio_set_volume(%u) refused -- the output "
                              "is left at %u %% (svc_audio re-sets it at every playback)",
                         (unsigned)level, (unsigned)chime);
            }
        } else {
            /* Cannot happen this late: svc_config_start() is boot step 3 and
               this runs after step 15. No level is invented and nothing is
               restored -- the tone plays at the HAL's bring-up level. */
            ESP_LOGW(TAG, "Boot chime: svc_config_get() failed (%s) -- playing at the HAL's "
                          "bring-up level, volume untouched",
                     esp_err_to_name(cfg_err));
            err = audio_test_play_tone(440, 1000);
        }

        if (err == ESP_OK) {
            ESP_LOGI(TAG, "Chime played successfully ✅");
        } else {
            ESP_LOGE(TAG, "Failed to play chime: %s", esp_err_to_name(err));
        }
        
    } else {
        ESP_LOGE(TAG, "Audio test initialization failed: %s", esp_err_to_name(err));
    }

    /* Bench console, AFTER the boot chime so the REPL prompt is the last thing
       on the console instead of being buried under it. Commands only:
       play_adhan / play_fajr call svc_audio_play_asset(); they change nothing
       about the chime above. Non-fatal -- a missing REPL leaves every service
       running (it is a bench tool, not a service). */
    esp_err_t console_err = audio_test_console_start();
    if (console_err != ESP_OK) {
        ESP_LOGE(TAG, "Bench console unavailable: %s", esp_err_to_name(console_err));
    }
#endif

    /* #129 (R2): mark the OTA image valid only after every service has
       started. Previously this ran at the end of boot_manager_init(),
       before any of the services above were up -- a bad OTA image that
       crashed in svc_config / svc_time / svc_network / svc_http /
       svc_scheduler was already marked valid, so rollback could not
       catch it. The mark-valid call was moved here from boot_manager.c.
       A "stable-run check" (delay N seconds before marking valid) is
       deliberately not added here; see PR #129 description. */
    {
        /* CR #3: #129 (R2) gates on "all services started", which is too
           weak — svc_time, svc_network, svc_scheduler failures are all
           documented non-fatal (the clock still runs, adhans are just
           skipped, offline behaviour degrades gracefully). But svc_http
           failure means no recovery path: no config UI, no OTA endpoint,
           no reboot endpoint. That is a genuinely bad image and the
           bootloader should revert on next reset. Gate mark-valid on
           http_err specifically; leave the other services non-fatal. */
        if (http_err != ESP_OK) {
            ESP_LOGE(TAG, "svc_http_start failed (%s) - NOT marking image valid, "
                          "requesting rollback", esp_err_to_name(http_err));
            esp_err_t rb_err = esp_ota_mark_app_invalid_rollback_and_reboot();
            /* If not in OTA-verify state (fresh flash, or image already
               valid), the call returns an error and does NOT reboot —
               fall through to a safe loop. */
            ESP_LOGE(TAG, "esp_ota_mark_app_invalid_rollback_and_reboot returned %s",
                     esp_err_to_name(rb_err));
            while (1) {
                vTaskDelay(pdMS_TO_TICKS(1000));
            }
        }

        esp_err_t ota_err = esp_ota_mark_app_valid_cancel_rollback();
        if (ota_err == ESP_OK) {
            ESP_LOGI(TAG, "OTA image marked valid (rollback cancelled)");
        } else if (ota_err == ESP_ERR_OTA_ROLLBACK_INVALID_STATE) {
            ESP_LOGD(TAG, "OTA mark-valid skipped (already valid or not OTA'd)");
        } else {
            ESP_LOGW(TAG, "esp_ota_mark_app_valid_cancel_rollback failed: %s",
                     esp_err_to_name(ota_err));
        }
    }

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}