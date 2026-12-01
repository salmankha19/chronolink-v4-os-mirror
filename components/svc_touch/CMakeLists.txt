# components/svc_touch/CMakeLists.txt
#
# Layer 5 (service). Consumes the HIL (`touch_api.h`) and the kernel event bus;
# it includes no HAL header and no ESP-IDF driver header, so the shared I2C0
# bus stays invisible above the HIL.
#
# svc_config is here for the panel orientation (touch_rotation / touch_mirror_x /
# touch_mirror_y): svc_touch publishes display-space coordinates, so it has to
# read the same settings /api/config writes. Same layer, downward only --
# svc_config requires neither svc_touch nor the event bus, so there is no cycle.
idf_component_register(
    SRCS
        "src/svc_touch.c"
    INCLUDE_DIRS "include"
    REQUIRES
        hil
        svc_config
        event_bus
        log
        freertos
)
