#pragma once
/* Host stand-in for the ESP-IDF-generated header of the same name.

   Deliberately EMPTY, on purpose. The audio path reads no CONFIG_* symbol:
   the I2S pins, the SD_MODE pin, the JP1 gain strap (PDL_AUDIO_GAIN_DB) and
   therefore the volume ceiling all come from the board pin header, reached
   through board_pins.h -> pdl_pins.h. Defining a CONFIG_* here would let this
   suite pass with a configuration the firmware does not build.
*/
