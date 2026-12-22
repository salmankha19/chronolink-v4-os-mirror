#pragma once
/* HOST-TEST OVERRIDE used ONLY by the second compilation of the MAX98357A
   driver (driver_v4_gain15.c). It is force-included with -include, and it is
   the only file that ever names a gain other than the fitted one.

   Why it exists: the driver derives its PCM ceiling from the fitted JP1 strap
   (PDL_AUDIO_GAIN_DB) with one #if arm for 12 dB and one for 15 dB. The
   shipped board header pins that symbol to 12, so without a way to build the
   15 dB arm the second row of the ceiling table would be compiled by nothing
   at all and a typo in 13503 would ship. JP1 2-3 is a legal strap on the same
   PCB, so the 15 dB build is a real build, not a fiction.

   Why -include instead of a shadow header on the include path: pdl_pins.h and
   pdl_pins_v4.h live in the same directory and pdl_pins.h includes the board
   header with quotes, so gcc resolves it next to the including file before
   any -I directory -- a same-named shadow can never win. Force-including this
   file first is what puts the override ahead of the dispatcher.

   It defines NO pin and no capability. Everything pin-shaped still comes from
   the real board header, pulled in below through the normal dispatcher, and
   the single fact replaced is the strap value. Nothing in the firmware is
   affected: this file is only ever on the command line of that one host
   object. */
#include "pdl_pins.h"      /* PDL_STATIC_ASSERT + the real board header, in order */

#undef  PDL_AUDIO_GAIN_DB
#define PDL_AUDIO_GAIN_DB 15   /* JP1 2-3 bridged instead of 1-2 */
