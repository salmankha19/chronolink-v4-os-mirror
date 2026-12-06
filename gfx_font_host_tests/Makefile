# Host-side gfx/font hot-path tests (no ESP-IDF needed; needs only gcc + g++).
#
#   make test    the REAL components/chronolink_hal/src/hal_display_st7796s.c,
#                hal_gfx.c and components/font_engine/src/font_engine.c against
#                the doubles in test_gfx.cpp:
#                  - the ST7796S fill scratch: payload bytes per fill, the
#                    colour cache, the BlitRow invalidation, chunking
#                  - HAL_GFX clip rects, checked pixel by pixel against an
#                    unclipped render
#                  - MONO_1BPP glyph_w % 8 rejection and 256-byte glyph
#                    offsets (32x64), 8x8 control
#                  - the tint LUT against the per-pixel blend it replaced,
#                    bit for bit, for all 65536 source values, at dst_w == g->w
#                    and at dst_w != g->w (the hoisted column map), and across
#                    two calls with different (fg, bg) pairs          -> run in CI
#                  - the cache invalidations in ensure_fill_dma_buf() and
#                    Deinit(): individually redundant, jointly load-bearing
#   make clean
#
# Three doubles, at three seams, all described at the top of test_gfx.cpp:
#   HAL_Display_*  -> a RAM framebuffer, so hal_gfx's clipping can be compared
#                     pixel by pixel with the same scene unclipped;
#   SPI/GPIO       -> a capture, so the driver's own init sequence and fill loop
#                     run for real and only the bytes that cross the "bus" are
#                     counted;
#   heap           -> a registry that poisons every block, so the fill scratch
#                     can be read back and its STORE count asserted (the byte
#                     capture cannot see that), and so an allocation failure can
#                     be forced to reach ensure_fill_dma_buf()'s realloc path.
#                     See test_fill_store_count() / test_fill_scratch_replacement().
#
# stubs/ supplies only what ESP-IDF would: esp_err.h, esp_log.h, esp_heap_caps.h,
# driver/gpio.h, driver/spi_master.h, freertos/{FreeRTOS,task}.h and a
# sdkconfig.h that mirrors Kconfig's defaults for the five CHRONOLINK_HAL_ST7796S_*
# symbols the driver reads (so host and firmware take the same path) and defines
# nothing else (so pdl_pins.h resolves the real pin map instead of this machine's
# ESP-IDF configuration, and nothing can be faked with a CONFIG_* define).
#
# chunk4k_driver.c is a second compilation of the same driver source with
# CONFIG_..._DMA_CHUNK_KB=4, linked next to the 8 KB one, so the suite can prove
# the Kconfig derivation is live rather than assumed -- see
# test_chunk_config_wiring(). It is why $(HAL)/src is on the include path: that
# file #includes the driver by name, so `make HAL=<temp>/chronolink_hal` builds
# the negative control out of a scratch copy of the component.
#
# Same shape as svc_backlight_host_tests/Makefile and
# display_faces_host_tests/Makefile: -C <dir>, OUT=build, no scripts.
HAL ?= ../components/chronolink_hal
FE  ?= ../components/font_engine
CC  ?= gcc
CXX ?= g++
INC      = -I$(HAL)/include -I$(HAL)/src -I$(FE)/include -Istubs
CFLAGS   ?= -std=gnu11 -O2 -Wall -Wextra $(INC)
CXXFLAGS ?= -std=gnu++20 -O2 -Wall -Wextra -fno-exceptions -fno-rtti $(INC)
OUT ?= build

OBJ = $(OUT)/hal_display_st7796s.o \
      $(OUT)/hal_gfx.o \
      $(OUT)/font_engine.o \
      $(OUT)/chunk4k_driver.o

# Header dependencies: without these, editing a stub (stubs/*.h is how this
# suite intercepts ESP-IDF) leaves the old .o in place, and the suite silently
# links a driver built against different declarations. -MMD/-MP is plain gcc and
# works the same on Linux and MSYS2.
DEP = $(OBJ:.o=.d) $(OUT)/test_gfx.d

all: test
$(OUT):; mkdir -p $(OUT)
$(OUT)/hal_display_st7796s.o: $(HAL)/src/hal_display_st7796s.c | $(OUT); $(CC) $(CFLAGS) -MMD -MP -c $< -o $@
$(OUT)/hal_gfx.o: $(HAL)/src/hal_gfx.c | $(OUT); $(CC) $(CFLAGS) -MMD -MP -c $< -o $@
$(OUT)/font_engine.o: $(FE)/src/font_engine.c | $(OUT); $(CC) $(CFLAGS) -MMD -MP -c $< -o $@
$(OUT)/chunk4k_driver.o: chunk4k_driver.c chunk4k_probe.h | $(OUT); $(CC) $(CFLAGS) -MMD -MP -c $< -o $@
$(OUT)/test_gfx: test_gfx.cpp $(OBJ) | $(OUT); $(CXX) $(CXXFLAGS) -MMD -MP $^ -o $@ -lm

-include $(DEP)

test: $(OUT)/test_gfx
	@echo "=== gfx/font hot paths (ST7796S fill, clip, glyph geometry, tint LUT) ==="
	@$(OUT)/test_gfx

clean:; rm -rf $(OUT)
.PHONY: all test clean
