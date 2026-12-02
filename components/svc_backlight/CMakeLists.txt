# components/svc_backlight/CMakeLists.txt
#
# Layer 5 (service). LCD backlight level: it owns the one decision "how bright
# is the panel" and translates it into one HIL call.
#
# Consumes the HIL (`backlight_api.h`, and `sensor_api.h` for AUTO mode) and
# `svc_config` (the persisted `backlight_percent` / `auto_brightness`). It
# includes no HAL header and no ESP-IDF driver header, so the LEDC timer/channel,
# the pin, the duty arithmetic and the I2C transaction stay below it.
#
# FREERTOS is required for the one AUTO task (5 s lux sample, slew-limited ramp):
# `freertos` is a real IDF component, so it is a REQUIRES entry, not an implicit
# include.
#
# No event_bus: this service publishes nothing and subscribes to nothing. A
# manual level change is applied synchronously at the caller's call site, which is
# what makes "save the form, the panel dims" true without a task and without a
# poll interval; AUTO is the one thing that needs a task, and it only runs
# because the user asked for it.
idf_component_register(
    SRCS
        "src/svc_backlight.c"
    INCLUDE_DIRS "include"
    REQUIRES
        hil
        svc_config
        freertos
        log
)
