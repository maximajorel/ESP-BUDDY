// Host-side test for the idle power policy.
//
//   g++ -std=c++17 -O1 -I esp32_gadget tools/power_policy_test.cpp -o /tmp/ppt && /tmp/ppt
//
// The glass is the honest signal: while it is lit somebody may be looking at it,
// so the loop owes them a frame and the core runs at full speed. While it is
// dark nothing is being watched, and that is exactly the idle state the owner
// complained about: the same work can be done slower, in bigger steps.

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
  printf("-- while the glass is lit the core keeps the full clock\n");
  checkInt("awake keeps 240 MHz", powerCpuMhz(true), POWER_CPU_AWAKE_MHZ);
  checkInt("awake polls the loop every 5 ms", powerLoopDelayMs(true),
           POWER_LOOP_AWAKE_MS);

  printf("-- a dark glass is the idle state: cheaper on both knobs\n");
  checkInt("dark drops the core to 80 MHz", powerCpuMhz(false),
           POWER_CPU_DARK_MHZ);
  checkInt("dark sleeps the loop 50 ms per pass", powerLoopDelayMs(false),
           POWER_LOOP_DARK_MS);
  checkBool("dark is strictly cheaper on the CPU", powerCpuMhz(false) < powerCpuMhz(true));
  checkBool("dark is strictly lazier in the loop",
            powerLoopDelayMs(false) > powerLoopDelayMs(true));

  printf("-- the numbers must be usable by the chip, not just consistent\n");
  const uint16_t cpu = powerCpuMhz(false);
  checkBool("the dark clock is one the S3 supports",
            cpu == 80 || cpu == 160 || cpu == 240);
  checkBool("the awake clock is the one the board boots with",
            powerCpuMhz(true) == 240);
  // The panel is served from this loop: a request may not wait longer than a
  // human notices, and 100 ms is the ceiling that still feels immediate.
  checkBool("the dark delay still answers the panel promptly",
            powerLoopDelayMs(false) <= 100);

  printf("\n%s (%d failures)\n", g_failures == 0 ? "PASSED" : "FAILED",
         g_failures);
  return g_failures == 0 ? 0 : 1;
}
