#pragma once
/* HOST-TEST OVERRIDE used ONLY by the third compilation of the MAX98357A
   driver (driver_v4_nosd.c). It is force-included with -include and it is the
   only file that ever says a V4 board's SD_MODE is not under firmware control.

   Why it exists: the driver's whole volume block (AUDIO_VOLUME_MAX_Q15,
   s_volume_q15, HAL_Audio_SetVolume(), HAL_Audio_ApplyVolume()) sits behind
   `#if defined(PDL_PIN_AUDIO_SD_MODE) && PDL_PIN_AUDIO_SD_MODE >= 0`, so on the
   shipped 12 dB build HAL_Audio_ApplyVolume() can only fail for pcm == NULL.
   The refusal branch of HAL_Audio_Play() for a VALID buffer is only reachable
   on a board whose SD_MODE is strapped (tied to VDD, pin = -1) -- a real
   MAX98357A configuration, so the build is real and not a fiction.

   Why -include instead of a shadow header: same reason as gain15 --
   pdl_pins.h includes pdl_pins_v4.h with quotes from its own directory, so a
   same-named shadow on the include path can never win. Force-including this
   file first puts the override ahead of the dispatcher.

   It defines NO pin value of its own and no capability: pdl_pins.h is pulled
   in first, so the golden-reference asserts in pdl_pins_v4.h are evaluated
   against the real pin map (including SD_MODE == 2), and only then is that one
   symbol replaced by its "not under firmware control" sentinel. Nothing in the
   firmware is affected: this file is on the command line of that one host
   object. */
#include "pdl_pins.h"      /* real board header + its golden asserts, in order */

#undef  PDL_PIN_AUDIO_SD_MODE
#define PDL_PIN_AUDIO_SD_MODE (-1)   /* SD_MODE strapped, firmware cannot drive it */
