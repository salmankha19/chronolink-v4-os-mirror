#ifndef AUDIO_TEST_H
#define AUDIO_TEST_H

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "pdl_pins.h"

/* Audio pin numbers come from pdl_pins.h
   (PDL_PIN_I2S_BCLK / PDL_PIN_I2S_WS / PDL_PIN_I2S_DOUT /
   PDL_PIN_AUDIO_SD_MODE). The previous AUDIO_*_PIN macros were
   hardcoded literals duplicating the pin map; that is why this header
   carries no pin numbers of its own.

   SD_MODE is GPIO2 and IS under firmware control: GPIO2 drives it THROUGH
   R27 (56K 1%), and R15 (10 kR) pulls the SD_MODE node to GND on the amp
   side of R27 (R21 is DNP). GPIO2 high = 0.46V typ = (L/2 + R/2) summed
   mono, low = shutdown, so the amplifier is in shutdown until
   HAL_Audio_AmpSetEnabled(true) drives the pin high (with the >= 10 ms
   tON guard) and pdl_board_init() holds it low for a silent boot. The
   final PCB moved SD_MODE from GPIO1 to GPIO2; GPIO1 now drives the
   WS2812B night lamp (R26, 100 R). pdl_pins.h is the reference. */

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Initialize audio subsystem for mono playback
 *
 * When CONFIG_AUDIO_TEST_SIMULATION is set, this only prints the pin/
 * config info that would be used (no hardware touched — useful for CI
 * builds and machines with no speaker wired up).
 *
 * Otherwise it goes through the HIL (audio_output_start ->
 * hal_audio_get_ops()->output_start(), audio_play_pcm -> ->play()), so the
 * board's selected backend decides what runs: a pass here means the actual
 * output path came up (the MAX98357A's I2S channel on V4,
 * PDL_AUDIO_BACKEND_MAX98357A; the ES8311 codec + FM8002E on the rig,
 * PDL_AUDIO_BACKEND_ES8311), and a backend whose bring-up fails reports an
 * honest error instead of linking a symbol the board does not have.
 *
 * @return ESP_OK on success
 */
esp_err_t audio_test_init(void);

/**
 * @brief Play a test tone
 *
 * The rig's boot chime is this call (440 Hz, 1000 ms) from app_main(), inside
 * a volume bracket: half the configured adhan_volume while the tone sounds,
 * restored as soon as it ends. The tone itself never touches the volume -- it
 * plays at whatever level the output is at (the HAL's bring-up level for a
 * bare call), so a caller that wants a specific level calls
 * audio_set_volume() first. A 5 ms linear fade in and out is built in, so a
 * tone never starts or stops on a step (no speaker pop).
 * 
 * @param freq       Frequency in Hz (e.g., 440 for A4)
 * @param duration_ms Duration in milliseconds
 * @return esp_err_t ESP_OK on success
 */
esp_err_t audio_test_play_tone(uint32_t freq, uint32_t duration_ms);

/* audio_test_play_beep_sequence() was removed on 2026-12-28 with the 3-beep
   sequence it played: the boot makes ONE sound, the tone above, at half the
   configured adhan_volume. The volume bracket lives in app_main(), which
   already owns svc_config -- this component deliberately requires no service
   but svc_audio, so the harness does not depend on application services. */

/**
 * @brief Play a frequency sweep (200Hz → 2000Hz)
 * 
 * @return esp_err_t ESP_OK on success
 */
esp_err_t audio_test_play_sweep(void);

/**
 * @brief Stop audio playback immediately
 * 
 * @return esp_err_t ESP_OK on success
 */
esp_err_t audio_test_stop(void);

/**
 * @brief Check if audio is currently playing
 * 
 * @return true if audio is playing, false otherwise
 */
bool audio_test_is_playing(void);

/**
 * @brief Register the bench console commands and start the REPL (bench only)
 *
 * Registers `play_adhan`, `play_fajr` and `audio_peek` on the ESP-IDF console
 * and starts a REPL over USB-Serial-JTAG -- the board's only populated serial
 * path (main.c #errors when CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG is off).
 * play_adhan / play_fajr call svc_audio_play_asset() with the file named in
 * audio_test.c, so an operator can hear the asset without waiting for a prayer
 * time; audio_peek is the READ-ONLY single-register peek over the full
 * 0x00-0xFF range (0xFC bits 6:4 decoded as FLAG_CSM_CHIP). Nothing here
 * WRITES a codec register: the vendor stack (espressif/esp_codec_dev) owns the
 * ES8311's register state, so a bench write would be a second owner.
 *
 * COMMANDS ONLY: this adds no boot-time playback and changes nothing about
 * audio_test_init() or the boot chime app_main() plays when
 * CONFIG_AUDIO_TEST_ENABLE is set (one 440 Hz / 1 s tone at half the configured
 * adhan_volume -- the volume bracket is in app_main(), not in this component;
 * the 3-beep sequence is gone as of 2026-12-28).
 *
 * The trigger goes through svc_audio, not the HAL: the service owns the one
 * audio task and the whole output lifecycle (docs/audio-adhan-design.md
 * section 5-I2). The two asset paths are bench literals; per-prayer asset
 * selection is a later PR (docs/ROADMAP.md Phase 3) and replaces them with
 * svc_audio's own constants.
 *
 * @return ESP_OK once the REPL is running, else the first esp_console error
 */
esp_err_t audio_test_console_start(void);

#ifdef __cplusplus
}
#endif

#endif // AUDIO_TEST_H