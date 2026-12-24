/*
 * driver_rig.c
 *
 * The ES3C40P rig's audio backend, compiled into this binary
 * (-DBOARD_ES3C40P_RIG -> PDL_AUDIO_BACKEND_NONE in pdl_pins_es3c40p.h).
 *
 * Until 2026-12-23 this file was a second compilation of the MAX98357A driver
 * on rig pins: it asserted that a board with no MAX98357A got MAX98357A
 * behaviour (the SD_MODE guard's HAL_ERR_DEV stubs). The MAX98357A is V4-only
 * hardware -- the driver now sits behind
 * #if defined(PDL_AUDIO_BACKEND_MAX98357A) and compiles to nothing here -- so
 * this object includes hal_audio_none.c instead, and the tests drive
 * hal_audio_none_ops DIRECTLY. There is only ONE selector object in this binary
 * and it is built for V4: a second one would define hal_audio_get_ops twice and
 * fail to link.
 *
 * hal_audio_none.c defines ONE symbol -- hal_audio_none_ops -- and no public
 * HAL_Audio_* entry point: the three stubs it used to carry went away with the
 * HIL wrappers that were their only caller (2026-12-23, zero callers). Nothing
 * here therefore needs renaming, and nothing in the suite drives a HAL entry
 * point on the rig. If hal_audio_none.c ever gains a public HAL_Audio_* symbol
 * the link fails on a duplicate symbol with hal_audio_v4.o -- loud, never
 * silent; rename it here the way driver_v4_gain15.c does.
 */

#include "hal_audio_none.c"

/* Probe surface: checks the declaration of hal_audio_none_ops in
   volume_probe.h against the definition above. */
#include "volume_probe.h"

