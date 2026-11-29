# components/svc_touch/CMakeLists.txt
#
# Layer 5 (service). Consumes the HIL (`touch_api.h`) and the kernel event bus;
# it includes no HAL header and no ESP-IDF driver header, so the shared I2C0
# bus stays invisible above the HIL.
idf_component_register(
    SRCS
        "src/svc_touch.c"
    INCLUDE_DIRS "include"
    REQUIRES
        hil
        event_bus
        log
        freertos
)
