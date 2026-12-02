# components/svc_backlight/CMakeLists.txt
#
# Layer 5 (service). LCD backlight level: it owns the one decision "how bright
# is the panel" and translates it into one HIL call.
#
# Consumes the HIL (`backlight_api.h`) and `svc_config` (the persisted
# `backlight_percent`). It includes no HAL header and no ESP-IDF driver header,
# so the LEDC timer/channel, the pin and the duty arithmetic stay below it.
#
# No event_bus: this service publishes nothing and subscribes to nothing. A
# level change is applied synchronously at the caller's call site, which is
# what makes "save the form, the panel dims" true without a task and without a
# poll interval.
idf_component_register(
    SRCS
        "src/svc_backlight.c"
    INCLUDE_DIRS "include"
    REQUIRES
        hil
        svc_config
        log
)
