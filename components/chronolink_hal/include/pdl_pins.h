#ifndef CHRONOLINK_HAL_PDL_PINS_H
#define CHRONOLINK_HAL_PDL_PINS_H

#include "sdkconfig.h"

/* ChronoLink V4 PCB pin map — verified from the final V4 schematic.
   Chip: ESP32-S3-WROOM-1 N16R8.
   Avoid GPIO 35..37 (PSRAM-connected).
   Avoid GPIO 43/44 (default console UART).

   Final PCB allocation (no pin appears twice):
     0  BOOT / safe-mode button        16  TFT ST7796S RST
     1  WS2812B night-lamp DIN (R26)   17  I2C SCL  (RTC + sensors + touch)
     2  MAX98357A SD_MODE              18  I2C SDA
     3  FT6336U touch RST              21  I2S DOUT
     4  SPI SCLK                       47  I2S BCLK
     5  SPI MOSI                       48  I2S WS / LRCLK
     6  SPI MISO
     7  TFT ST7796S CS
     8  TFT ST7796S backlight (LEDC PWM)
     9  SD card CS
    10  TFT ST7796S DC
    11  FT6336U touch INT

   Not available to the pin map: 19/20 (USB Serial/JTAG D-/D+, the
   secondary console in sdkconfig.defaults), 26-32 (module SPI flash),
   43/44 (UART0 console). GPIO45/46 are strapping pins (VDD_SPI select /
   boot mode) and carry nothing on this board. */

/* --- Status LED: not present on v4 PCB.
       There is no status LED and no LED on IO2: IO2 drives the MAX98357A
       SD_MODE line (see the audio block below), and the TFT backlight is
       IO8. Kept as -1 so callers can test for "no LED". --- */
#define PDL_PIN_LED_STATUS       (-1)

/* --- SPI bus (shared: ST7796S TFT + SD card) --- */
#define PDL_PIN_SPI_MOSI          5
#define PDL_PIN_SPI_MISO          6
#define PDL_PIN_SPI_SCLK          4

/* --- TFT ST7796S control --- */
#define PDL_PIN_SPI_CS_DISPLAY    7
#define PDL_PIN_DISPLAY_DC       10
#define PDL_PIN_DISPLAY_RST      16
#define PDL_PIN_DISPLAY_BL        8

/* --- SD card --- */
#define PDL_PIN_SD_CS             9

/* --- I2C (sensors + RTC) --- */
#ifndef PDL_PIN_I2C_SCL
#ifdef CONFIG_PDL_PIN_I2C_SCL
#define PDL_PIN_I2C_SCL CONFIG_PDL_PIN_I2C_SCL
#else
#define PDL_PIN_I2C_SCL          17
#endif
#endif

#ifndef PDL_PIN_I2C_SDA
#ifdef CONFIG_PDL_PIN_I2C_SDA
#define PDL_PIN_I2C_SDA CONFIG_PDL_PIN_I2C_SDA
#else
#define PDL_PIN_I2C_SDA          18
#endif
#endif

#ifndef PDL_I2C_FREQ_HZ
#ifdef CONFIG_PDL_I2C_FREQ_HZ
#define PDL_I2C_FREQ_HZ CONFIG_PDL_I2C_FREQ_HZ
#else
#define PDL_I2C_FREQ_HZ      100000
#endif
#endif

/* --- Audio (MAX98357A I2S) ---
 * SD_MODE (MAX98357A pin 4) is driven directly by ESP32-S3 GPIO2 on the
 * final V4 PCB. GPIO1 carried SD_MODE on the pre-final revision; on this
 * board GPIO1 is the WS2812B night lamp (see the next block), so the two
 * functions must never be swapped back. R21 is DNP and R15 (10 kR) pulls
 * the SD_MODE net low, so the amplifier sits in hardware shutdown
 * (0.6 uA, high-Z outputs) until firmware drives GPIO2 high. That is what
 * makes a silent boot the default: pdl_board_init() drives the pin LOW
 * explicitly before any audio code can run.
 *
 *   high = running. Idle current then depends on the clocks: with BCLK
 *          stopped the amplifier drops into automatic standby (340-400 uA).
 *   low  = shutdown, 0.6 uA.
 *
 * Sequencing: >= 10 ms must pass between releasing shutdown and the first
 * BCLK edge (MAX98357A tON is 7-7.5 ms). HAL_Audio_AmpSetEnabled(true) owns
 * that wait; see docs/hardware.md section 2.1.
 *
 * GPIO2 is not a strapping pin and carries nothing else on this board, so
 * driving it during board init is safe.
 *
 * This header is the ONLY place this pin is defined. The pin debug dump in
 * pdl_board_esp32.c and docs/hal.md / docs/hardware.md are generated from it;
 * CONFIG_BOARD_AUDIO_SD_MODE in main/Kconfig.projbuild is a legacy duplicate
 * that nothing reads. */
#define PDL_PIN_I2S_BCLK         47
#define PDL_PIN_I2S_WS           48
#define PDL_PIN_I2S_DOUT         21
#define PDL_PIN_AUDIO_SD_MODE     2

/* --- Night lamp: WS2812B addressable LED strip ---
 * Data input (DIN) is driven by ESP32-S3 GPIO1 through R26 (100 R) in
 * series with the data line at the ESP32 end; the resistor damps the
 * reflection at the first WS2812B so the pulse train stays clean. GPIO1 was
 * the MAX98357A SD_MODE on the pre-final revision; on the final PCB the
 * amplifier moved to GPIO2 and this pin drives the lamp. Because
 * pdl_board_init() keys off PDL_PIN_AUDIO_SD_MODE, it now drives GPIO2 low
 * and leaves GPIO1 alone: the data line stays undriven (input, no pull)
 * until the lamp driver takes over, and a WS2812B only latches a colour
 * after a valid reset pulse (>50 us low), so the strip stays dark.
 *
 * hal_ws2812b.c drives this pin from one RMT TX channel (bytes encoder for
 * the GRB bit stream, copy encoder for the >= 300 us latch pulse); the HIL
 * side is hil_nightlamp_* in led_api.h. Nothing else may write GPIO1.
 * GPIO1 is not a strapping pin. */
#define PDL_PIN_WS2812B_DIN       1

/* --- Capacitive touch: FT6336U controller ---
 * The touch controller hangs off the shared I2C0 bus (SCL 17 / SDA 18) and
 * therefore needs no extra data pins. Two GPIOs complete the interface:
 *
 *   PDL_PIN_TOUCH_RST  output, active low hardware reset. Driven high (or
 *                      pulsed low then high) by the touch driver at init.
 *   PDL_PIN_TOUCH_INT  input, active low interrupt, open-drain on the
 *                      controller, so the ESP32 side must supply the pull-up.
 *                      INT is a slow level signal, unrelated to the 400 kHz
 *                      I2C timing, so the internal pull-up is adequate.
 *
 * GPIO3 is a strapping pin on the ESP32-S3 (JTAG signal source select,
 * internal pull-up, sampled only at reset). Using it as a reset output is
 * safe because firmware only drives it after reset; nothing may hold it low
 * through a reset. GPIO11 is a plain GPIO with no strapping role.
 *
 * Both pins are owned by the touch driver (hal_touch_ft6336u.c), which
 * configures them itself: RST as a push-pull output (high after reset, low
 * only while Deinit() holds the controller in reset), INT as an input with
 * the internal pull-up, polled -- no GPIO interrupt is installed because the
 * ISR could not take the I2C bus mutex. They are deliberately absent from
 * the PINDBG dump and validate_pdl_pins() for the same reason the lamp pin
 * is: the driver, not board init, owns their configuration. */
#define PDL_PIN_TOUCH_RST         3
#define PDL_PIN_TOUCH_INT        11

/* --- RTC INT: not wired on v4 PCB --- */
#define PDL_PIN_RTC_INT         (-1)

/* --- BOOT button on IO0 (active low). Development/recovery only:
       the ROM bootloader samples GPIO0 at reset to enter serial-download
       mode. No firmware path reads it; kept so PDL pin validation and the
       pin debug dump still cover GPIO0. --- */
#define PDL_PIN_SAFE_MODE         0

/* --- Legacy aliases --- */
#define PDL_PIN_SPI_SCK          PDL_PIN_SPI_SCLK
#define PDL_PIN_DISPLAY_CS       PDL_PIN_SPI_CS_DISPLAY

#endif /* CHRONOLINK_HAL_PDL_PINS_H */