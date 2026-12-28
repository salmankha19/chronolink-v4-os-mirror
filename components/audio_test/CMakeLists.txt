# audio_test.c is only compiled when the Kconfig symbol is set.
# Without this gate, the file compiles but every entry point is
# unused, producing -Wunused-function warnings on every build.

set(AUDIO_TEST_SRCS "")
if(CONFIG_AUDIO_TEST_ENABLE)
    set(AUDIO_TEST_SRCS "src/audio_test.c")
endif()

idf_component_register(
    SRCS ${AUDIO_TEST_SRCS}
    INCLUDE_DIRS "include"
    REQUIRES
        freertos
        esp_common
        log
        chronolink_hal
        hil
        # svc_audio: the bench console commands (play_adhan / play_fajr) call
        # svc_audio_play_asset(), the service's trigger seam -- the harness
        # must not drive the audio lifecycle itself (design section 5-I2).
        svc_audio
        # console: esp_console + the USB-Serial-JTAG REPL the commands are
        # registered on (CONFIG_AUDIO_TEST_ENABLE builds only).
        console
        # svc_network: the `wifi_set <ssid> <pass>` bench command stores the
        # credentials through svc_network_set_credentials() and reboots. The
        # bench bypass for the whole OOBE/AP/QR path -- the console never
        # reconnects WiFi itself; the reboot applies what was stored.
        svc_network
        # svc_http: the `api_token` bench command reads the X-Chronolink-Auth
        # token back through svc_http_get_api_token() (read-only accessor) so an
        # operator can paste it into the web UI without dumping NVS. Rig-only,
        # like the rest of this file: no cycle, svc_http requires nothing from
        # audio_test and audio_test requires nothing svc_http requires except
        # svc_network, which is already listed above.
        svc_http
        # heap: the `heap` bench command reads the current heap state through
        # heap_caps_get_free_size() / heap_caps_get_largest_free_block()
        # (esp_heap_caps.h) -- free + largest free block per capability, plus
        # esp_get_minimum_free_heap_size(). `heap` is one of the IDF common
        # requirements (tools/cmake/build.cmake requires_common), so this
        # entry documents the dependency rather than changing it; `log` and
        # `freertos` above are listed for the same reason.
        heap
        # esp_wifi: the `wifi_bw <20|40>` bench command switches the STA
        # channel width at runtime through esp_wifi_set_bandwidth() and reads
        # it back with esp_wifi_get_bandwidth() (esp_wifi.h). Not a common
        # requirement -- the include path only exists because a component has
        # it in REQUIRES. The call is on WIFI_IF_STA only; it touches no NVS,
        # sdkconfig or Kconfig, and `wifi_bw` is only reachable from the bench
        # REPL (this component is compiled on the rig only).
        esp_wifi
)
