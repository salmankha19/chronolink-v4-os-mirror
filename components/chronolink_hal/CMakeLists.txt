# components/chronolink_hal/CMakeLists.txt

# Base source list
set(CHRONOLINK_HAL_SRCS
    "${CMAKE_CURRENT_LIST_DIR}/src/hal_init.c"
    "${CMAKE_CURRENT_LIST_DIR}/src/hal_gpio_esp32.c"
    "${CMAKE_CURRENT_LIST_DIR}/src/hal_gpio_safe.c"
    "${CMAKE_CURRENT_LIST_DIR}/src/hal_i2c_esp32.c"
    "${CMAKE_CURRENT_LIST_DIR}/src/hal_spi_esp32.c"
    "${CMAKE_CURRENT_LIST_DIR}/src/hal_rtc_ds3231m.c"
    "${CMAKE_CURRENT_LIST_DIR}/src/hal_display.c"
    "${CMAKE_CURRENT_LIST_DIR}/src/hal_gfx.c"
    "${CMAKE_CURRENT_LIST_DIR}/src/hal_sensors.c"
    "${CMAKE_CURRENT_LIST_DIR}/src/hal_sensor_bme280.c"
    "${CMAKE_CURRENT_LIST_DIR}/src/hal_sensor_sht4x.c"
    "${CMAKE_CURRENT_LIST_DIR}/src/hal_sensor_veml7700.c"
    "${CMAKE_CURRENT_LIST_DIR}/src/hal_touch_ft6336u.c"
    "${CMAKE_CURRENT_LIST_DIR}/src/hal_backlight.c"
    "${CMAKE_CURRENT_LIST_DIR}/src/hal_audio_i2s.c"
    "${CMAKE_CURRENT_LIST_DIR}/src/hal_audio_selector.c"
    "${CMAKE_CURRENT_LIST_DIR}/src/hal_audio_max98357a.c"
    "${CMAKE_CURRENT_LIST_DIR}/src/hal_audio_es8311.c"
    "${CMAKE_CURRENT_LIST_DIR}/src/hal_ws2812b.c"
    "${CMAKE_CURRENT_LIST_DIR}/src/pdl_board_esp32.c"
)

# Conditionally add display backend sources based on Kconfig
if(CONFIG_CHRONOLINK_HAL_DISPLAY_BACKEND_ST7796S)
    list(APPEND CHRONOLINK_HAL_SRCS "src/hal_display_st7796s.c")
endif()

if(CONFIG_CHRONOLINK_HAL_DISPLAY_BACKEND_MAX7219)
    list(APPEND CHRONOLINK_HAL_SRCS "src/hal_display_max7219.c")
endif()

if(CONFIG_CHRONOLINK_HAL_DISPLAY_BACKEND_REMOTE)
    list(APPEND CHRONOLINK_HAL_SRCS "src/hal_display_remote.c")
endif()

# Append mock only when enabled in menuconfig
if(CONFIG_CHRONOLINK_USE_MOCK_DISPLAY)
    list(APPEND CHRONOLINK_HAL_SRCS "src/hal_display_mock.c")
endif()

idf_component_register(
    SRCS
        ${CHRONOLINK_HAL_SRCS}
    INCLUDE_DIRS "include"
    REQUIRES
        driver
        esp_driver_i2c
        esp_driver_gpio
        esp_driver_spi
        esp_driver_i2s
        esp_driver_rmt
        esp_driver_ledc
        esp_timer
        esp_system
        freertos
        heap
        log
        chronolink_driver_sdk
)

# ST7796S settings reach the driver through Kconfig and the source, not through
# compile definitions. hal_display_st7796s.c (SPI host / clock / DMA chunk) and
# hal_display_st7796s.h (width / height) derive ST7796S_* from the
# CONFIG_CHRONOLINK_HAL_ST7796S_* symbols in sdkconfig.h, each behind an
# #ifndef, so a board header or a build flag that pre-defines one of them still
# wins.
#
# Until 2026-12-08 a target_compile_definitions() block here passed the same
# five values as private -D defines: a second route from the same Kconfig
# symbol. It was provably redundant and harmful -- a -D is defined before the
# source is preprocessed, so it made the driver's own derivation dead code, and
# the value arrived by a path no other build (the host suite compiles the source
# directly) could take. Removed in DEFERRED_WORK A2; the derivation was verified
# to produce the identical values from the same symbols. To change a panel
# parameter, edit Kconfig, never this file. See docs/hal.md section 8.

# Temporary fallback: ensure driver headers are visible to this component
if(NOT DEFINED IDF_PATH)
    set(IDF_PATH $ENV{IDF_PATH})
endif()
target_include_directories(${COMPONENT_LIB} PRIVATE
    "${IDF_PATH}/components/driver/include"
    "${IDF_PATH}/components/esp_driver_gpio/include"
    "${IDF_PATH}/components/esp_driver_spi/include"
    "${IDF_PATH}/components/esp_driver_rmt/include"
    "${IDF_PATH}/components/esp_driver_ledc/include"
)