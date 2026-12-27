# Gzip form of the setup page (fix/web-throughput-gzip).
#
# www/index.html is the single source of truth: scripts/embed_html.py made the
# committed raw array (src/index_html.c), and tools/gzip_index.py makes the
# gzip array (index_html_gz.c) at CMake CONFIGURE time into this component's
# build directory, so it is never committed and cannot go stale against the raw
# page. The script is stdlib-only and deterministic (level 9, mtime=0, and a
# decompress round-trip check), so an unchanged page regenerates the same bytes
# and the ninja cache stays warm. The generated .c is listed in SRCS, so it is
# compiled with the rest of the component.
#
# CONFIGURE time, not add_custom_command -- two reasons, both seen on this
# build:
#  1. ESP-IDF also includes this file in SCRIPT mode
#     (tools/cmake/scripts/component_get_requirements.cmake, with
#     CMAKE_BUILD_EARLY_EXPANSION set) to collect REQUIRES. add_custom_command
#     is not scriptable there: "add_custom_command command is not scriptable".
#  2. Component SRCS are made absolute by component.cmake, but CMake's Ninja
#     generator writes a custom command OUTPUT under the build tree as a path
#     relative to the build root. Ninja then holds two nodes for one file and
#     the object rule has no rule for its source: "index_html_gz.c not found".
# CONFIGURE_DEPENDS on the glob re-runs CMake -- and therefore re-gzips -- when
# the page or the script changes, so the array cannot silently go stale.
#
# ${python} is the IDF build interpreter (PlatformIO passes -DPYTHON=<penv>),
# never the obsolete system-python PlatformIO core.
set(SVC_HTTP_SRCS
    "src/svc_http.c"
    "src/index_html.c")

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    set(IDX_HTML      "${CMAKE_CURRENT_SOURCE_DIR}/www/index.html")
    set(IDX_GZ_SCRIPT "${CMAKE_SOURCE_DIR}/tools/gzip_index.py")
    set(IDX_GZ_SRC    "${CMAKE_CURRENT_BINARY_DIR}/index_html_gz.c")

    file(GLOB _svc_http_page_watch CONFIGURE_DEPENDS
         "${IDX_HTML}" "${IDX_GZ_SCRIPT}")

    idf_build_get_property(python PYTHON)
    execute_process(
        COMMAND "${python}" "${IDX_GZ_SCRIPT}"
                --in "${IDX_HTML}" --out "${IDX_GZ_SRC}"
        RESULT_VARIABLE _rc)
    if(NOT _rc EQUAL 0)
        message(FATAL_ERROR
            "tools/gzip_index.py failed (${_rc}); svc_http needs the gzip page")
    endif()

    list(APPEND SVC_HTTP_SRCS "${IDX_GZ_SRC}")
endif()

idf_component_register(
    SRCS ${SVC_HTTP_SRCS}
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
        # heap: get_html_handler() reads the internal / internal-DMA heap
        # before and after the body send (heap_caps_get_free_size() /
        # heap_caps_get_largest_free_block(), esp_heap_caps.h) -- the two
        # `html start` / `html end` throughput-diagnostic lines. `heap` is an
        # IDF common requirement (tools/cmake/build.cmake requires_common), so
        # this entry documents the dependency like `log` and `freertos` above.
        heap
)
