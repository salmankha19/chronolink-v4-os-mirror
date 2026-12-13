#ifndef PDL_PINS_H
#define PDL_PINS_H

#include "sdkconfig.h"

/* C/C++ portable static assertion. The board headers use it at file scope and
 * are compiled as C in the firmware and as C++ in the host suites (gfx_font_
 * host_tests compiles board_pins.h with -std=gnu++20, and g++ rejects a bare
 * _Static_assert at file scope). Defined once here, before the board header is
 * pulled in; board_pins.h and the board headers must not carry a second copy. */
#ifndef PDL_STATIC_ASSERT
  #ifdef __cplusplus
    #define PDL_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
  #else
    #define PDL_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
  #endif
#endif

/* Board dispatcher. Exactly one board flag must be set by the PlatformIO
 * environment's build_flags (see platformio.ini and docs/boards.md). The
 * selected board header defines every PDL_PIN_* macro and the golden-reference
 * asserts for that target. Adding a board means a new pdl_pins_<board>.h, a new
 * #elif here, and new env(s) -- never a Kconfig entry. */
#if defined(BOARD_V4) && defined(BOARD_ES3C40P_RIG)
  #error "Multiple boards selected. Exactly one BOARD_* flag must be defined."
#elif defined(BOARD_V4)
  #include "pdl_pins_v4.h"
#elif defined(BOARD_ES3C40P_RIG)
  #include "pdl_pins_es3c40p.h"
#else
  #error "No board selected. Add -D BOARD_V4 or -D BOARD_ES3C40P_RIG to platformio.ini build_flags."
#endif

#endif /* PDL_PINS_H */