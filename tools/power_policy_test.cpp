// Host-side test for the idle power policy.
//
//   g++ -std=c++17 -O1 -I esp32_gadget tools/power_policy_test.cpp -o /tmp/ppt && /tmp/ppt
//
// The glass is the honest signal: while it is lit somebody may be looking at it,
// so the loop owes them a frame and polls four times faster than a face frame.
// While it is dark nothing is being watched, and that is exactly the idle state
// the owner complained about: the same work can be done in bigger steps.
//
// There is deliberately no CPU-clock knob here. Reclocking the chip while the USB
// Serial/JTAG was live dropped the board off USB, so heat is bought with frames
// and radio time, not with the PLL. This test pins that the policy only touches
// the loop delay.

#include <cstdio>

#include "power_policy.h"

static int g_failures = 0;

static void checkInt(const char *what, long got, long want) {
  if (got != want) {
    printf("FAIL %-58s got=%ld want=%ld\n", what, got, want);
    g_failures++;
  } else {
    printf("ok   %-58s %ld\n", what, got);
  }
}

static void checkBool(const char *what, bool got) {
  if (!got) {
    printf("FAIL %s\n", what);
    g_failures++;
  } else {
    printf("ok   %s\n", what);
  }
}

int main() {
  printf("-- while the glass is lit the loop keeps its 5 ms answer\n");
  checkInt("awake polls the loop every 5 ms", powerLoopDelayMs(true),
           POWER_LOOP_AWAKE_MS);

  printf("-- a dark glass is the idle state: bigger steps\n");
  checkInt("dark sleeps the loop 50 ms per pass", powerLoopDelayMs(false),
           POWER_LOOP_DARK_MS);
  checkBool("dark is strictly lazier in the loop",
            powerLoopDelayMs(false) > powerLoopDelayMs(true));
  // The panel is served from this loop: a request may not wait longer than a
  // human notices, and 100 ms is the ceiling that still feels immediate.
  checkBool("the dark delay still answers the panel promptly",
            powerLoopDelayMs(false) <= 100);

  printf("-- the numbers are not accidental\n");
  checkBool("the awake delay is finer than a face frame",
            powerLoopDelayMs(true) <= 50);
  checkBool("the dark delay is at least one face frame",
            powerLoopDelayMs(false) >= 50);

  printf("\n%s (%d failures)\n", g_failures == 0 ? "PASSED" : "FAILED",
         g_failures);
  return g_failures == 0 ? 0 : 1;
}
