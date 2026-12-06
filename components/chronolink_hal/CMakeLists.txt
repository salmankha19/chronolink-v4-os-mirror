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
    "${CMAKE_CURRENT_LIST_DIR}/src/hal_audio_max98357a.c"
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

# Pass Kconfig ST7796S settings as compile defines. The driver derives the same
# values from its CONFIG_ symbols in sdkconfig.h; a -D is defined before the
# source is preprocessed, so these win, which is what keeps the build-level
# override working. Both routes read the same Kconfig symbol, so they cannot
# disagree -- do not edit these numbers by hand.
if(CONFIG_CHRONOLINK_HAL_DISPLAY_BACKEND_ST7796S)
    # Compute numeric values to avoid expression strings in defines
    math(EXPR ST7796S_SPI_CLOCK_HZ "${CONFIG_CHRONOLINK_HAL_ST7796S_SPI_CLOCK_MHZ} * 1000000")
    math(EXPR ST7796S_DMA_CHUNK_BYTES "${CONFIG_CHRONOLINK_HAL_ST7796S_DMA_CHUNK_KB} * 1024")

    target_compile_definitions(${COMPONENT_LIB} PRIVATE
        ST7796S_SPI_HOST=SPI${CONFIG_CHRONOLINK_HAL_ST7796S_SPI_HOST_NUM}_HOST
        ST7796S_SPI_CLOCK_HZ=${ST7796S_SPI_CLOCK_HZ}
        ST7796S_DMA_CHUNK_BYTES=${ST7796S_DMA_CHUNK_BYTES}
        ST7796S_WIDTH=${CONFIG_CHRONOLINK_HAL_ST7796S_WIDTH}
        ST7796S_HEIGHT=${CONFIG_CHRONOLINK_HAL_ST7796S_HEIGHT}
    )
endif()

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