#pragma once
/* Deliberately empty.
 *
 * board_pins.h and pdl_pins.h both open with `#include "sdkconfig.h"` and then
 * use `#ifndef CONFIG_...` fallbacks, and pdl_pins.h is the authoritative pin
 * map. Including an empty sdkconfig.h therefore compiles the pin map with its
 * documented defaults instead of this machine's ESP-IDF configuration -- which
 * is what a host test wants, and is why the pins the driver drives (CS 7,
 * DC 10, RST 16, BL 8) are the ones the schematic has.
 *
 * Nothing may be defined here: faking a CONFIG_* macro on the host would let
 * the suite pass with a build flag the firmware does not actually set.
 */
