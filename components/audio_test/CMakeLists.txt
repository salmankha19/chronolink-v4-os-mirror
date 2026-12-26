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
)
