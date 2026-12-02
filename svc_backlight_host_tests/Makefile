# Host-side svc_backlight tests (no ESP-IDF needed; needs only gcc + g++).
#
#   make test    AUTO curve + monotonicity, 101 % rejection, boot level,
#                dim/brighten at <= 1 % per tick, 3 % deadband hold,
#                auto -> manual seed, manual instant apply, dead-sensor hold,
#                stale-ramp-on-entry                            -> run in CI
#   make clean
#
# The REAL components/svc_backlight/src/svc_backlight.c is compiled here (as C)
# and linked against the doubles in test_backlight.cpp -- this harness holds no
# copy of the policy, so a change to the curve, the ramp or the deadband is
# tested rather than duplicated.
#
# stubs/ supplies only what ESP-IDF would: esp_err.h, esp_log.h and the
# FreeRTOS task/mutex/notification calls. backlight_api.h, sensor_api.h and
# svc_config.h are the real component headers, so the struct fields the service
# reads (backlight_percent, auto_brightness) are checked against the schema.
#
# Same shape as prayer_host_tests/Makefile: -C <dir>, OUT=build, no scripts.
COMP ?= ../components/svc_backlight
HIL  ?= ../components/hil
CFG  ?= ../components/svc_config
CC   ?= gcc
CXX  ?= g++
CFLAGS   ?= -std=gnu11 -O2 -Wall -Wextra \
            -I$(COMP)/include -I$(HIL)/include -I$(CFG)/include -Istubs
CXXFLAGS ?= -std=gnu++20 -O2 -Wall -Wextra -fno-exceptions -fno-rtti \
            -I$(COMP)/include -I$(HIL)/include -I$(CFG)/include -Istubs
OUT ?= build

all: test
$(OUT):; mkdir -p $(OUT)
$(OUT)/svc_backlight.o: $(COMP)/src/svc_backlight.c $(COMP)/include/svc_backlight.h | $(OUT); $(CC) $(CFLAGS) -c $< -o $@
$(OUT)/test_backlight: test_backlight.cpp $(OUT)/svc_backlight.o | $(OUT); $(CXX) $(CXXFLAGS) $^ -o $@ -lm

test: $(OUT)/test_backlight
	@echo "=== svc_backlight (curve, ramp, deadband, AUTO <-> MANUAL) ==="
	@$(OUT)/test_backlight

clean:; rm -rf $(OUT)
.PHONY: all test clean
