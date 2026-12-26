// Migration from the seven-screen layout to the four-screen one.
//
// Reloj (0), Tragamonedas (1) and Meteoritos (2) were removed; the remaining
// screens move down three ids (RED=0, MUSICA=1, SOFIA=2, CONFIG=3). The pick
// order, the per-screen names and the auto-off mask live in NVS keyed by screen
// id, so a single migration has to move all three before the picker reads them.
// Version 3 repeats the mask shift for boards that already stored version 2: the
// first cut read the UChar key with getBytesLength (which returns 0 for a typed
// scalar), so the mask kept the old 7-screen bits without touching order/names.
// Pure and header-only so `tools/screen_layout_test.cpp` pins the rule.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define SCREEN_LAYOUT_OLD_COUNT 7
#define SCREEN_LAYOUT_REMOVED 3
#define SCREEN_LAYOUT_COUNT 4
#define SCREEN_LAYOUT_VERSION 3

// True for the old order of seven screens: every id 0..6 appears exactly once.
static inline bool screenLayoutOldOrderValid(const uint8_t *order) {
  if (!order) return false;
  bool seen[SCREEN_LAYOUT_OLD_COUNT] = {false};
  for (int i = 0; i < SCREEN_LAYOUT_OLD_COUNT; i++) {
    if (order[i] >= SCREEN_LAYOUT_OLD_COUNT || seen[order[i]]) return false;
    seen[order[i]] = true;
  }
  return true;
}

// Filters an old seven-screen permutation into the new four-screen one:
// removed ids 0..2 disappear and the survivors (3..6) shift down by three.
// Returns false when the input is not a valid old permutation.
static inline bool screenLayoutMigrateOrder(const uint8_t *oldOrder,
                                            uint8_t oldCount, uint8_t *out,
                                            uint8_t newCount) {
  if (!out || oldCount != SCREEN_LAYOUT_OLD_COUNT ||
      newCount != SCREEN_LAYOUT_COUNT) {
    return false;
  }
  if (!screenLayoutOldOrderValid(oldOrder)) return false;
  uint8_t pos = 0;
  for (int i = 0; i < SCREEN_LAYOUT_OLD_COUNT; i++) {
    if (oldOrder[i] < SCREEN_LAYOUT_REMOVED) continue;
    if (pos >= SCREEN_LAYOUT_COUNT) return false;
    out[pos++] = (uint8_t)(oldOrder[i] - SCREEN_LAYOUT_REMOVED);
  }
  return pos == SCREEN_LAYOUT_COUNT;
}

// Where a new screen takes its stored name from: old id 3..6 for new 0..3.
// Returns -1 when there is no matching old screen.
static inline int screenLayoutNameSource(uint8_t newIndex) {
  if (newIndex >= SCREEN_LAYOUT_COUNT) return -1;
  return (int)newIndex + SCREEN_LAYOUT_REMOVED;
}

// Sleep mask bits are screen ids. The old bits 3..6 become the new bits 0..3;
// bits of the removed screens vanish.
static inline uint8_t screenLayoutMigrateMask(uint8_t oldMask) {
  return (uint8_t)((oldMask >> SCREEN_LAYOUT_REMOVED) &
                   ((1u << SCREEN_LAYOUT_COUNT) - 1u));
}
