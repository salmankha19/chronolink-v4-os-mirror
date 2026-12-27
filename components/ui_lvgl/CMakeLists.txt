# components/ui_lvgl/CMakeLists.txt
#
# App-band LVGL v8 owner (layer 6, LVGL_MIGRATION_PLAN.md P1/P2). Four sources:
# lvgl_port.c (the port: task, draw strips, display driver, tick, the OOBE setup
# screen and the touch feed), ui_prayer_face.c (the product face,
# P2a/P2b/P2c-1/P2c-2), ui_face_mode.c (Phase 2c-1: the boot-time NVS read of the
# face layout and the pure ui_face_cmd() dispatcher -- no LVGL call, no
# transport) and ui_menu.c (the touch menu overlay and its Device Info page,
# 2026-12-26). Each has its whole body under the
# board guard `#if defined(PDL_UI_BACKEND_LVGL) && (PDL_UI_BACKEND_LVGL)` (set
# only in pdl_pins_es3c40p.h), so on V4 all four are empty translation units,
# lvgl_port_start() is never called, nothing references any of the objects and
# the link pulls no member of the LVGL archive -- no LVGL code enters the V4 image.
# (Measured in Phase 2a: the V4 image still moved by +1,824 B flash / -16 B RAM
# against the previous measurement, because the extra REQUIRES entries below
# reorder archives in the link line. That is link order, not code from this
# component: `nm firmware.elf` has no lv_* and no dm_refuse symbol. See
# docs/STATUS.md "Phase 2a change" -- a historical measurement: the V4 gate was
# reformed 2026-12-19, so the hard invariant is `nm` EMPTY for
# '\blv_|dm_refuse|ui_prayer_face|ui_face_' and the byte figure is a band
# (centre 1,324,249 / 61,020, +/-2 KB / +/-64 B); docs/STATUS.md "V4 gate --
# reformed 2026-12-19".) That empty-TU trick is the board switch;
# nothing here is conditional.
#
# svc_prayer_engine_service is a REQUIRES entry (P2a) for the payload type the
# face's write-through takes (svc_prayer_engine_times_t), svc_config for the
# SVC_CONFIG_PRAYER_* order the five cards are laid out in, and svc_time for the
# clock the task reads (svc_time_get_epoch): app band calls services downward,
# the direction the layer order allows. All three are include paths only on V4,
# where all three objects are empty and nothing links against them.
#
# `hil` is here for the same reason ui_producer lists it: svc_time.h includes
# rtc_api.h, so the include path has to be in this component's set. P2b also
# reads the sensor chips through it (`sensor_api.h`: sensor_get_temperature /
# _humidity), which is the layer order's own direction -- app calls HIL, the
# adapter that already wraps HAL_Sensors_Read(). No HAL header is included.
#
# `event_bus` is P2b: lvgl_port_start() registers ONE subscriber rule
# (EVENT_PRAYER_TIMES_UPDATED -> a queue this component owns, drained on
# lvgl_task). That rule raises the boot subscription budget in event_bus.h by
# one (10 -> 11, headroom 6 -> 5, capacity unchanged at 16), which is a
# compile-time constant only -- the V4 binary is not meant to move. Adding a
# REQUIRES entry DOES reorder the archives on the V4 link line, so any V4 byte
# delta from this change is attributed the way Phase 2a's was (docs/STATUS.md
# "Phase 2a change"); under the reformed V4 gate (2026-12-19) that delta is a
# band, not an exact pair -- the hard invariant is `nm` empty for the four
# prefixes, docs/STATUS.md "V4 gate -- reformed 2026-12-19".
#
# `nvs_flash` is Phase 2c-1 and the only REQUIRES entry that change adds:
# ui_face_mode.c reads and writes the face layout as NVS "ui_lvgl"/"face"
# (ui_face_mode.h) and is the only file in this component that names NVS. NVS
# is initialised by boot_manager_init() long before lvgl_port_start(), so
# nothing here initialises it and the dependency is the API header only. No
# console, line-reading or transport component is listed: ui_face_cmd() is a
# pure dispatcher with no caller in this release (docs/DEFERRED_WORK.md,
# "face-selection transport deferred"). Like the entries above it, it reorders
# the archives on the V4 link line at most -- all three objects are empty there.
#
# `svc_led` is Phase 2c-2 and the only REQUIRES entry that change adds:
# lvgl_port.c's 1 s indicator poll reads the night-lamp state with
# svc_led_get_state() on the LVGL task (core 1), the same downward app-band ->
# service call the clock and the prayer snapshot already make. The speaker
# indicator needs no new entry: its state is svc_config's `adhan_mode`, and
# svc_config is already listed above. svc_led.h includes svc_config.h, so the
# include path is the header only. Again this reorders the V4 link line at most
# -- all three objects are empty on V4 and `nm` stays empty for the four gate
# prefixes; the V4 byte band (STATUS.md "V4 gate -- reformed 2026-12-19")
# covers whatever link-order move it causes.
#
# ui_menu.c's night-lamp row (2026-12-26, same branch as the touch menu) also
# calls svc_led_set_mode() -- the setter that persists through svc_config and
# wakes svc_led's task -- and no entry was added for it: the header and its
# include path are already here for lvgl_port.c's indicator poll. Nothing in
# this list changed for that row.
#
# `svc_network` is the OOBE setup screen (2026-12-26, branch
# feat/oobe-wifi-qr-screen): lvgl_port.c reads the provisioning AP identity
# (svc_network_is_ap_mode / svc_network_get_ap_ssid / _get_ap_passphrase) on
# the LVGL task and draws it as a QR plus two plain-text lines. App band ->
# service, the downward direction the layer order allows, the same shape as the
# svc_time / svc_config / svc_led reads above. Header only on V4, where all
# three objects are empty: this entry reorders the V4 link line at most (`nm`
# stays empty for the four gate prefixes; the byte band covers the move --
# docs/STATUS.md "V4 gate -- reformed 2026-12-19").
#
# `svc_touch` is the touch menu (2026-12-26, branch
# feat/touch-menu-device-info): lvgl_port.c includes svc_touch.h for
# touch_event_payload_t (the 6-byte payload of EVENT_TOUCH_INPUT it copies out
# of its subscriber queue) -- header only, no service call: svc_touch.h
# re-exports touch_api.h, which is why `hil` was already here. The bus rule
# itself is a kernel call (event_bus_subscribe), not a svc_touch one.
#
# `svc_backlight`, `svc_audio`, `svc_http`, `esp_app_format` are the same
# change's other entries, one per consumer in ui_menu.c: the backlight and the
# adhan-volume/mode setters are the overlay's controls (svc_config was already
# listed), Test adhan is svc_audio_play_asset(), the Device Info page reads the
# token through svc_http_get_api_token() and the firmware string through
# esp_app_get_description() (IDF's app descriptor -- the same source
# esp_ota_get_partition_description() answers from, so there is no second
# version constant). All four are app band -> service / platform, the downward
# direction the layer order allows, and all four are include paths only on V4,
# where every object here is empty: they reorder the V4 link line at most (`nm`
# stays empty for the four gate prefixes and for `ui_menu`; the byte band covers
# the move).
#
# The managed dependency is declared in idf_component.yml beside this file
# (lvgl/lvgl ~8.3, unconditional). It is NOT switched per board: no -D BOARD_*
# build flag reaches CMake's configure step on either PlatformIO env, so a
# `rules:` block in the manifest would have nothing to key on, and a second
# board knob beside the header would be a second source for one fact
# (docs/CONFIGURATION_RULES.md section 1).
#
# Kconfig never appears in this file: LVGL reads CONFIG_LV_* through the
# component manager's lv_conf_kconfig.h (LV_CONF_SKIP=y, no lv_conf.h in the
# tree) and the facts lvgl_port.c's correctness rests on are enforced by its own
# compile-time gates, not by a CMake define (section 5).

idf_component_register(
    SRCS "src/lvgl_port.c" "src/ui_prayer_face.c" "src/ui_face_mode.c" "src/ui_menu.c"
    INCLUDE_DIRS "include"
    REQUIRES
        chronolink_hal
        esp_app_format
        esp_common
        esp_hw_support
        esp_system
        esp_timer
        event_bus
        freertos
        heap
        hil
        log
        nvs_flash
        svc_audio
        svc_backlight
        svc_config
        svc_http
        svc_led
        svc_network
        svc_prayer_engine_service
        svc_time
        svc_touch
)
