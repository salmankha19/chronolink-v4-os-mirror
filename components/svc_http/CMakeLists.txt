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
        # event_bus is unconditional even though only the /debug/audio hook
        # (CHRONOLINK_TEST_HOOKS) publishes an event: the linkage must not
        # depend on a build flag, the handler itself does. Same rule as
        # svc_time above.
        event_bus
        nvs_flash
        app_update
        log
        freertos
)
