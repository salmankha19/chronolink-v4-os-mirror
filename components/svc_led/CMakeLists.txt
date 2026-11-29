# components/svc_led/CMakeLists.txt
#
# Layer 5 (service). Night-lamp automation: OFF / MANUAL / AUTO, the user
# colour, the slow palette cycle and the 0-100 % brightness scale, in one
# low-priority task.
#
# Consumes the HIL (`led_api.h` for the WS2812B strip, `sensor_api.h` for lux),
# the kernel event bus, and the prayer/time/config services. It includes no HAL
# header and no ESP-IDF driver header, so the RMT channel and the shared I2C bus
# stay invisible above the HIL.
idf_component_register(
    SRCS
        "src/svc_led.c"
    INCLUDE_DIRS "include"
    REQUIRES
        hil
        event_bus
        svc_config
        svc_time
        svc_prayer_engine_service
        log
        freertos
)
