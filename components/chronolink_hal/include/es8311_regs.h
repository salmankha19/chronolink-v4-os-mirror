/*
 * es8311_regs.h
 *
 * ChronoLink V4 OS — ES8311: the I2C address and the chip-id pair.
 *
 * SINCE 2026-12-26 THIS HEADER IS NO LONGER THE REGISTER MAP. The register
 * sequence (clock manager, SDP_IN, the analog power-up, the DAC volume) belongs
 * to espressif/esp_codec_dev's ES8311 driver (components/chronolink_hal/
 * idf_component.yml), which hal_audio_es8311.c adopted; the hand-rolled table
 * that used this header's bit fields is gone. What is left are the two facts
 * the HAL itself still uses, and they are datasheet facts, not ChronoLink
 * choices -- no board fact and no derived value belongs in this header:
 *
 *   components/chronolink_hal/src/hal_audio_es8311.c  the liveness probe
 *                                                     (0xFD / 0xFE)
 *   components/audio_test/src/audio_test.c            the bench tool
 *                                                     (audio_peek, READ-ONLY)
 *
 * The vendor driver does NOT probe the chip id -- it writes its sequence and
 * reports success on anything that ACKs at 0x18 -- so the probe, and therefore
 * this header, stays.
 *
 * Copyright (c) 2026 ChronoLink Project
 */
#pragma once

/* I2C slave address: ES8311 DS 3.2 item 16 (p20). 7-bit, the form
   HAL_I2C_Read() / HAL_I2C_Write() take. */
#define ES8311_I2C_ADDR            0x18

/* ---- chip identification (read-only) ------------------------------------ */
#define ES8311_REG_FD_CHIPID1      0xFD   /* DS: 0x83                       */
#define ES8311_REG_FE_CHIPID2      0xFE   /* DS: 0x11                       */
#define ES8311_CHIPID1_EXPECTED    0x83
#define ES8311_CHIPID2_EXPECTED    0x11
