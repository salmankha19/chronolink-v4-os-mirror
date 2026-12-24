/*
 * hal_audio_none.c
 *
 * ChronoLink V4 OS — audio backend for a board with no output path this
 * firmware can drive (PDL_AUDIO_BACKEND_NONE, the ES3C40P rig).
 *
 * Copyright (c) 2026 ChronoLink Project
 *
 * This is not a broken driver; it is the honest statement that the board has
 * no amplifier backend in the tree. Every verb fails: HAL_ERR_DEV, nothing
 * started, nothing touched. Returning HAL_OK from a call that does nothing is
 * forbidden (Constitution section 12), and svc_audio treats the failure as
 * "no adhan on this board" and skips the playback (it publishes
 * EVENT_AUDIO_ERROR, stage=HAL_INIT).
 *
 * Exactly ONE log line, on output_start(): that is the one call per playback
 * svc_audio makes first, and svc_audio already reports the failure through
 * EVENT_AUDIO_ERROR. Everything else is silent, so a per-buffer call
 * (apply_volume ~38/s, play per chunk) cannot flood the console.
 *
 * No static state and no one-shot flag: nothing here remembers anything, so
 * there is nothing to reset between playbacks and nothing to be stale. The log
 * tag is a literal for the same reason -- this translation unit has no
 * data at all.
 *
 * The table is the WHOLE contribution: there are no public HAL_Audio_* stubs
 * here. The three non-vtable entry points (HAL_Audio_Init / _Deinit /
 * _AmpSetEnabled) were stubbed here only while the HIL still wrapped them, and
 * those wrappers had zero callers and are gone (2026-12-23). Nothing in the
 * tree names a HAL_Audio_* symbol on a NONE board, so a stub would be dead
 * code pretending to be a contract.
 */
#include "hal_audio.h"
#include "esp_log.h"

static hal_status_t none_output_start(void)
{
    ESP_LOGW("HAL_AUDIO", "no audio backend on this board (PDL_AUDIO_BACKEND_NONE) "
                          "-- output not started");
    return HAL_ERR_DEV;
}

static hal_status_t none_output_stop(void)
{
    /* Nothing was ever started, so there is nothing to stop; still not a
       success, because a caller checking the result must not conclude that an
       output is now down. */
    return HAL_ERR_DEV;
}

static hal_status_t none_play(const int16_t *pcm, size_t samples)
{
    (void)pcm;
    (void)samples;
    return HAL_ERR_DEV;
}

static hal_status_t none_set_volume(uint8_t pct)
{
    (void)pct;
    return HAL_ERR_DEV;
}

static hal_status_t none_apply_volume(int16_t *pcm, size_t samples)
{
    /* The buffer is left EXACTLY as passed: no half-applied scale. */
    (void)pcm;
    (void)samples;
    return HAL_ERR_DEV;
}

const hal_audio_ops_t hal_audio_none_ops = {
    .name         = "NONE",
    .output_start = none_output_start,
    .output_stop  = none_output_stop,
    .play         = none_play,
    .set_volume   = none_set_volume,
    .apply_volume = none_apply_volume,
};
