# Host-side gfx/font hot-path tests (no ESP-IDF needed; needs only gcc + g++).
#
#   make test    the REAL components/chronolink_hal/src/hal_display_st7796s.c,
#                hal_gfx.c and components/font_engine/src/font_engine.c against
#                the doubles in test_gfx.cpp:
#                  - the ST7796S fill scratch: payload bytes per fill, the
#                    colour cache, the BlitRow invalidation, chunking
#                  - the rect blit: ONE address window per rectangle (CASET,
#                    RASET and RAMWR counted on their own), native RGB565 high
#                    byte first, a column clamp that keeps the row stride, and
#                    the fill-cache invalidation; plus the hal_gfx routing (the
#                    rect path only when the source rows are dense, one BlitRow
#                    per row otherwise)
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
#                  - the hal_gfx failure counters display_manager's recovery
#                    policy reads (run length, lifetime count, last error) and
#                    the "has this panel ever drawn" bit that gates the policy,
#                    against a router that can be told to fail          -> run in CI
#                ... and the SAME suite a second time with
#                -DCHRONOLINK_DEBUG_FORCE_PANEL_FAULT, so the bench fault
#                injection is tested where it exists and proved absent where it
#                does not (nm symbol check on both binaries). An absent panel
#                does not produce router errors, so without that hook the
#                recovery path cannot be reached on a bench at all.
#                Both builds define -DCHRONOLINK_TEST_HOOKS=1, the project's
#                "testing or debugging" macro, because the ST7796S driver's
#                scratch-ownership assert is gated on it. The firmware CI job
#                builds only [env:single_mcu] (no such macro), so this suite is
#                the only place in CI that compiles that block at all.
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
# components/display_manager/include is on the path for one reason: test_gfx.cpp
# includes display_manager.h to read DM_RECOVERY_FAIL_THRESHOLD from the same
# macro the policy uses, instead of hard-coding 8 twice. That include is also a
# standing check that the header compiles with no ESP-IDF and no FreeRTOS header
# -- the property its uint32_t tick-count parameter exists to preserve.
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
INC      = -I$(HAL)/include -I$(HAL)/src -I$(FE)/include -I../components/display_manager/include -Istubs
# -DCHRONOLINK_TEST_HOOKS=1 is the project's "testing or debugging" lever -- the
# plain macro [env:single_mcu_test] adds (platformio.ini:31). The ST7796S driver's
# scratch-ownership assert is gated on it, so passing it here is what keeps that
# block COMPILED and -Wall/-Wextra-checked on every CI run: the firmware CI job
# builds only [env:single_mcu] (firmware-ci.yml:63), where the block is absent by
# design, so without this line nothing in CI would compile it at all.
# Board selection for pdl_pins.h's dispatcher. test_gfx.cpp and
# hal_display_st7796s.c both include board_pins.h -> pdl_pins.h, so the host
# build must pick a board header exactly like the firmware does. This suite
# targets the V4 PCB pin map. No CONFIG_* value is faked: stubs/sdkconfig.h
# still mirrors only the five ST7796S symbols, and -DBOARD_V4 is the same
# board-selection flag the firmware env sets (not a CONFIG_ override).
BOARD_FLAGS = -DBOARD_V4
TH_FLAGS = -DCHRONOLINK_TEST_HOOKS=1
CFLAGS   ?= -std=gnu11 -O2 -Wall -Wextra $(BOARD_FLAGS) $(TH_FLAGS) $(INC)
CXXFLAGS ?= -std=gnu++20 -O2 -Wall -Wextra -fno-exceptions -fno-rtti $(BOARD_FLAGS) $(INC)
OUT ?= build

# Windows: gcc appends .exe even when -o names the file without it, and `nm`
# (unlike the shell) will not add it. Naming the target with the real suffix
# also stops make from relinking the suite on every run.
EXE := $(if $(filter Windows_NT,$(OS)),.exe,)

OBJ = $(OUT)/hal_display_st7796s.o \
      $(OUT)/hal_gfx.o \
      $(OUT)/font_engine.o \
      $(OUT)/chunk4k_driver.o

# Bench fault-injection variant: the same suite and the same sources compiled
# once more with -DCHRONOLINK_DEBUG_FORCE_PANEL_FAULT, into its own subtree so a
# default object is never linked with a different preprocessor state. It lives
# inside $(OUT) so the existing ignore rule and `make clean` already cover it.
# It exists because an absent panel does NOT produce router errors (the ST7796S
# init returns HAL_OK and polled SPI transmits "succeed"), so display_manager's
# recovery path is otherwise untestable -- on a bench or here.
INJ_OUT   = $(OUT)/inject
INJ_FLAGS = -DCHRONOLINK_DEBUG_FORCE_PANEL_FAULT=1
INJ_OBJ   = $(INJ_OUT)/hal_display_st7796s.o \
            $(INJ_OUT)/hal_gfx.o \
            $(INJ_OUT)/font_engine.o \
            $(INJ_OUT)/chunk4k_driver.o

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
$(OUT)/test_gfx$(EXE): test_gfx.cpp $(OBJ) | $(OUT); $(CXX) $(CXXFLAGS) -MMD -MP $^ -o $@ -lm

$(INJ_OUT):; mkdir -p $(INJ_OUT)
$(INJ_OUT)/hal_display_st7796s.o: $(HAL)/src/hal_display_st7796s.c | $(INJ_OUT); $(CC) $(CFLAGS) $(INJ_FLAGS) -MMD -MP -c $< -o $@
$(INJ_OUT)/hal_gfx.o: $(HAL)/src/hal_gfx.c | $(INJ_OUT); $(CC) $(CFLAGS) $(INJ_FLAGS) -MMD -MP -c $< -o $@
$(INJ_OUT)/font_engine.o: $(FE)/src/font_engine.c | $(INJ_OUT); $(CC) $(CFLAGS) $(INJ_FLAGS) -MMD -MP -c $< -o $@
$(INJ_OUT)/chunk4k_driver.o: chunk4k_driver.c chunk4k_probe.h | $(INJ_OUT); $(CC) $(CFLAGS) $(INJ_FLAGS) -MMD -MP -c $< -o $@
$(INJ_OUT)/test_gfx$(EXE): test_gfx.cpp $(INJ_OBJ) | $(INJ_OUT); $(CXX) $(CXXFLAGS) $(INJ_FLAGS) -MMD -MP $^ -o $@ -lm

-include $(DEP) $(INJ_OBJ:.o=.d) $(INJ_OUT)/test_gfx.d

test: $(OUT)/test_gfx$(EXE) $(INJ_OUT)/test_gfx$(EXE)
	@echo "=== gfx/font hot paths (ST7796S fill + rect blit, clip, glyph geometry, tint LUT) ==="
	@$(OUT)/test_gfx$(EXE)
	@echo ""
	@echo "=== same suite, bench fault injection compiled in ==="
	@$(INJ_OUT)/test_gfx$(EXE)
	@echo ""
	@echo "=== symbol check: HAL_GFX_InjectFailures ==="
	@if nm $(OUT)/test_gfx$(EXE) | grep -q HAL_GFX_InjectFailures; then \
	    echo "FAIL: the default build contains HAL_GFX_InjectFailures"; exit 1; fi
	@if ! nm $(INJ_OUT)/test_gfx$(EXE) | grep -q HAL_GFX_InjectFailures; then \
	    echo "FAIL: the injection build is missing HAL_GFX_InjectFailures"; exit 1; fi
	@echo "OK: absent from the default binary, present in the -D..._FORCE_PANEL_FAULT one"

clean:; rm -rf $(OUT)   # $(INJ_OUT) lives inside $(OUT)
.PHONY: all test clean
