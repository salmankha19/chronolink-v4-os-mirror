idf_component_register(
    SRCS
        "src/svc_http.c"
        "src/index_html.c"
    INCLUDE_DIRS "include"
    REQUIRES
        esp_http_server
        svc_config
        svc_network
        svc_prayer_engine_service
        svc_timetable
        svc_time
        # Night lamp: POST /api/config writes mode/colour/brightness/cycle
        # through svc_led_set_*(), so a web write and a panel tap share one
        # path. Same-layer on purpose -- svc_http is the HTTP facade over the
        # services, exactly like svc_time and svc_prayer_engine_service above.
        # No cycle: svc_led requires svc_config, svc_time and
        # svc_prayer_engine_service, none of which require svc_http.
        svc_led
        # LCD backlight: POST /api/config writes `backlight_percent` through
        # svc_backlight_set_percent(), which applies the LEDC duty and persists
        # it in one call, so a web save dims the panel inside the request. Same
        # layer argument as svc_led above; no cycle (svc_backlight requires
        # hil + svc_config only).
        svc_backlight
        # event_bus is unconditional even though only the /debug/audio hook
        # (CHRONOLINK_TEST_HOOKS) publishes an event: the linkage must not
        # depend on a build flag, the handler itself does. Same rule as
        # svc_time above.
        event_bus
        # HIL: POST /debug/panel (CHRONOLINK_TEST_HOOKS only) pauses the panel
        # through the HIL adapter and calls display_get_width/height(). The
        # adapter is an empty translation unit in production (its guard is the
        # same macro as the handler's), so the dependency costs nothing there.
        hil
        nvs_flash
        app_update
        log
        freertos
)
