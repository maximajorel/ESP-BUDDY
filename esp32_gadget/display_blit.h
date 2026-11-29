// The transpose that sends the 320x172 landscape framebuffer to the portrait
// panel, pure and host-testable.
//
// `displayPush` runs 55 040 times per frame inside a nested loop, and the four
// orientations were being chosen with a `switch` *per pixel*. Hoisting the switch
// out of the loop (one loop per orientation) is what makes a higher frame rate
// affordable at all, so the mapping itself lives here, pinned by
// `tools/display_blit_test.cpp`: a wrong mapping shears the whole image and the
// panel has no MISO to read back.
#pragma once

#include <stdint.h>

// The same numbers as display.h, which cannot be included here (it pulls in
// Arduino.h and this header is host-buildable). display.cpp pins the agreement
// with a static_assert, so the two can never drift: an unknown value must behave
// exactly like the default rather than writing outside the panel.
#define BLIT_ORIENT_MIRROR 0
#define BLIT_ORIENT_CW 1
#define BLIT_ORIENT_CCW 2
#define BLIT_ORIENT_MIRROR2 3

// Where pixel (x, y) of the width x height framebuffer lands on the panel.
static inline void displayBlitTarget(int orientation, int x, int y, int w,
                                     int panelW, int *px, int *py) {
  int outX, outY;
  switch (orientation) {
    case BLIT_ORIENT_MIRROR:
      outX = y;
      outY = x;
      break;
    case BLIT_ORIENT_CCW:
      outX = y;
      outY = w - 1 - x;
      break;
    case BLIT_ORIENT_MIRROR2:
      outX = panelW - 1 - y;
      outY = w - 1 - x;
      break;
    case BLIT_ORIENT_CW:
    default:
      outX = panelW - 1 - y;
      outY = x;
      break;
  }
  if (px) *px = outX;
  if (py) *py = outY;
}

// The whole frame, in cache-friendly tiles.
//
// The mapping is the one above, and the previous loop walked it row by row: for
// a fixed y the destination jumped by a full panel column (172 entries) for each
// of the 320 source pixels, so almost every write landed on a different PSRAM
// line. A tile keeps both sides inside a handful of lines — the source row is
// contiguous, and for a fixed x the destination advances along y — which is the
// difference between a transpose that costs ~30 ms per frame and one that costs
// a fraction of it. Pinned against a per-pixel oracle for every orientation and
// for a geometry that is not a multiple of the tile.
static inline void displayBlitRun(const uint16_t *fb, uint16_t *panel,
                                  int orientation, int w, int h, int panelW) {
  const int kTile = 16;
  for (int ty = 0; ty < h; ty += kTile) {
    const int yEnd = (ty + kTile < h) ? ty + kTile : h;
    for (int tx = 0; tx < w; tx += kTile) {
      const int xEnd = (tx + kTile < w) ? tx + kTile : w;
      switch (orientation) {
        case BLIT_ORIENT_MIRROR:
          for (int y = ty; y < yEnd; y++) {
            const uint16_t *src = fb + (size_t)y * w;
            for (int x = tx; x < xEnd; x++) panel[x * panelW + y] = src[x];
          }
          break;
        case BLIT_ORIENT_CCW:
          for (int y = ty; y < yEnd; y++) {
            const uint16_t *src = fb + (size_t)y * w;
            for (int x = tx; x < xEnd; x++) {
              panel[(w - 1 - x) * panelW + y] = src[x];
            }
          }
          break;
        case BLIT_ORIENT_MIRROR2:
          for (int y = ty; y < yEnd; y++) {
            const uint16_t *src = fb + (size_t)y * w;
            for (int x = tx; x < xEnd; x++) {
              panel[(w - 1 - x) * panelW + (panelW - 1 - y)] = src[x];
            }
          }
          break;
        case BLIT_ORIENT_CW:
        default:
          for (int y = ty; y < yEnd; y++) {
            const uint16_t *src = fb + (size_t)y * w;
            for (int x = tx; x < xEnd; x++) {
              panel[x * panelW + (panelW - 1 - y)] = src[x];
            }
          }
          break;
      }
    }
  }
}
