# Host-side audio HAL tests (no ESP-IDF needed; needs only gcc + g++).
#
#   make test    the REAL components/chronolink_hal/src/hal_audio_max98357a.c,
#                compiled THREE times (12 dB, 15 dB, and SD_MODE strapped to
#                -1; all three -DBOARD_V4) plus the rig's real
#                hal_audio_es8311.c once (-DBOARD_ES3C40P_RIG), plus the
#                board-agnostic I2S plumbing the drivers call
#                (components/chronolink_hal/src/hal_audio_i2s.c, compiled ONCE
#                -- it includes no board header, so every driver copy that uses
#                it shares it, exactly as the firmware does) and the ONE
#                selector object (hal_audio_selector.c, -DBOARD_V4), linked
#                against the doubles in test_volume.cpp:
#                  - 12 dB JP1 strap (-DBOARD_V4, the shipped V4 default): the
#                    ceiling is 19074 (-4.7 dBFS), Init re-arms it, 0 % is
#                    exactly zero, 50 % is half the ceiling, 100 % is the
#                    ceiling and never digital full scale, >100 % is clamped,
#                    a null buffer is HAL_ERR_DEV, the multiply matches
#                    floor(x*g/32768 + 0.5) on edges and 3000 random samples,
#                    x and -x stay within one count, and the in-place batch
#                    leaves its neighbours untouched            -> run in CI
#                  - 15 dB JP1 strap (driver_v4_gain15.c + stubs/gain15):
#                    the ceiling follows PDL_AUDIO_GAIN_DB to 13503 (-7.7 dBFS)
#                  - SD_MODE strapped / not under firmware control
#                    (driver_v4_nosd.c + stubs/nosd, PDL_PIN_AUDIO_SD_MODE = -1):
#                    the volume block is compiled out, set_volume is HAL_ERR_DEV
#                    and play() REFUSES a valid buffer, byte-identical, with
#                    nothing reaching the I2S seam. This copy is never
#                    initialised -- hal_audio_i2s.c is one shared channel.
#                  - the ES3C40P rig's ES8311 backend (-DBOARD_ES3C40P_RIG,
#                    driver_rig.c includes hal_audio_es8311.c). Since 2026-12-26
#                    the codec is the VENDOR stack (espressif/esp_codec_dev), so
#                    stubs/esp_codec_dev*.h + the doubles in test_volume.cpp
#                    stand that whole API in and the suite pins the WRAPPER: the
#                    chip-id probe reads 0xFD/0xFE before the vendor stack is
#                    created and a mismatch creates none of it; the codec
#                    configuration (DAC, pa_pin -1, use_mclk, hw_gain 5.0/3.3),
#                    the open stream (16 bit / 1 channel / 44100 / 256), the
#                    channel the driver creates itself (pins, 44.1 kHz, MONO
#                    slots, left disabled); the order probe -> codec -> data
#                    interface -> open -> ceiling -> amp LOW -> T_D (>= 100 ms);
#                    the volume percentage passed through and clamped, refused
#                    while the output is closed, 0 % muting too; the mono buffer
#                    written unchanged and chunked (no scaling, no upmix); the
#                    control adapter routing every vendor register access to
#                    HAL_I2C_Write() / HAL_I2C_Read(); and the stop order (mute,
#                    gate HIGH, close, free, delete the channel).
#   and, for the dispatch layer: hal_audio_get_ops() on V4 resolves to a
#   non-NULL table named MAX98357A whose entries ARE the public HAL symbols
#   (pointer identity, no thunks) and whose dispatch agrees with a direct HAL
#   call; for the shared plumbing: V4 hands it mclk_pin = I2S_GPIO_UNUSED,
#   din stays unused and the slots are MONO, while a direct
#   hal_audio_i2s_start() with mclk_pin = 4 is seen as 4 at the seam.
#   make clean
#
# Two things are double-covered here, both at the I2S/GPIO seam: the doubles
# record the pins, the clock and the amplifier gate the driver asked for, and
# HAL_Audio_ApplyVolume() itself never reaches them -- the volume path is pure
# C arithmetic inside the driver.
#
# stubs/ supplies only what ESP-IDF / the managed components would: esp_err.h,
# esp_log.h, driver/gpio.h, driver/i2s_std.h, freertos/{FreeRTOS,task}.h, the
# espressif/esp_codec_dev 1.x headers the rig driver includes (esp_codec_dev.h,
# esp_codec_dev_defaults.h, esp_codec_dev_types.h, esp_codec_dev_vol.h,
# es8311_codec.h, audio_codec_*_if.h), and a sdkconfig.h that defines
# NOTHING -- this path reads no CONFIG_* symbol, and a fake one would let the
# suite pass with a configuration the firmware does not build.
#
# stubs/gain15/gain_override_15db.h is force-included into driver_v4_gain15.o
# only: it pulls in the real dispatcher and then changes the one schematic fact
# the 15 dB build exists to exercise (PDL_AUDIO_GAIN_DB). It defines no pin, and
# no other object sees it. stubs/nosd/nosd_override.h is the same shape for the
# third copy: the real board header (golden asserts included) first, then
# PDL_PIN_AUDIO_SD_MODE = -1.
#
# The driver sources are #included by the three extra copies (driver_v4_gain15.c,
# driver_v4_nosd.c and driver_rig.c) so all of them live in one binary, which is why $(HAL)/src
# is on the include path: `make
# HAL=<temp>/chronolink_hal` builds the negative control out of a scratch copy
# of the component.
#
# Same shape as gfx_font_host_tests/Makefile, svc_backlight_host_tests/Makefile
# and display_faces_host_tests/Makefile: -C <dir>, OUT=build, no scripts.
HAL ?= ../components/chronolink_hal
CC   ?= gcc
CXX  ?= g++
INC       = -I$(HAL)/include -I$(HAL)/src -Istubs
# The 15 dB build force-includes the override: pdl_pins.h includes its board
# header with quotes from the same directory, so a same-named shadow header on
# the include path can never win (gcc looks next to the including file first).
GAIN15_FLAGS = -include stubs/gain15/gain_override_15db.h
# The no-SD_MODE build: the same shape, for the pin sentinel the refusal test
# needs (apply fails on a valid buffer).
NOSD_FLAGS = -include stubs/nosd/nosd_override.h
BOARD_FLAGS = -DBOARD_V4
# No board flag in the base flags: pdl_pins.h refuses a translation unit that
# names two boards, and the rig object is built from the same directory. V4 is
# therefore named on the two V4 rules and on the link, the rig on its own rule.
CFLAGS   ?= -std=gnu11 -O2 -Wall -Wextra $(INC)
CXXFLAGS ?= -std=gnu++20 -O2 -Wall -Wextra -fno-exceptions -fno-rtti $(INC)
OUT ?= build

# Windows: gcc appends .exe even when -o names the file without it, and naming
# the target with the real suffix stops make relinking the suite on every run.
EXE := $(if $(filter Windows_NT,$(OS)),.exe,)

OBJ = $(OUT)/hal_audio_v4.o \
      $(OUT)/hal_audio_i2s.o \
      $(OUT)/hal_audio_selector.o \
      $(OUT)/driver_v4_gain15.o \
      $(OUT)/driver_v4_nosd.o \
      $(OUT)/driver_rig.o

# Header dependencies: without these, editing a stub (stubs/*.h is how this
# suite intercepts ESP-IDF) leaves the old .o in place. -MMD/-MP is plain gcc
# and works the same on Linux and MSYS2.
DEP = $(OBJ:.o=.d) $(OUT)/test_volume.d

all: test
$(OUT):; mkdir -p $(OUT)

# The shipped configuration: the real driver, unmodified, as C.
$(OUT)/hal_audio_v4.o: $(HAL)/src/hal_audio_max98357a.c | $(OUT); $(CC) $(CFLAGS) $(BOARD_FLAGS) -MMD -MP -c $< -o $@
# The I2S plumbing the driver calls. Built with NO board flag on purpose: it
# includes no board header, and one object serves all three driver copies (one
# channel exists in the firmware too). The channel/pin/rate doubles it reaches
# are the test_volume.cpp ones, so the I2S seam is faked, not replaced.
$(OUT)/hal_audio_i2s.o: $(HAL)/src/hal_audio_i2s.c | $(OUT); $(CC) $(CFLAGS) -MMD -MP -c $< -o $@
# The selector: ONE object, built for V4, so hal_audio_get_ops() resolves to the
# MAX98357A table in this binary and the dispatch test has something to call.
# There is deliberately NO second selector object for the rig -- two would both
# define hal_audio_get_ops and fail to link. The rig's backend is therefore
# driven directly (rig_HAL_Audio_* / rig_hal_audio_es8311_ops in driver_rig.c).
$(OUT)/hal_audio_selector.o: $(HAL)/src/hal_audio_selector.c | $(OUT); $(CC) $(CFLAGS) $(BOARD_FLAGS) -MMD -MP -c $< -o $@
$(OUT)/driver_v4_gain15.o: driver_v4_gain15.c volume_probe.h stubs/gain15/gain_override_15db.h | $(OUT); $(CC) $(CFLAGS) $(BOARD_FLAGS) $(GAIN15_FLAGS) -MMD -MP -c $< -o $@
$(OUT)/driver_v4_nosd.o: driver_v4_nosd.c volume_probe.h stubs/nosd/nosd_override.h | $(OUT); $(CC) $(CFLAGS) $(BOARD_FLAGS) $(NOSD_FLAGS) -MMD -MP -c $< -o $@
$(OUT)/driver_rig.o: driver_rig.c volume_probe.h | $(OUT); $(CC) $(CFLAGS) -DBOARD_ES3C40P_RIG -MMD -MP -c $< -o $@
# Inputs are named explicitly instead of $^: -MMD writes build/test_volume.d,
# -include $(DEP) turns those headers into prerequisites, and $^ would then hand
# .h files to g++ as sources (it parses them as precompiled headers and fails).
# Naming them keeps the header tracking and keeps the link line stable.
$(OUT)/test_volume$(EXE): test_volume.cpp $(OBJ) | $(OUT); $(CXX) $(CXXFLAGS) $(BOARD_FLAGS) -MMD -MP test_volume.cpp $(OBJ) -o $@ -lm

-include $(DEP)

test: $(OUT)/test_volume$(EXE)
	@$(OUT)/test_volume$(EXE)

clean:; rm -rf $(OUT)
.PHONY: all test clean
