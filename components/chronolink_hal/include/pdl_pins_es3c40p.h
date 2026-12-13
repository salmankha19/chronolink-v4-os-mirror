#ifndef PDL_PINS_ES3C40P_H
#define PDL_PINS_ES3C40P_H

/* ES3C40P bring-up rig — board-specific pin header.
   Selected by pdl_pins.h's dispatcher when the build defines
   -D BOARD_ES3C40P_RIG (the single_mcu_rig* environments in platformio.ini;
   docs/boards.md). The physical dev board and its pinout are not available
   yet, so this header deliberately fails the build instead of guessing GPIO
   numbers: a wrong pin here would drive real hardware. When the rig arrives,
   populate the pin map and golden-reference asserts below and delete the
   #error. Do NOT invent pin numbers. */

#define PDL_BOARD_NAME "ES3C40P Rig"

/* ES3C40P Bring-up Rig pin map (awaiting hardware arrival) */
#error "ES3C40P rig pins are not yet defined. Awaiting dev board arrival and pinout documentation."

#endif /* PDL_PINS_ES3C40P_H */
