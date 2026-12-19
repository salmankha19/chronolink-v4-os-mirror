# components/ui_lvgl/CMakeLists.txt
#
# App-band LVGL v8 owner (layer 6, LVGL_MIGRATION_PLAN.md P1/P2). Two sources:
# lvgl_port.c (the port: task, draw strips, display driver, tick) and
# ui_prayer_face.c (the product face, P2a). Each has its whole body under the
# board guard `#if defined(PDL_UI_BACKEND_LVGL) && (PDL_UI_BACKEND_LVGL)` (set
# only in pdl_pins_es3c40p.h), so on V4 both are empty translation units,
# lvgl_port_start() is never called, nothing references either object and the
# link pulls no member of the LVGL archive -- no LVGL code enters the V4 image.
# (Measured in Phase 2a: the V4 image still moved by +1,824 B flash / -16 B RAM
# against the previous measurement, because the extra REQUIRES entries below
# reorder archives in the link line. That is link order, not code from this
# component: `nm firmware.elf` has no lv_* and no dm_refuse symbol. See
# docs/STATUS.md "Phase 2a change".) That empty-TU trick is the board switch;
# nothing here is conditional.
#
# svc_prayer_engine_service is a REQUIRES entry (P2a) for the payload type the
# face's write-through takes (svc_prayer_engine_times_t), svc_config for the
# SVC_CONFIG_PRAYER_* order the five cards are laid out in, and svc_time for the
# clock the task reads (svc_time_get_epoch): app band calls services downward,
# the direction the layer order allows. All three are include paths only on V4,
# where both objects are empty and nothing links against them.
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
# delta from this change has to be explained the same way Phase 2a's was
# (docs/STATUS.md "Phase 2a change").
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
    SRCS "src/lvgl_port.c" "src/ui_prayer_face.c"
    INCLUDE_DIRS "include"
    REQUIRES
        chronolink_hal
        esp_common
        esp_hw_support
        esp_system
        esp_timer
        event_bus
        freertos
        heap
        hil
        log
        svc_config
        svc_prayer_engine_service
        svc_time
)
