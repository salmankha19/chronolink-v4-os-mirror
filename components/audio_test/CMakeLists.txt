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
)
