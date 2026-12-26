// The small clock that lives in Sofía's top-right HUD corner.
//
// Pure so the formatting rule has a host test: the face draws HH:MM at scale 1
// where the thinking dots normally sit, and refuses to print anything before
// NTP has answered. The timezone offset is the same fixed hours value the rest
// of the firmware stores, so the arithmetic needs no libc timezone table.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

// Anything before 2020 means NTP has not answered; a wrong clock is worse than
// an empty corner.
#define BUDDY_CLOCK_MIN_EPOCH 1600000000

static inline bool buddyClockFormat(time_t epoch, int tzOffsetHours, char *out,
                                    size_t cap) {
  if (!out || cap == 0) return false;
  out[0] = '\0';
  if (cap < 6) return false;
  if (tzOffsetHours < -12 || tzOffsetHours > 14) return false;
  if ((int64_t)epoch < (int64_t)BUDDY_CLOCK_MIN_EPOCH) return false;

  const int64_t local = (int64_t)epoch + (int64_t)tzOffsetHours * 3600;
  const int64_t minutes = local / 60;
  int hour = (int)((minutes / 60) % 24);
  int minute = (int)(minutes % 60);
  if (hour < 0) hour += 24;
  if (minute < 0) minute += 60;

  out[0] = (char)('0' + hour / 10);
  out[1] = (char)('0' + hour % 10);
  out[2] = ':';
  out[3] = (char)('0' + minute / 10);
  out[4] = (char)('0' + minute % 10);
  out[5] = '\0';
  return true;
}
