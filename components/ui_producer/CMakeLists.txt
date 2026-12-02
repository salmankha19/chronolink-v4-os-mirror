# components/ui_producer/CMakeLists.txt
#
# Layer 6 (application). The single frame producer: it reads services and
# submits declarative frames, and it calls no HAL function directly.
#
# `hil` is here for one reason only: svc_touch.h re-exports touch_api.h so a
# consumer can switch on payload.event without a second copy of the event codes
# (HIL_TOUCH_EVENT_DOWN). No hil_touch_* call is made from this file.
#
# `svc_backlight` joined in Slice 2c: the control page shows the panel's AUTO
# state and live percent and toggles the mode through svc_backlight_set_auto().
idf_component_register(
    SRCS "src/ui_producer.c"
    INCLUDE_DIRS "include"
    REQUIRES freertos svc_time display_manager font svc_network svc_prayer_engine_service
             event_bus svc_led svc_backlight svc_touch hil
)
