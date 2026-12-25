#ifndef PDL_PINS_V4_H
#define PDL_PINS_V4_H

#include "sdkconfig.h"

/* ChronoLink V4 production PCB — board-specific pin header.
   Selected by pdl_pins.h's dispatcher when the build defines -D BOARD_V4
   (platformio.ini; docs/boards.md). Every V4 pin lives here and nowhere else;
   the HAL drivers read the PDL_PIN_* macros and stay board-agnostic.
   Verified against the updated V4 schematic.
   Chip: ESP32-S3-WROOM-1 N16R8.
   Avoid GPIO 33..37: octal PSRAM takes SPIIO4-7 + SPIDQS (GPIO 33-37), and
   GPIO 33/34 are additionally not broken out on this 39-pin module.
   Avoid GPIO 39-42: routed to J3 (JTAG, DNI) through R16-R19 (100 R).
   Spare, unused on this board: GPIO 7, 14, 15, 38.
   Avoid GPIO 43/44 (UART0; only on J2, DNI).

   Final PCB allocation (no pin appears twice):
     0  BOOT / safe-mode button        16  TFT ST7796S RST
     1  WS2812B night-lamp DIN (R26)   17  I2C SCL  (RTC + sensors + touch)
     2  MAX98357A SD_MODE              18  I2C SDA
     3  FT6336U touch RST              21  I2S DOUT
     4  TFT ST7796S DC (LCD_RS)        47  I2S BCLK
     5  FT6336U touch INT              48  I2S WS / LRCLK
     6  RTC INT (DS3231M INT/SQW)
     7  free since the SPI move (was TFT ST7796S CS)
     8  TFT ST7796S backlight (LEDC PWM)
     9  SD card CS
    10  TFT ST7796S CS
    11  SPI MOSI
    12  SPI SCLK
    13  SPI MISO

   The SPI bus sits on the ESP32-S3 SPI2 *direct IOMUX* pads. The signals it
   displaced took the low-speed pads the move released: LCD_RS (DC) 10 -> 4,
   CTP_INT 11 -> 5, and RTC_INT, which was not wired at all, now lands on 6.
   The IOMUX set is fixed in silicon and listed by the installed framework in
   components/esp_hal_gpspi/esp32s3/include/soc/spi_pins.h: FSPICS0=10,
   FSPID (MOSI)=11, FSPICLK=12, FSPIQ (MISO)=13. The pads are not
   interchangeable -- each signal must sit on its own -- and a signal on the
   wrong pad still works, but through the GPIO matrix: ~40 MHz write-only /
   ~26 MHz full-duplex instead of 80 MHz. The panel runs at 20 MHz
   (CONFIG_CHRONOLINK_HAL_ST7796S_SPI_CLOCK_MHZ), so a transposed SCLK/MISO
   degrades silently on the bench instead of failing.

   Not available to the pin map: 19/20 (USB Serial/JTAG D-/D+ -- the only
   populated serial path on this board; the console role is decided by
   CONFIG_ESP_CONSOLE_*), 26-32 (module SPI flash), 43/44 (UART0; routed
   only to J2, which is DNI -- no visible output). GPIO45/46 are strapping
   pins (VDD_SPI select / boot mode) and carry nothing on this board. */

/* Board identity, printed at boot by app_main() and shown by docs/boards.md. */
#define PDL_BOARD_NAME "ChronoLink V4"

/* Board id for pdl_board_get_info(). The enum lives in pdl_board.h; the macro
 * is only ever expanded in pdl_board_esp32.c, which includes pdl_board.h
 * before pdl_pins.h. Board identity travels with the pin map, so a new board
 * header must define this next to PDL_BOARD_NAME. */
#define PDL_BOARD_ID   PDL_BOARD_CHRONOLINK_V4

/* --- Board capabilities ----------------------------------------------------
 * Compile-time board facts, 1 = fitted / 0 = not fitted. They moved here from
 * the deleted pdl_capabilities.h (2026-12-14): a capability is a board fact
 * and belongs in the same per-board header as the pins, reached through
 * pdl_pins.h's dispatcher. Consumers: hal_init.c registers a sensor driver
 * only when its flag is 1 (hal_init.c:143-151); pdl_board_esp32.c derives
 * g_board_info from these (pdl_board_esp32.c:145).
 *
 * Four flags that had no consumer were deleted with the move instead of being
 * carried along:
 *   - PDL_HAS_DISPLAY_ST7796 / PDL_HAS_DISPLAY_MAX7219: the panel is chosen by
 *     the Kconfig display backend choice (CHRONOLINK_HAL_DISPLAY_BACKEND_*),
 *     never by a capability flag; a second switch could disagree with it.
 *   - PDL_HAS_WIFI / PDL_HAS_BLE: SoC facts of the ESP32-S3, identical on
 *     every board this firmware builds for -- not a board capability.
 *   - PDL_HAS_AUDIO_MAX98357A: nothing read it; the audio driver compiles
 *     unconditionally and the amplifier's power gate is the pin
 *     (PDL_PIN_AUDIO_SD_MODE, -1 when firmware does not own it).
 * -------------------------------------------------------------------------- */
#define PDL_HAS_RTC_DS3231M      1   /* DS3231SN fitted (driver keeps the "M" name) */
#define PDL_HAS_SENSOR_SHT4X     1   /* SHT4x temperature/humidity */
#define PDL_HAS_SENSOR_BME280    0   /* footprint not populated on V4 */
#define PDL_HAS_SENSOR_VEML7700  1   /* ambient light */

/* --- Status LED: not present on v4 PCB.
       There is no status LED and no LED on IO2: IO2 drives the MAX98357A
       SD_MODE line (see the audio block below), and the TFT backlight is
       IO8. Kept as -1 so callers can test for "no LED". --- */
#define PDL_PIN_LED_STATUS       (-1)

/* --- SPI bus (shared: ST7796S TFT + SD card) ---
 * The native SPI2 IOMUX pads from the map above. These are the values that
 * reach spi_bus_config_t in hal_spi_esp32.c and hal_display_st7796s.c, and
 * they are not configurable because IOMUX is not. Keep MOSI on 11, SCLK on
 * 12 and MISO on 13 -- see the map above for what a swap costs. */
#define PDL_PIN_SPI_MOSI         11
#define PDL_PIN_SPI_MISO         13
#define PDL_PIN_SPI_SCLK         12

/* --- TFT ST7796S control ---
 * This header is the only source of these four numbers. Until 2026-12-14 the
 * display driver read BOARD_LCD_CS / DC / RST / BL, which board_pins.h
 * resolved from CONFIG_BOARD_LCD_* (main/Kconfig.projbuild). Those Kconfig
 * entries were removed: a Kconfig default cannot follow the -D BOARD_* flag,
 * so on the ES3C40P rig they would have driven V4 pads (GPIO16 is the rig's
 * I2C SDA). board_pins.h still resolves BOARD_LCD_* -- now from these macros
 * -- and its PDL_STATIC_ASSERTs keep failing the build if a stale persisted
 * sdkconfig ever supplies a CONFIG_BOARD_LCD_* that disagrees with this map.
 * See docs/CONFIGURATION_RULES.md section 3. */
#define PDL_PIN_SPI_CS_DISPLAY   10
#define PDL_PIN_DISPLAY_DC        4
#define PDL_PIN_DISPLAY_RST      16
#define PDL_PIN_DISPLAY_BL        8

/* --- SD card --- */
#define PDL_PIN_SD_CS             9

/* --- I2C (sensors + RTC + touch) ---
 * Plain board facts since 2026-12-14. PDL_PIN_I2C_SCL/SDA used to be
 * overridable through CONFIG_PDL_PIN_I2C_SCL/_SDA (components/chronolink_hal
 * Kconfig, menu "Chronolink HAL Pin Overrides"). Those two entries were
 * removed: the pin is the same fixed board fact as every other line in this
 * map, and a Kconfig default could not follow the -D BOARD_* flag either
 * (same reason as the LCD block above; docs/CONFIGURATION_RULES.md section 3).
 * The values are unchanged: SCL 17, SDA 18. PDL_I2C_FREQ_HZ below stays on its
 * Kconfig symbol -- it is a frequency, not a pin, and is still unconsumed
 * (docs/DEFERRED_WORK.md A2). */
#define PDL_PIN_I2C_SCL          17
#define PDL_PIN_I2C_SDA          18

#ifndef PDL_I2C_FREQ_HZ
#ifdef CONFIG_PDL_I2C_FREQ_HZ
#define PDL_I2C_FREQ_HZ CONFIG_PDL_I2C_FREQ_HZ
#else
#define PDL_I2C_FREQ_HZ      100000
#endif
#endif

/* --- Audio (MAX98357A I2S) ---
 * SD_MODE (U7 pin 4, MAX98357A) is driven by ESP32-S3 GPIO2 through R27
 * (56K 1%) in series on the final V4 PCB; R15 (10K) pulls the SD_MODE node
 * DIRECTLY to GND on the amplifier side of R27 (the same node as U7 pin 4).
 * The divider is R27 : (R15 || internal R_PD ~100k), so SD_MODE never sees
 * the full GPIO swing -- with R15 on the GPIO side instead, only the amp's
 * R_PD would remain there and 3.3V x 100/(56+100) = 2.12V would be the LEFT
 * channel strap (> 1.4V), not summed:
 *
 *   GPIO2 HIGH -> 0.46V at SD_MODE = (L/2 + R/2) summed mono
 *   GPIO2 LOW  -> 0V at SD_MODE    = shutdown, 0.6 uA, high-Z outputs
 *
 * The guaranteed (L/2 + R/2) window is the datasheet EC table, not the
 * typical 0.16V-0.77V trip points: V(SD_MODE) must sit above B0 max (0.355V)
 * and below B1 min (0.65V). Worst case over VDDIO +/-5%, the amplifier's
 * internal R_PD (92-108k) in parallel with R15, and the +/-1% R27/R15 pair:
 * 0.428-0.495V (0.46V typ), so the divider lands inside the window with
 * margin on both sides and channel selection is fixed in hardware instead
 * of depending on slot_mask.
 *
 * Cost of summed mode: nothing today. Mono TX keeps both slots carrying the
 * same sample -- on ESP32-S3 the slot macro's #else arm sets
 * slot_mask = I2S_STD_SLOT_BOTH and the driver's copy-mono path duplicates
 * the sample into both slots -- so (L/2 + R/2) reproduces it at full level.
 * (L/2 + R/2) of single-slot data would be -6 dB, but that is conditional on
 * slot_mask ever being set explicitly to a single slot.
 *
 * R21 (0R to +3V3) remains DNP. It is a bench-only strap for hard-enable
 * in left mode; it must not be fitted on a shipped board.
 *
 * Gain is set by JP1 (SolderJumper_3_Bridged12), not by firmware: the
 * default strap (1-2 bridged) is 12 dB, and 15 dB is available by moving
 * the blob to 2-3. PDL_AUDIO_GAIN_DB below records the fitted default --
 * a schematic fact for software level planning, not a pin firmware drives.
 *
 * GPIO1 carried SD_MODE on the pre-final revision; on this board GPIO1 is
 * the WS2812B night lamp (see the next block), so the two functions must
 * never be swapped back. R15 (10K to GND, on the amp side of R27) still holds
 * the SD_MODE node low, so the amplifier sits in hardware shutdown until
 * firmware drives GPIO2 high. That is what makes a silent boot the default:
 * pdl_board_init() drives the pin LOW explicitly before any audio code can
 * run.
 *
 *   high = running. Idle current then depends on the clocks: with BCLK
 *          stopped the amplifier drops into automatic standby (340-400 uA).
 *   low  = shutdown, 0.6 uA.
 *
 * Sequencing: >= 10 ms pass between releasing shutdown and the first sample
 * (MAX98357A tON is 7-7.5 ms, datasheet EC table) so the amplifier is fully
 * out of shutdown before the adhan's attack. HAL_Audio_AmpSetEnabled(true)
 * owns that wait; see docs/hardware.md section 2.1.
 *
 * GPIO2 is not a strapping pin and carries nothing else on this board, so
 * driving it during board init is safe.
 *
 * This header is the ONLY place this pin is defined. The pin debug dump in
 * pdl_board_esp32.c and docs/hal.md / docs/hardware.md are generated from it.
 * The legacy CONFIG_BOARD_AUDIO_* duplicates in main/Kconfig.projbuild were
 * deleted on 2026-12-14 (known issue 12); that file no longer exists. */
#define PDL_PIN_I2S_BCLK         47
#define PDL_PIN_I2S_WS           48
#define PDL_PIN_I2S_DOUT         21
#define PDL_PIN_AUDIO_SD_MODE     2
/* Read by hal_audio_max98357a.c since 2026-12-22: it turns this into the
 * software-volume ceiling AUDIO_VOLUME_MAX_Q15 (docs/audio-adhan-design.md
 * section 3.1) and #errors on a value it has no row for. The ES3C40P rig
 * defines no strap and has no amplifier, so it has no ceiling either. */
#define PDL_AUDIO_GAIN_DB   12   /* Matches JP1 default strap */

/* Audio backend selection (2026-12-23, branch feat/audio-ops-vtable).
 * hal_audio_selector.c requires EXACTLY ONE PDL_AUDIO_BACKEND_* macro per board
 * and #errors on zero or two, so only the selected one is defined here: do NOT
 * add the other as 0, `defined()` would count it. V4 carries the MAX98357A
 * above, so this is the backend the V4 image links: hal_audio_max98357a.c
 * compiles, and hal_audio_es8311.o (the rig's backend) is an archive member
 * nothing references (the selector is the only thing that would). Same class
 * of fact as the pins: never a Kconfig entry, never a build flag. */
#define PDL_AUDIO_BACKEND_MAX98357A 1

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
 * through a reset. GPIO5 is a plain GPIO with no strapping role.
 *
 * Both pins are owned by the touch driver (hal_touch_ft6336u.c), which
 * configures them itself: RST as a push-pull output (high after reset, low
 * only while Deinit() holds the controller in reset), INT as an input with
 * the internal pull-up, polled -- no GPIO interrupt is installed because the
 * ISR could not take the I2C bus mutex. They are deliberately absent from
 * the PINDBG dump and validate_pdl_pins() for the same reason the lamp pin
 * is: the driver, not board init, owns their configuration. */
#define PDL_PIN_TOUCH_RST         3
#define PDL_PIN_TOUCH_INT         5

/* --- RTC INT on IO6 (DS3231M INT/SQW, active low, open drain) ---
 * Wired on the updated PCB: IO6 is the pad SPI gave up when the bus moved to
 * the IOMUX set. Because the macro is >= 0 it is now live in all three RTC
 * paths of pdl_board_init() -- the pin debug dump, validate_pdl_pins() and
 * the configuration below: input, internal pull-up (the DS3231M output is
 * open drain and needs the pull-up on this side), interrupt type falling
 * edge.
 *
 * Nothing consumes the line yet. No GPIO ISR service is installed anywhere
 * in the tree, so the falling edge is latched at the peripheral and never
 * dispatched; that is dormant, not broken, but it means the 1 Hz square wave
 * must not be used to read the clock -- time comes from the I2C register
 * read, and an alarm path has to install an ISR service before the edge
 * means anything.
 *
 * Two DS3231 caveats for whoever writes that alarm path (register
 * behaviour, not board wiring):
 *   a) /INT/SQW is a shared pin. INTCN (register 0x0E, bit 2) must be 1 for
 *      alarm-interrupt mode; with INTCN = 0 the square-wave output drives the
 *      line and any future ISR would see a continuous edge storm.
 *   b) /INT is latched low until A1F/A2F (register 0x0F) are cleared over
 *      I2C, so no further falling edge arrives until firmware clears the
 *      flag.
 *
 * Fitted part is DS3231SN; the M naming here and in hal_rtc_ds3231m.c is
 * historical (see that file's header comment). */
#define PDL_PIN_RTC_INT           6

/* --- BOOT button on IO0 (active low). Development/recovery only:
       the ROM bootloader samples GPIO0 at reset to enter serial-download
       mode. No firmware path reads it; kept so PDL pin validation and the
       pin debug dump still cover GPIO0. --- */
#define PDL_PIN_SAFE_MODE         0

/* --- Legacy aliases --- */
#define PDL_PIN_SPI_SCK          PDL_PIN_SPI_SCLK
#define PDL_PIN_DISPLAY_CS       PDL_PIN_SPI_CS_DISPLAY

/* --- Golden reference ------------------------------------------------------
 * The map above is checked against the schematic, not against itself: an
 * internal uniqueness check structurally cannot catch a self-consistent map
 * that is wrong on the board, which is how the SPI/IOMUX drift survived.
 * Golden reference: ChronoLink_v4_Hardware_Technical_Reference.docx Rev 1.0,
 * section 3. These assert nothing new -- they fail the build when a #define
 * moves away from that reference. --- */
PDL_STATIC_ASSERT(PDL_PIN_SPI_SCLK == 12 && PDL_PIN_SPI_MOSI == 11 &&
                  PDL_PIN_SPI_MISO == 13 && PDL_PIN_SPI_CS_DISPLAY == 10,
                  "SPI2 must sit on the native FSPI IOMUX quartet (TRM 3)");
PDL_STATIC_ASSERT(PDL_PIN_DISPLAY_DC == 4 && PDL_PIN_TOUCH_INT == 5 &&
                  PDL_PIN_RTC_INT == 6,
                  "Displaced signals must match TRM 3 (DC=4, CTP_INT=5, RTC_INT=6)");
PDL_STATIC_ASSERT(PDL_PIN_DISPLAY_RST == 16 && PDL_PIN_DISPLAY_BL == 8 &&
                  PDL_PIN_SD_CS == 9 && PDL_PIN_AUDIO_SD_MODE == 2 &&
                  PDL_PIN_WS2812B_DIN == 1 && PDL_PIN_TOUCH_RST == 3,
                  "Remaining V4 pins must match TRM 3");

#endif /* PDL_PINS_V4_H */
