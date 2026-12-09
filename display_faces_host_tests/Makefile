# Host-side display_faces tests (no ESP-IDF needed; needs only gcc + g++).
#
#   make test    registry + face 0: geometry (landscape and portrait), the three
#                bake pages, the tick frame and its command budget, the split
#                draw keys, and the generated lattice asset     -> run in CI
#   make assets  regenerate src/face_assets.c (needs python; see the component)
#   make clean
#
# The REAL component sources are compiled here (as C) and linked against
# test_face0.cpp -- this harness holds no copy of the layout, so a change to the
# design is tested rather than duplicated.
#
# There is no stubs/ directory, and that is the point of the component: a face
# only fills dm_frame_t descriptors, and display_manager.h / hal_gfx.h are
# header-only for everything a face uses (the dm_cmd_* builders and
# HAL_GFX_ColorFromRGB). Nothing under test includes an ESP-IDF header, so
# nothing here has to imitate one. That holds with the truncation guard on too:
# its only includes are the freestanding <assert.h> and <string.h>.
#
# Same shape as prayer_host_tests/Makefile and svc_backlight_host_tests/Makefile:
# -C <dir>, OUT=build, no scripts.
DF  ?= ../components/display_faces
DM  ?= ../components/display_manager
HAL ?= ../components/chronolink_hal
CC  ?= gcc
CXX ?= g++
INC      = -I$(DF)/include -I$(DF)/src -I$(DM)/include -I$(HAL)/include
# -DCHRONOLINK_TEST_HOOKS=1 is the project's "testing or debugging" lever -- the
# plain macro [env:single_mcu_test] adds, and the one B7 gated the ST7796S
# scratch-ownership assert on. Here it compiles the truncation guard in
# dm_copy_text() (display_manager.h), so a face that hands the display manager a
# line longer than 31 characters fails on this suite instead of quietly shipping
# a cut-off one. This suite is the only place in CI that *executes* that guard:
# face 0 is the tree's biggest text producer, and the firmware CI job builds only
# [env:single_mcu] (firmware-ci.yml:63), where the guard is absent by design.
TH_FLAGS = -DCHRONOLINK_TEST_HOOKS=1
CFLAGS   ?= -std=gnu11 -O2 -Wall -Wextra $(TH_FLAGS) $(INC)
CXXFLAGS ?= -std=gnu++20 -O2 -Wall -Wextra -fno-exceptions -fno-rtti $(INC)
OUT ?= build

OBJ = $(OUT)/display_faces.o \
      $(OUT)/face0_parchment.o \
      $(OUT)/face_assets.o

all: test
$(OUT):; mkdir -p $(OUT)
$(OUT)/%.o: $(DF)/src/%.c | $(OUT); $(CC) $(CFLAGS) -c $< -o $@
$(OUT)/test_face0: test_face0.cpp $(OBJ) | $(OUT); $(CXX) $(CXXFLAGS) $^ -o $@

test: $(OUT)/test_face0
	@echo "=== display_faces (face 0: parchment) ==="
	@$(OUT)/test_face0

assets:; python ../scripts/gen_face_assets.py

clean:; rm -rf $(OUT)
.PHONY: all test assets clean
