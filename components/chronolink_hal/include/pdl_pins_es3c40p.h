#ifndef PDL_PINS_ES3C40P_H
#define PDL_PINS_ES3C40P_H

#include "sdkconfig.h"

/* ES3C40P bring-up rig — board-specific pin header.
   Selected by pdl_pins.h's dispatcher when the build defines
   -D BOARD_ES3C40P_RIG (the single_mcu_rig* environments in platformio.ini;
   docs/boards.md). Every rig pin lives here and nowhere else; the HAL drivers
   read the PDL_PIN_* macros and stay board-agnostic.

   Provenance. Every number below comes from the ES3C40P specification
   section 4.2 (IO allocation table), the manufacturer's IO-allocation
   worksheet and the board_connections.json / board_connections.md net list.
   The manufacturer's published example configurations are NOT a source: they
   disagree with the net list (one puts the LCD reset on GPIO18, which on this
   board is the touch controller's reset, and the Arduino User_Setup.h does
   not reflect that GPIO15/GPIO16 are the I2C pair). Do not re-derive a pin
   from an example project.

   A macro of -1 is a sentinel, not a missing entry: the function is not
   available on this board, the driver's own >= 0 guard skips it, and the
   golden-reference asserts below pin the sentinel so it cannot drift into a
   real GPIO by accident. Never turn one into a number without a bench check.

   Module: the rig's own ESP32-S3 dev board. GPIO15/GPIO16 are the
   XTAL_32K_P/XTAL_32K_N pads and are used here as the I2C pair because no
   32.768 kHz crystal is fitted; GPIO45 and GPIO46 are strapping pins (VDD_SPI
   select / boot mode) and carry the display's backlight and D/C lines, so no
   external pull may be added to either net. */

/* Board identity, printed at boot by app_main() and shown by docs/boards.md. */
#define PDL_BOARD_NAME "ES3C40P Rig"

/* Board id for pdl_board_get_info(). The enum lives in pdl_board.h; the macro
 * is only ever expanded in pdl_board_esp32.c, which includes pdl_board.h
 * before pdl_pins.h. */
#define PDL_BOARD_ID   PDL_BOARD_ES3C40P_RIG

/* --- Board capabilities ----------------------------------------------------
 * Same macro names as pdl_pins_v4.h, same meaning: 1 = fitted, 0 = not fitted.
 * All four are 0 because the RTC/sensor breakout is not fitted on the bare
 * rig (the RTC interrupt line is the matching -1 sentinel below). The RTC
 * driver still probes 0x68 and soft-fails if nothing answers; the sensor
 * drivers are not registered at all while these are 0 (hal_init.c:143-151),
 * so wiring the breakout to the I2C header needs these flipped to 1 and a
 * rebuild. That is the board-header edit, not a Kconfig change.
 * docs/bringup.md stage 5. */
#define PDL_HAS_RTC_DS3231M      0
#define PDL_HAS_SENSOR_SHT4X     0
#define PDL_HAS_SENSOR_BME280    0
#define PDL_HAS_SENSOR_VEML7700  0

/* --- Display mounting: LANDSCAPE (480 wide x 320 high) -------------------
 * The rig's glass is mounted landscape. The panel itself is a 320x480 part
 * scanned portrait at MADCTL 0x48, so the rotation is a property of THIS
 * BOARD's mounting -- exactly the same class of fixed board fact as the pins
 * and PDL_HAS_* above, and it lives here for the same reason: a Kconfig
 * default cannot follow the -D BOARD_* flag that picks the board
 * (docs/CONFIGURATION_RULES.md section 2/3, docs/boards.md).
 *
 * Consumer: components/chronolink_hal/src/hal_display_st7796s.c, reached
 * through board_pins.h -> pdl_pins.h. With this macro at 1 the driver resolves
 * the display frame to 480x320 (ST7796S_FRAME_W/H, the panel-native pair
 * transposed because MV is set) and selects the landscape row of its MADCTL
 * table; ST7796S_WIDTH/HEIGHT stay the panel's own 320x480. HAL
 * GetWidth/GetHeight, the display manager, the GFX layer and the UI all read
 * the resolved frame, so nothing above the HAL knows about the rotation.
 *
 * V4 does not define it and stays panel-native 320x480 -- the macro is a rig
 * fact, not a counterpart of any PDL_HAS_* flag, so pdl_pins_v4.h carries no
 * "0" twin (`#if defined(...) && (...)` is the test, and absence means
 * portrait).
 *
 * Bench evidence (POST /debug/panel on single_mcu_rig_test, 2026-12-16,
 * docs/bringup.md "ES3C40P orientation: landscape display frame"): MV=1 swaps
 * the controller's address space to 480x320 and the panel accepts it, and BGR
 * (bit 3) keeps the face's colours right. The second pass the same day settled
 * the row's MX/MY pair: the glass fills and the UI reflows to landscape, and
 * 0xE8 (MY | MX | MV | BGR) is upright and unmirrored (the seeded 0x68 was
 * mirrored horizontally). That is a change to the driver's orientation table,
 * not to this line. */
#define PDL_DISPLAY_ORIENTATION_LANDSCAPE 1

/* --- UI backend: LVGL (components/ui_lvgl) --------------------------------
 * The rig is the first board whose UI is drawn by LVGL: `app_main()` starts
 * `lvgl_port_start()` in the slot where the other boards start `ui_producer`,
 * so the LVGL task is the ONE drawing task here and the legacy
 * display_manager pump has no producer to draw
 * (docs/LVGL_MIGRATION_PLAN.md section 5).
 *
 * Exactly the same class of fixed board fact as the pins, PDL_HAS_* and
 * PDL_DISPLAY_ORIENTATION_LANDSCAPE above, and it lives here for the same
 * reason: a Kconfig default cannot follow the -D BOARD_* flag that picks the
 * board, and a second board knob would be a second source
 * (docs/CONFIGURATION_RULES.md section 1/3, docs/boards.md). It is NOT a
 * PDL_HAS_* capability -- no g_board_info field -- so pdl_pins_v4.h carries no
 * "0" twin: every consumer tests
 * `#if defined(PDL_UI_BACKEND_LVGL) && (PDL_UI_BACKEND_LVGL)` and absence means
 * the legacy display-pump path (V4, unchanged).
 *
 * Consumers: main/main.c (include + start site, `lvgl_port_start()` instead of
 * `ui_producer_start()`) and components/ui_lvgl/src/lvgl_port.c (its whole
 * body is compiled only under this guard, which is what keeps the LVGL archive
 * out of the V4 link). It is never a build flag and never a CMake define. */
#define PDL_UI_BACKEND_LVGL 1

/* --- Status LED: not present on the rig.
       -1 = no LED, so pdl_board_init() skips the output configuration and the
       PINDBG line prints -1. The WS2812B below is the night lamp, not a
       status LED. --- */
#define PDL_PIN_LED_STATUS       (-1)

/* --- SPI bus (shared: ST7796S TFT) ---
 * The native SPI2 IOMUX pads (FSPICLK/FSPID/FSPIQ/FSPICS0), the same quartet
 * the V4 board uses. These are not interchangeable: a transposed pair still
 * works through the GPIO matrix at roughly half the clock. The panel runs at
 * 20 MHz (CONFIG_CHRONOLINK_HAL_ST7796S_SPI_CLOCK_MHZ). */
#define PDL_PIN_SPI_MOSI         11
#define PDL_PIN_SPI_MISO         13
#define PDL_PIN_SPI_SCLK         12

/* --- TFT ST7796S control ---
 *   CS   GPIO10   SPI2 FSPICS0
 *   DC   GPIO46   strapping pin (boot mode) -- see the note at the top
 *   RST  -1       sentinel: the panel's RESET is tied to the module's
 *                 CHIP_PU/enable line, not to a controllable GPIO, so
 *                 st7796s_hard_reset() skips the pulse and
 *                 HAL_Display_ST7796S_Init() issues a software reset (SWRESET
 *                 + the datasheet delay) instead of driving a pin
 *   BL   GPIO45   strapping pin (VDD_SPI select), driven by LEDC ch0
 *                 (HAL_Backlight_Init) exactly as on the V4 board */
#define PDL_PIN_SPI_CS_DISPLAY   10
#define PDL_PIN_DISPLAY_DC       46
#define PDL_PIN_DISPLAY_RST      (-1)
#define PDL_PIN_DISPLAY_BL       45

/* --- SD card: not usable by this firmware. -1 is the sentinel.
       The rig routes the microSD slot to SDIO in 4-bit mode (stage 2 work,
       no driver in the tree). The GPIO numbers for that slot are deliberately
       not stated here: a -1 keeps pdl_board_init() from validating or dumping
       a pin nothing drives. docs/bringup.md stage 1 records this as "ignore
       it". --- */
#define PDL_PIN_SD_CS            (-1)

/* --- I2C (touch now; RTC/sensors when the breakout is fitted) ---
 * SCL on the XTAL_32K_P pad (GPIO15), SDA on XTAL_32K_N (GPIO16). No 32 kHz
 * crystal is fitted on this board, so the pads are free for GPIO. The order
 * follows the specification section 4.2 table (SCL first, then SDA).
 * PDL_I2C_FREQ_HZ is derived exactly as on V4 -- the Kconfig symbol when
 * present, the documented literal otherwise -- and is still not consumed by
 * the I2C driver (docs/DEFERRED_WORK.md A2). */
#define PDL_PIN_I2C_SCL          15
#define PDL_PIN_I2C_SDA          16

#ifndef PDL_I2C_FREQ_HZ
#ifdef CONFIG_PDL_I2C_FREQ_HZ
#define PDL_I2C_FREQ_HZ CONFIG_PDL_I2C_FREQ_HZ
#else
#define PDL_I2C_FREQ_HZ      100000
#endif
#endif

/* --- Audio: ES8311 codec -> FM8002E amplifier -> speaker ---
 * The rig's audio chain is two different chips in series, both fitted (user
 * manual 3.1 items 16/18, 3.2 items 4/16): ESP32-S3 -I2S (BCLK 5 / WS 7 /
 * DOUT 8, MCLK 4)-> ES8311 codec (I2C 0x18 on the shared bus, MIC ADC in)
 * -analog-> FM8002E amplifier -> speaker. The FM8002E is fed by the codec's
 * analog output, not by the ESP32; it has no control bus, so its /SHUTDOWN
 * gate is the one line the firmware drives.
 *
 * DOUT / DIN DIRECTION (2026-12-26): the manual's I2S_DO = 6 / I2S_DI = 8 are
 * named FROM THE ES8311's PERSPECTIVE, not the ESP32's. The codec's DO
 * (ASDOUT, its ADC/mic data) is an OUTPUT and lands on ESP32 GPIO6; the
 * codec's DI (DSDIN, its DAC data) is an INPUT and lands on ESP32 GPIO8. So
 * this board's PDL_PIN_I2S_DOUT (the pad the ESP32 TRANSMITS on) is GPIO8,
 * and PDL_PIN_I2S_DIN (the pad the ESP32 receives on) is GPIO6. Authority:
 * LCDWiki's own xiaozhi package, board quandong-s3-dev/config.h, identical in
 * v1.7.6 / v2.0.2 / v2.1.0 (AUDIO_I2S_GPIO_DOUT = 8, AUDIO_I2S_GPIO_DIN = 6),
 * corroborated by the LCDWiki ES3C40P page and ESP-IDF issue 19052 comment 18
 * (the identical silence symptom, fixed by this swap). Counter-evidence on
 * record so nobody re-litigates this blind: rooyster/es3c40p-rtsp-viewer
 * board_pins.h carries DOUT = 6 / DIN = 8 -- that project's own config, while
 * the xiaozhi package is the manufacturer's. The gate is SOUND AT BOOT on the
 * bench, not a green suite: with the pair swapped the ESP32 TX drives the
 * codec's data OUTPUT pin and the codec's data INPUT sees no driver, which
 * is silence with no error anywhere.
 *
 * Driver: hal_audio_es8311.c (2026-12-24, branch feat/audio-es8311-backend),
 * selected by PDL_AUDIO_BACKEND_ES8311 below. The three macros that driver
 * reads -- PDL_PIN_I2S_MCLK, PDL_PIN_AUDIO_AMP_EN and PDL_AUDIO_BACKEND_ES8311
 * -- landed in the same change as their consumer, so no macro is ahead of its
 * reader. docs/hardware.md section 2.3 is the source of truth for the chain.
 *
 * POLARITY (manual 3.2 item 4, p12): the amplifier's SHUTDOWN input is
 * ACTIVE LOW -- "SHUTDOWN ... 低电平使能，默认状态为高电平", i.e. a LOW
 * level ENABLES the amplifier, HIGH is shutdown, and HIGH is the part's
 * default state. It sits on GPIO1 with a pull-up (R26), so with firmware
 * not driving GPIO1 the line idles HIGH and the amplifier is DISABLED from
 * reset: the safe default, silent at boot.
 *
 * PDL_PIN_AUDIO_SD_MODE stays the -1 sentinel: it is the MAX98357A's pin and
 * active-HIGH polarity (V4-only hardware, hal_audio_max98357a.c), not this
 * part's. A number there would be read by the MAX98357A driver's model, which
 * is the wrong polarity -- its enable write would hold this amplifier in
 * shutdown. The rig's gate is PDL_PIN_AUDIO_AMP_EN, and its active level is
 * the driver's (it drives LOW to enable). */
#define PDL_PIN_I2S_MCLK         4
#define PDL_PIN_I2S_BCLK         5
#define PDL_PIN_I2S_WS           7
#define PDL_PIN_I2S_DOUT         8   /* ESP32 TX -> ES8311 DSDIN (the codec's
                                        data IN). The manual's "I2S_DI = 8" is
                                        the codec's name for this pad; see the
                                        direction note above */
#define PDL_PIN_I2S_DIN          6   /* ES8311 ASDOUT (codec mic ADC data OUT)
                                        -> ESP32 RX. The manual's "I2S_DO = 6"
                                        is the codec's name for this pad.
                                        UNUSED in this firmware: playback only,
                                        the driver passes I2S_GPIO_UNUSED.
                                        Defined so the pad is owned and the
                                        duplicate check covers GPIO6 */
#define PDL_PIN_AUDIO_AMP_EN     1   /* FM8002E /SHUTDOWN, ACTIVE LOW: LOW
                                        enables, HIGH is shutdown (manual 3.2
                                        item 4, p12); R26 pulls it HIGH, so the
                                        amplifier is off until the driver
                                        drives it LOW */
#define PDL_PIN_AUDIO_SD_MODE    (-1)

/* --- Audio backend selection (2026-12-24, branch feat/audio-es8311-backend)
 * The rig selects the ES8311 backend: hal_audio_es8311.c (codec at 0x18 over
 * the shared I2C bus, hardware volume in DAC register 0x32, the FM8002E gate
 * on PDL_PIN_AUDIO_AMP_EN). It replaced PDL_AUDIO_BACKEND_NONE /
 * hal_audio_none.c, the honest-stub backend the rig carried while neither
 * chip had a driver; that file is gone -- no board selected it any more.
 *
 * hal_audio_selector.c requires EXACTLY ONE PDL_AUDIO_BACKEND_* macro per
 * board and #errors on zero or two, so only this one is defined: do NOT add
 * PDL_AUDIO_BACKEND_MAX98357A here as 0, `defined()` would count it. The
 * MAX98357A driver is V4-only hardware. Never a Kconfig entry, never a build
 * flag. */
#define PDL_AUDIO_BACKEND_ES8311 1

/* --- WS2812B night lamp ---
 * Data input on GPIO42, driven by one RMT TX channel from hal_ws2812b.c; the
 * HIL side is hil_nightlamp_* in led_api.h. GPIO42 is an MTMS/JTAG pad, free
 * because JTAG is not used on this board. HIL_NIGHTLAMP_LED_COUNT is 1 for the
 * rig environments (platformio.ini): the rig has a single fitted pixel, the
 * same count as V4. */
#define PDL_PIN_WS2812B_DIN      42

/* --- Capacitive touch: FT6336U on the shared I2C bus ---
 * RST on GPIO18 (output, active low), INT on GPIO17 (input, internal
 * pull-up, polled -- no GPIO ISR). Both are configured by
 * hal_touch_ft6336u.c, not by pdl_board_init(), the same ownership split as
 * on V4. Note that the manufacturer's example configuration had the LCD reset
 * on GPIO18; on this board GPIO18 is the touch controller's reset (net list). */
#define PDL_PIN_TOUCH_RST        18
#define PDL_PIN_TOUCH_INT        17

/* --- RTC interrupt: not connected. -1 is the sentinel.
 * The DS3231 breakout that would carry INT/SQW is not fitted on the rig
 * (PDL_HAS_RTC_DS3231M is 0 above). With -1 the three RTC paths in
 * pdl_board_init() -- the PINDBG line, validate_pdl_pins() and the pin
 * configuration -- all skip the line instead of configuring an unused pad. */
#define PDL_PIN_RTC_INT          (-1)

/* --- BOOT button on IO0 (active low). Development/recovery only: the ROM
       bootloader samples GPIO0 at reset to enter serial-download mode. No
       firmware path reads it; kept so PDL pin validation and the pin debug
       dump still cover GPIO0.
       Provenance: spec section 4.2 ("Button IO0"), board_connections.json
       ("boot_active_low": 0) and the manufacturer's IO worksheet (GPIO0 =
       BOOT key). "Not exposed on the header" means there is no pin to wire,
       not that the strap is absent. docs/bringup.md section 1. --- */
#define PDL_PIN_SAFE_MODE        0

/* --- Legacy aliases --- */
#define PDL_PIN_SPI_SCK          PDL_PIN_SPI_SCLK
#define PDL_PIN_DISPLAY_CS       PDL_PIN_SPI_CS_DISPLAY

/* --- Golden reference ------------------------------------------------------
 * Checked against the ES3C40P specification section 4.2 and the net list, not
 * against this file: an internal uniqueness check cannot catch a
 * self-consistent map that is wrong on the board. These assert nothing new --
 * they fail the build when a #define moves away from that reference. --- */
PDL_STATIC_ASSERT(PDL_PIN_SPI_SCLK == 12 && PDL_PIN_SPI_MOSI == 11 &&
                  PDL_PIN_SPI_MISO == 13 && PDL_PIN_SPI_CS_DISPLAY == 10,
                  "Rig SPI2 must stay on the native FSPI IOMUX quartet (12/11/13/10)");
PDL_STATIC_ASSERT(PDL_PIN_DISPLAY_DC == 46 && PDL_PIN_DISPLAY_BL == 45 &&
                  PDL_PIN_DISPLAY_RST == -1,
                  "Rig TFT control must be DC=46, BL=45, RST sentinel (tied to CHIP_PU)");
PDL_STATIC_ASSERT(PDL_PIN_I2C_SCL == 15 && PDL_PIN_I2C_SDA == 16,
                  "Rig I2C must be SCL=15, SDA=16 (XTAL_32K_P/N pads)");
PDL_STATIC_ASSERT(PDL_PIN_TOUCH_RST == 18 && PDL_PIN_TOUCH_INT == 17,
                  "Rig touch must be RST=18, INT=17");
PDL_STATIC_ASSERT(PDL_PIN_I2S_BCLK == 5 && PDL_PIN_I2S_WS == 7 &&
                  PDL_PIN_I2S_DOUT == 8 && PDL_PIN_AUDIO_SD_MODE == -1,
                  "Rig I2S must be BCLK=5, WS=7, DOUT=GPIO8 (ESP32 TX -> ES8311 DSDIN; the manual's codec-side 'I2S_DI = 8'); the MAX98357A SD_MODE sentinel stays -1 (this board has no MAX98357A)");
#if defined(PDL_PIN_I2S_DIN)
PDL_STATIC_ASSERT(PDL_PIN_I2S_DIN == 6 && PDL_PIN_I2S_DOUT != PDL_PIN_I2S_DIN,
                  "Rig I2S DIN must be GPIO6 (ES8311 ASDOUT -> ESP32 RX) and must not share the DOUT pad");
#endif
PDL_STATIC_ASSERT(PDL_PIN_I2S_MCLK == 4 && PDL_PIN_AUDIO_AMP_EN == 1,
                  "Rig ES8311 chain must be MCLK=GPIO4 and FM8002E /SHUTDOWN=GPIO1 (ACTIVE LOW, R26 pull-up)");
PDL_STATIC_ASSERT(PDL_PIN_WS2812B_DIN == 42,
                  "Rig night lamp DIN must be GPIO42");
PDL_STATIC_ASSERT(PDL_PIN_LED_STATUS == -1 && PDL_PIN_SD_CS == -1 &&
                  PDL_PIN_RTC_INT == -1,
                  "Rig sentinels: no status LED, no SD driver, no RTC INT");
PDL_STATIC_ASSERT(PDL_PIN_SAFE_MODE == 0,
                  "Rig BOOT button must stay on GPIO0 (spec 4.2 Button IO0, board_connections boot_active_low)");
PDL_STATIC_ASSERT(PDL_DISPLAY_ORIENTATION_LANDSCAPE == 1,
                  "Rig glass is mounted landscape: PDL_DISPLAY_ORIENTATION_LANDSCAPE selects the 480x320 display frame and the landscape MADCTL row");
PDL_STATIC_ASSERT(PDL_UI_BACKEND_LVGL == 1,
                  "Rig UI is drawn by LVGL (components/ui_lvgl): PDL_UI_BACKEND_LVGL selects lvgl_port_start() as the one drawing task in app_main()");

#endif /* PDL_PINS_ES3C40P_H */
