// How hard does the loop wake when nobody is looking?
//
// This board idles hot, and the honest signal for "idle" is the glass: while the
// backlight is on somebody may be watching the face, so the loop owes them a
// frame. Once the auto-off timer has turned the glass dark there is no animation
// to feed, and the same work — a console line, an HTTP request, the sensors —
// can be done in bigger steps without the owner noticing.
//
// The loop delay is the knob. The face is paced by its own frame interval
// (50 ms), so a 5 ms tick is already finer than anything visible; while the glass
// is dark the HTTP server is the only thing that needs the loop, and 50 ms is
// still an immediate answer for a panel request.
//
// The CPU clock was a second knob here and it is gone: `setCpuFrequencyMhz(80)`
// at the moment the glass slept dropped the board off USB and it stopped
// answering until it was unplugged. The USB Serial/JTAG clock comes from the same
// PLL, which is the same class of trap as `temperatureRead()`. Heat is bought
// with frames and radio time, not by reclocking a live USB.
//
// Pure and header-only so `tools/power_policy_test.cpp` pins it without a board.
#pragma once

#include <stdint.h>

// One pass per 5 ms: 200 a second, four times finer than a face frame.
#define POWER_LOOP_AWAKE_MS 5
// A dark glass needs the loop for the panel, the sensors and the bridge only.
#define POWER_LOOP_DARK_MS 50

static inline uint16_t powerLoopDelayMs(bool glassAwake) {
  return glassAwake ? (uint16_t)POWER_LOOP_AWAKE_MS
                    : (uint16_t)POWER_LOOP_DARK_MS;
}
