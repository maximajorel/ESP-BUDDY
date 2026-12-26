// Host-side test for the 7 -> 4 screen layout migration.
//
//   g++ -std=c++17 -O1 -I esp32_gadget tools/screen_layout_test.cpp -o /tmp/slt && /tmp/slt
//
// The firmware dropped three screens (Reloj, Tragamonedas, Meteoritos) and moved
// the remaining four ids down by three. Stored orders, names and sleep masks
// must survive that move without showing the wrong screen name or putting the
// glass to sleep on a music screen.

#include <cstdio>

#include "screen_layout.h"

static int g_failures = 0;

static void check(const char *what, bool got, bool want) {
  if (got != want) {
    printf("FAIL %-52s got=%d want=%d\n", what, (int)got, (int)want);
    g_failures++;
  } else {
    printf("ok   %-52s %d\n", what, (int)got);
  }
}

static void checkOrder(const char *what, const uint8_t *got, const uint8_t *want) {
  bool same = true;
  for (int i = 0; i < 4; i++) {
    if (got[i] != want[i]) same = false;
  }
  check(what, same, true);
}

int main() {
  const uint8_t identity7[7] = {0, 1, 2, 3, 4, 5, 6};
  uint8_t out[4] = {9, 9, 9, 9};
  check("identity 7 migrates", screenLayoutMigrateOrder(identity7, 7, out, 4), true);
  const uint8_t wantIdentity[4] = {0, 1, 2, 3};
  checkOrder("identity keeps the remaining relative order", out, wantIdentity);

  const uint8_t reordered7[7] = {2, 6, 0, 3, 5, 1, 4};
  check("a custom 7-order migrates", screenLayoutMigrateOrder(reordered7, 7, out, 4), true);
  const uint8_t wantReordered[4] = {3, 0, 2, 1};
  checkOrder("removed ids are dropped and the rest move down", out, wantReordered);

  const uint8_t duplicate7[7] = {0, 1, 1, 3, 4, 5, 6};
  check("a duplicate old id is rejected", screenLayoutMigrateOrder(duplicate7, 7, out, 4), false);

  const uint8_t outOfRange7[7] = {0, 1, 2, 3, 4, 5, 9};
  check("an out-of-range old id is rejected", screenLayoutMigrateOrder(outOfRange7, 7, out, 4), false);

  check("a non-7 old count is rejected", screenLayoutMigrateOrder(identity7, 6, out, 4), false);
  check("a null input is rejected", screenLayoutMigrateOrder(nullptr, 7, out, 4), false);
  check("a null output is rejected", screenLayoutMigrateOrder(identity7, 7, nullptr, 4), false);

  check("name 0 comes from old name 3", screenLayoutNameSource(0) == 3, true);
  check("name 3 comes from old name 6", screenLayoutNameSource(3) == 6, true);
  check("no old name remains after index 3", screenLayoutNameSource(4) == -1, true);

  check("a stored 0x09 mask becomes 0x01", screenLayoutMigrateMask(0x09) == 0x01, true);
  check("a stored 0x49 mask becomes 0x09", screenLayoutMigrateMask(0x49) == 0x09, true);
  check("all old bits become the four new bits", screenLayoutMigrateMask(0xFF) == 0x0F, true);
  check("removed-only bits disappear", screenLayoutMigrateMask(0x07) == 0x00, true);

  printf("\n%s (%d failures)\n", g_failures == 0 ? "PASSED" : "FAILED", g_failures);
  return g_failures == 0 ? 0 : 1;
}
