// Host-side test for the small HUD clock formatter on Sofía's face.
//
//   g++ -std=c++17 -O1 -I esp32_gadget tools/buddy_clock_test.cpp -o /tmp/bct && /tmp/bct

#include <cstdio>
#include <cstring>

#include "buddy_clock.h"

static int g_failures = 0;

static void checkText(const char *what, const char *got, const char *want) {
  if (strcmp(got, want) != 0) {
    printf("FAIL %-52s got=%s want=%s\n", what, got, want);
    g_failures++;
  } else {
    printf("ok   %-52s %s\n", what, got);
  }
}

static void check(const char *what, bool got, bool want) {
  if (got != want) {
    printf("FAIL %-52s got=%d want=%d\n", what, (int)got, (int)want);
    g_failures++;
  } else {
    printf("ok   %-52s %d\n", what, (int)got);
  }
}

int main() {
  char out[8] = "stale";
  // 1700000000 is 2023-11-14 22:13:20 UTC.
  check("a synced UTC epoch formats", buddyClockFormat(1700000000, 0, out, sizeof(out)), true);
  checkText("UTC is 22:13", out, "22:13");

  check("a negative offset formats", buddyClockFormat(1700000000, -3, out, sizeof(out)), true);
  checkText("UTC-3 is 19:13", out, "19:13");

  check("an offset past midnight wraps", buddyClockFormat(1700000000, 2, out, sizeof(out)), true);
  checkText("UTC+2 wraps to 00:13", out, "00:13");

  check("an out-of-range negative offset is rejected", buddyClockFormat(1700000000, -13, out, sizeof(out)), false);
  check("an out-of-range positive offset is rejected", buddyClockFormat(1700000000, 15, out, sizeof(out)), false);

  check("a pre-NTP epoch is rejected", buddyClockFormat(1599999999, -3, out, sizeof(out)), false);
  checkText("a rejected epoch leaves an empty string", out, "");
  check("the boundary epoch is synced", buddyClockFormat(1600000000, 0, out, sizeof(out)), true);
  checkText("the boundary epoch formats", out, "12:26");

  check("a five-byte buffer is rejected", buddyClockFormat(1700000000, 0, out, 5), false);
  check("a six-byte buffer fits HH:MM", buddyClockFormat(1700000000, 0, out, 6), true);
  checkText("the six-byte result is NUL terminated", out, "22:13");

  check("a null buffer is rejected", buddyClockFormat(1700000000, 0, nullptr, 8), false);

  printf("\n%s (%d failures)\n", g_failures == 0 ? "PASSED" : "FAILED", g_failures);
  return g_failures == 0 ? 0 : 1;
}
