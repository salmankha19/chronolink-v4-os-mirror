/*
 * hal_audio_selector.c
 *
 * ChronoLink V4 OS — per-board audio backend selection
 *
 * Copyright (c) 2026 ChronoLink Project
 *
 * One board has exactly one audio backend, named by the board header
 * (pdl_pins_v4.h: PDL_AUDIO_BACKEND_MAX98357A; pdl_pins_es3c40p.h:
 * PDL_AUDIO_BACKEND_ES8311). The macros are a board fact, like every PDL_PIN_*
 * and PDL_HAS_*: never a Kconfig entry, never a build flag, never a second
 * source (docs/boards.md, docs/CONFIGURATION_RULES.md).
 *
 * This file is the ONLY place the backend tables are named. They are not
 * declared in hal_audio.h: the public contract is the coarse verb list
 * (hal_audio_ops_t) plus hal_audio_get_ops(), and the table behind it is
 * selector-internal. hal_audio_get_ops() returns the address of a const table,
 * so it is a link-time constant -- no caching, no NULL check at the call site.
 *
 * Adding a backend means: one new term in the sum below, one new
 * PDL_AUDIO_BACKEND_* in the board header that selects it, one extern, and one
 * branch in hal_audio_get_ops(). Nothing else in the tree changes, because
 * callers go through the table. There is deliberately NO branch here for a
 * backend that does not exist, and none for a generic "no audio" stub: the
 * ES8311 backend that used to be ROADMAP Phase 3 follow-up B landed on
 * 2026-12-24 (branch feat/audio-es8311-backend) and the rig's
 * PDL_AUDIO_BACKEND_NONE (hal_audio_none.c) was removed with it -- no board
 * selected it any more, so it was dead weight in every image (the selector,
 * the component's CMakeLists and the host suite all carried it).
 */
#include "pdl_pins.h"     /* the board header, hence PDL_AUDIO_BACKEND_* */
#include "hal_audio.h"

/* Exactly one backend per image. A board header that selects neither (a new
   board that forgot to say) or both (a copy-paste between two headers) stops
   the build here instead of linking whichever driver happened to be listed
   first. */
#if (defined(PDL_AUDIO_BACKEND_MAX98357A) + defined(PDL_AUDIO_BACKEND_ES8311)) != 1
#error "exactly one PDL_AUDIO_BACKEND_* must be defined"
#endif

/* The backend tables. Defined by the backend's own source file, declared here
   and nowhere else; each is visible only to the build that links it. */
#if defined(PDL_AUDIO_BACKEND_MAX98357A)
extern const hal_audio_ops_t hal_audio_max98357a_ops;   /* hal_audio_max98357a.c */
#elif defined(PDL_AUDIO_BACKEND_ES8311)
extern const hal_audio_ops_t hal_audio_es8311_ops;      /* hal_audio_es8311.c    */
#endif

const hal_audio_ops_t *hal_audio_get_ops(void)
{
#if defined(PDL_AUDIO_BACKEND_MAX98357A)
    return &hal_audio_max98357a_ops;
#elif defined(PDL_AUDIO_BACKEND_ES8311)
    return &hal_audio_es8311_ops;
#endif
}
