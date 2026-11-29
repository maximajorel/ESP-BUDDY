// How hard does the loop work when nobody is looking?
//
// This board idles hot, and the honest signal for "idle" is the glass: while the
// backlight is on somebody may be watching the face, so the loop owes them a
// frame and the core stays at the clock the FQBN boots with. Once the auto-off
// timer has turned the glass dark there is no animation to feed, and the same
// work — a console line, an HTTP request, the sensors — can be done in bigger
// steps without the owner noticing.
//
// Two knobs, one rule:
//   * CPU clock: the CPU dominates the SoC's idle heat; 80 MHz is a supported
//     S3 clock and the radio, the timers and the LED's RMT peripheral do not
//     care.
//   * loop delay: the face is paced by its own frame interval (50 ms), so a
//     5 ms tick is already finer than anything visible; while the glass is dark
//     the HTTP server is the only thing that needs the loop, and 50 ms is still
//     an immediate answer for a panel request.
//
// Pure and header-only so `tools/power_policy_test.cpp` pins it without a board.
#pragma once

#include <stdint.h>

// The clock the FQBN in INSTALL.md §3 asks for, kept while the glass is lit.
#define POWER_CPU_AWAKE_MHZ 240
// The idle clock. Not lower on purpose: WiFi, TLS and the RMT LED are happier
// with headroom, and 80 MHz is still a large cut.
#define POWER_CPU_DARK_MHZ 80

// One pass per 5 ms: 200 a second, four times finer than a face frame.
#define POWER_LOOP_AWAKE_MS 5
// A dark glass needs the loop for the panel, the sensors and the bridge only.
#define POWER_LOOP_DARK_MS 50

static inline uint16_t powerCpuMhz(bool glassAwake) {
  return glassAwake ? (uint16_t)POWER_CPU_AWAKE_MHZ : (uint16_t)POWER_CPU_DARK_MHZ;
}

static inline uint16_t powerLoopDelayMs(bool glassAwake) {
  return glassAwake ? (uint16_t)POWER_LOOP_AWAKE_MS
                    : (uint16_t)POWER_LOOP_DARK_MS;
}
