// Physical reactions for Sofía's face, pure and header-only.
//
// The bridge knows nothing about the IMU: this is the local layer from task 4
// of Sofía's firmware list. It turns accelerometer samples into a small,
// time-boxed reaction (dizzy on a sustained shake, startle on a sharp hit,
// squint face-down, gravity-compensating gaze). Every reaction expires on its
// own, so a sensor that stops answering can never leave the face stuck.
#pragma once

#include <math.h>
#include <stdint.h>

struct BuddyImu {
  bool haveSample = false;
  float lastMag = 0;
  float shakeMs = 0;       // time above 2.5 g
  uint32_t dizzyUntil = 0;
  uint32_t angryUntil = 0;
  uint32_t startleUntil = 0;
  // Repeated shakes inside one window escalate from dizzy to angry: the first
  // burst is funny, the fifth is not.
  uint32_t shakeBursts = 0;
  uint32_t shakeWindow = 0;
  float tiltX = 0;         // filtered gravity direction, -1..1
  float tiltY = 0;
  bool faceDown = false;
  // task 4.6: follow the hand that carries it, for a moment
  float followX = 0;
  uint32_t followUntil = 0;
  // task 4.7: a soft, rhythmic shake is pleasant, not dizzy
  float gyroSign = 0;
  uint32_t crossings = 0;
  uint32_t crossingWindow = 0;
  uint32_t likeUntil = 0;
  // task 4.3: lifted off the table wakes the sleeping face
  bool resting = false;
  float lowAzMs = 0;
  uint32_t wakeUntil = 0;
  // Sleeping on the table: how long the board has been lying flat, and when it
  // started. Any real movement clears it.
  bool lying = false;
  uint32_t lyingSince = 0;
};

struct BuddyImuPose {
  float gazeX = 0;
  float gazeY = 0;
  float lid = 0;       // extra eyelid on top of the state pose
  float bottom = 0;    // extra bottom lid (the angry slit)
  bool wide = false;   // startle
  bool dizzy = false;
  bool angry = false;
  bool squint = false;
  bool faceDown = false;
  bool like = false;   // rhythmic shake
  bool wake = false;   // lifted while asleep
  float rot = 0;       // whole eye-line rotation (the dizzy wobble)
  float rotL = 0;      // extra per-eye rotation (the angry inner corners)
  float rotR = 0;
  float hot = 0;       // 0..1 tint towards red
  // The anatomy that makes anger a different face instead of the dizzy one
  // with a red tint: the eyelid blocks angle towards the nose over a thin
  // bottom cut, and a short pulse of tremble and heat carries the rage. The
  // eye is not inflated. Dizzy keeps both neutral: no growth, no tremble.
  float grow = 1.0f;
  float tremble = 0;
  // Lying flat on the table (either face) for a while is what the sleeping
  // animation reads; `wake` clears it the moment the board is moved.
  bool lying = false;
  uint32_t lyingMs = 0;
};

// How long the dizzy spiral and its recovery last, matching the 1.5 s the
// reaction books in buddyImuFeed. The owner asked for a faster mareo than the
// old 2.5 s: the spiral now turns 3.5 times inside the shorter window and the
// wobble runs at ~570 ms per swing instead of ~900 ms.
#define BUDDY_DIZZY_MS 1500u

// What the face is feeling, in the small vocabulary the rear bead understands.
// Pure, so the LED decision is host-tested even though a WS2812 cannot be read
// back. Deep sleep wins over everything: a sleeping face is not angry.
enum BuddyMood { BUDDY_MOOD_CALM, BUDDY_MOOD_ANGRY, BUDDY_MOOD_SLEEPING };

static inline BuddyMood buddyMoodFrom(bool closed, bool angry, float tremble) {
  if (closed) return BUDDY_MOOD_SLEEPING;
  if (angry || tremble > 0.5f) return BUDDY_MOOD_ANGRY;
  return BUDDY_MOOD_CALM;
}

static inline float buddyImuClamp(float v, float lo, float hi) {
  if (v < lo) return lo;
  if (v > hi) return hi;
  return v;
}

// One accelerometer sample in g, plus how long since the previous one. Values
// outside 0.2..6 g are ignored: a missing sensor reads zero and must not count
// as a shake. The timers are millis-based and expire without any help.
static inline void buddyImuFeed(BuddyImu *s, const float a[3], const float g[3],
                                uint32_t nowMs, uint32_t dtMs) {
  float mag = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
  if (!(mag > 0.2f && mag < 6.0f)) return;
  if (dtMs > 500) dtMs = 500;

  bool first = !s->haveSample;
  s->haveSample = true;

  // A slow low-pass of gravity; the eyes lean towards the low side.
  s->tiltX = s->tiltX * 0.85f + a[0] * 0.15f;
  s->tiltY = s->tiltY * 0.85f + a[1] * 0.15f;

  // Upside down: the glass is against the table.
  s->faceDown = a[2] < -0.55f;

  // A sustained shake of 2.5 g for 300 ms makes it dizzy. Shaking again while
  // it is still dizzy, or a second burst inside six seconds, is too much: the
  // dizzy wobble is replaced by anger, and anger is exclusive with dizziness:
  // a burst that lands while anger is live refreshes the anger and never books
  // a dizzy spell, even when the burst window has rolled over.
  if (mag > 2.5f) {
    s->shakeMs += (float)dtMs;
  } else {
    s->shakeMs = 0;
  }
  if (s->shakeMs >= 300.0f) {
    s->shakeMs = 0;
    if (s->shakeBursts == 0 || nowMs - s->shakeWindow > 6000u) {
      s->shakeBursts = 0;
      s->shakeWindow = nowMs;
    }
    s->shakeBursts++;
    bool stillDizzy = (int32_t)(s->dizzyUntil - nowMs) > 0;
    bool stillAngry = (int32_t)(s->angryUntil - nowMs) > 0;
    if (stillDizzy || stillAngry || s->shakeBursts >= 2) {
      s->angryUntil = nowMs + 3500;
      s->dizzyUntil = 0;
    } else {
      s->dizzyUntil = nowMs + BUDDY_DIZZY_MS;
    }
  }

  // Lying flat (either face up on the table or glass down) is what the sleeping
  // animation reads. Any real movement on the desk wakes the face at once: the
  // owner asked for "se despierta si muevo el ESP", not for a timer.
  bool flat = s->faceDown || s->resting;
  if (flat) {
    if (!s->lying) {
      s->lying = true;
      s->lyingSince = nowMs;
    }
  } else {
    s->lying = false;
  }
  float dev = fabsf(mag - 1.0f);
  bool moved = dev > 0.35f || fabsf(g[0]) > 60.0f || fabsf(g[1]) > 60.0f ||
               fabsf(g[2]) > 60.0f;
  if (moved && !s->faceDown) {
    s->wakeUntil = nowMs + 4000;
    s->lying = false;
  }

  // A sharp single hit is a startle, not a shake: high peak, short duration.
  // A soft hit (setting it down) gives the short version of the same flinch.
  if (!first && mag > 1.8f && s->lastMag < 1.2f) {
    s->startleUntil = nowMs + (mag > 3.2f ? 600 : 300);
  }
  s->lastMag = mag;

  // 4.3 lift: it was resting on the table (+Z) and the Z axis dropped away for
  // 200 ms. Face-down is not a lift; that is the squint below.
  if (a[2] > 0.75f) {
    s->resting = true;
    s->lowAzMs = 0;
  } else if (s->resting && !s->faceDown && a[2] < 0.55f) {
    s->lowAzMs += (float)dtMs;
    if (s->lowAzMs > 200.0f) {
      s->wakeUntil = nowMs + 4000;
      s->resting = false;
    }
  }

  // 4.6 follow: a quick lateral turn of the board pulls the gaze along for
  // half a second. The gyro is in dps, so a gentle move is already >40.
  if (fabsf(g[0]) > 40.0f) {
    s->followX = buddyImuClamp(g[0] / 80.0f, -1.0f, 1.0f);
    s->followUntil = nowMs + 500;
  }

  // 4.7 rhythmic shake: 4 direction changes inside 1.2 s, soft amplitude. The
  // hard shake path above still wins: this only marks pleasure when not dizzy.
  if (fabsf(g[0]) > 50.0f) {
    float sign = g[0] > 0 ? 1.0f : -1.0f;
    if (s->gyroSign != 0 && sign != s->gyroSign) {
      if (s->crossingWindow == 0 || nowMs - s->crossingWindow > 1200) {
        s->crossings = 0;
        s->crossingWindow = nowMs;
      }
      s->crossings++;
      if (s->crossings >= 4 && (int32_t)(s->dizzyUntil - nowMs) <= 0) {
        s->likeUntil = nowMs + 2000;
        s->crossings = 0;
      }
    }
    s->gyroSign = sign;
  }
}

// Drops every live reaction and the burst bookkeeping. The idle ball calls this
// on each frame it is on the glass: shaking the board to bounce the ball is play,
// not a dizzy spell, and a later real shake must still read as the first one.
static inline void buddyImuCalm(BuddyImu *s) {
  if (!s) return;
  s->shakeMs = 0;
  s->dizzyUntil = 0;
  s->angryUntil = 0;
  s->startleUntil = 0;
  s->likeUntil = 0;
  s->shakeBursts = 0;
  s->shakeWindow = 0;
  s->crossings = 0;
  s->crossingWindow = 0;
  s->gyroSign = 0;
}

static inline BuddyImuPose buddyImuPose(const BuddyImu *s, uint32_t nowMs) {
  BuddyImuPose p;
  if (!s->haveSample) return p;

  if ((int32_t)(s->startleUntil - nowMs) > 0) p.wide = true;

  if ((int32_t)(s->followUntil - nowMs) > 0) {
    p.gazeX += s->followX * 8.0f;
  }
  if ((int32_t)(s->wakeUntil - nowMs) > 0) p.wake = true;
  p.lying = s->lying;
  p.lyingMs = s->lying ? (nowMs - s->lyingSince) : 0;
  if ((int32_t)(s->likeUntil - nowMs) > 0) {
    p.like = true;
    p.lid = 0.3f;
  }

  if ((int32_t)(s->angryUntil - nowMs) > 0) {
    // Anger, E1 "Ceno vencido": thick diagonal lids angled towards the nose
    // over a thin bottom cut, with a short pulse of tremble and medium heat.
    // The eye is not inflated and the pair does not slam: the anger lives in
    // the shape. This branch is exclusive with the dizzy one below: while
    // anger is live the mareo is never shown, and vice versa.
    p.angry = true;
    p.rotL = 16.0f;
    p.rotR = -16.0f;
    p.lid = 0.34f;
    p.bottom = 0.14f;
    // One 900 ms pulse: a contained tremble and a red beat. Heat stays at the
    // red end (0.88..1.0): the renderer blends the owner cyan towards hot red
    // linearly, so a half mix turned the eyes grey instead of red.
    float pulse = 0.5f + 0.5f * sinf((float)nowMs * (6.2831853f / 900.0f));
    p.hot = 0.88f + 0.12f * pulse;
    p.tremble = 0.22f + 0.18f * pulse;
  } else if ((int32_t)(s->dizzyUntil - nowMs) > 0) {
    // Dizzy: the eyes spiral (a radius that shrinks while it turns), the lids
    // droop and the head wobbles. A spiral, not an orbit: the gaze loses reach
    // as the reaction runs, which is what reads as "mareado". Faster than the
    // first pass: 3.5 turns inside the 1.5 s window and a ~570 ms wobble. No
    // growth, no tremble, so it never looks like anger.
    p.dizzy = true;
    // The spiral follows the reaction's own clock, not the boot clock, so it
    // always starts wide and winds inwards.
    uint32_t startedAt = s->dizzyUntil - BUDDY_DIZZY_MS;
    float t = (float)(nowMs - startedAt) / (float)BUDDY_DIZZY_MS;
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    float angle = t * 6.2831853f * 3.5f;
    float radius = 12.0f - 9.0f * t;
    p.gazeX = cosf(angle) * radius;
    p.gazeY = sinf(angle) * radius * 0.6f + 2.0f;
    p.rot = sinf((float)nowMs * 0.011f) * 9.0f;
    p.lid = 0.38f;
    p.hot = 0.12f;
  } else {
    // Gravity compensation: tilt the board and the eyes lean downhill. It adds
    // to the follow offset instead of replacing it.
    p.gazeX += buddyImuClamp(-s->tiltX * 10.0f, -12.0f, 12.0f);
    p.gazeY += buddyImuClamp(s->tiltY * 8.0f, -8.0f, 8.0f);
  }

  if (s->faceDown) {
    p.squint = true;
    p.faceDown = true;
    p.lid = 0.6f;
  }
  return p;
}
