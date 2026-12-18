# components/ui_lvgl/CMakeLists.txt
#
# App-band LVGL v8 owner (layer 6, LVGL_MIGRATION_PLAN.md P1). One source file:
# lvgl_port.c, whose whole body sits under the board guard
# `#if defined(PDL_UI_BACKEND_LVGL) && (PDL_UI_BACKEND_LVGL)` (set only in
# pdl_pins_es3c40p.h). On V4 it is an empty translation unit, lvgl_port_start()
# is never called, so no member of the LVGL archive is referenced and the link
# pulls none of it in -- the V4 image does not move. That empty-TU trick is the
# board switch; nothing here is conditional.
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
# tree) and the three facts lvgl_port.c's correctness rests on are enforced by
# its own compile-time gates, not by a CMake define (section 5).

idf_component_register(
    SRCS "src/lvgl_port.c"
    INCLUDE_DIRS "include"
    REQUIRES
        chronolink_hal
        esp_common
        esp_hw_support
        esp_system
        esp_timer
        freertos
        heap
        log
)
