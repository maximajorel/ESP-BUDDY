// Host-side test for the physical reactions (Sofía's firmware task 4).
//
//   g++ -std=c++17 -O1 -I esp32_gadget tools/buddy_imu_test.cpp -o /tmp/bit && /tmp/bit
//
// Pins the reaction state machine: a sustained shake makes it dizzy, a sharp
// hit startles it, face-down squints, a tilt leans the gaze, and garbage from a
// missing sensor never counts as a shake. Every reaction expires on its own.

#include <cstdio>
#include <math.h>

#include "buddy_imu.h"

static int g_failures = 0;

static void check(const char *what, bool ok) {
  if (!ok) {
    printf("FAIL %s\n", what);
    g_failures++;
  } else {
    printf("ok   %s\n", what);
  }
}

static void feed(BuddyImu &s, float ax, float ay, float az, uint32_t nowMs,
                 uint32_t dt) {
  float a[3] = {ax, ay, az};
  float g[3] = {0, 0, 0};
  buddyImuFeed(&s, a, g, nowMs, dt);
}

static void feedG(BuddyImu &s, float gx, uint32_t nowMs) {
  float a[3] = {0, 0, 1};
  float g[3] = {gx, 0, 0};
  buddyImuFeed(&s, a, g, nowMs, 100);
}

int main() {
  printf("-- no sample, upright, tilt\n");
  BuddyImu s;
  BuddyImuPose p = buddyImuPose(&s, 0);
  check("no sample is a neutral pose", !p.dizzy && !p.wide && p.gazeX == 0);
  feed(s, 0, 0, 1, 0, 100);
  p = buddyImuPose(&s, 0);
  check("upright is calm", !p.dizzy && !p.squint && fabsf(p.gazeX) < 0.5f);
  for (uint32_t t = 100; t <= 500; t += 100) feed(s, 0.6f, 0, 0.8f, t, 100);
  p = buddyImuPose(&s, 500);
  check("a tilt leans the gaze", fabsf(p.gazeX) > 2.0f);

  printf("-- sustained shake\n");
  BuddyImu sh;
  feed(sh, 0, 0, 1, 0, 100);
  for (uint32_t t = 100; t <= 400; t += 100) feed(sh, 0, 0, 3.0f, t, 100);
  p = buddyImuPose(&sh, 400);
  check("a 300 ms shake makes it dizzy", p.dizzy);
  check("the dizzy face drops its lids", p.lid >= 0.25f);
  check("dizziness is not anger", !p.angry);
  check("dizzy does not tremble", p.tremble == 0.0f);
  check("dizzy is not angry and does not grow", p.grow == 1.0f);
  // Keep the dizzy face: once the second shake escalates, the state machine no
  // longer answers for the earlier moment.
  BuddyImuPose dizzyFace = p;
  {
    BuddyImuPose a = buddyImuPose(&sh, 1200);
    BuddyImuPose b = buddyImuPose(&sh, 1500);
    check("the dizzy eyes orbit", fabsf(a.gazeX - b.gazeX) > 0.5f ||
                                      fabsf(a.gazeY - b.gazeY) > 0.5f);
  }
  p = buddyImuPose(&sh, 3000);
  check("dizzy expires on its own", !p.dizzy);

  printf("-- shake while dizzy makes it angry\n");
  for (uint32_t t = 3100; t <= 3400; t += 100) feed(sh, 0, 0, 3.0f, t, 100);
  p = buddyImuPose(&sh, 3400);
  check("shaking a dizzy face makes it angry", p.angry);
  check("the angry face drops the top lids", p.lid >= 0.3f);
  check("the angry face glows red", p.hot >= 0.85f);
  check("the inner corners drop", p.rotL > 0.0f && p.rotR < 0.0f);
  check("anger replaces the dizzy wobble", !p.dizzy && p.rot == 0.0f);
  // E1 "Ceno vencido": the anger lives in the shape, not in an inflated eye.
  check("anger does not inflate the eyes", p.grow == 1.0f);
  check("anger is red, not a grey half-blend", p.hot >= 0.85f && p.hot <= 1.0f);
  check("the angry eyelids are thick diagonal blocks",
        p.lid >= 0.3f && p.lid <= 0.4f);
  check("the inner corners angle harder than 11 degrees",
        p.rotL >= 15.0f && p.rotR <= -15.0f);
  check("anger trembles softly, not a full shake",
        p.tremble >= 0.2f && p.tremble <= 0.45f);
  check("anger cuts a thin bottom lid", p.bottom >= 0.1f && p.bottom <= 0.2f);
  check("the two faces do not share their body",
        dizzyFace.grow == 1.0f && dizzyFace.tremble == 0.0f &&
            p.tremble > dizzyFace.tremble);
  check("anger turns the eyes further than dizziness",
        p.rotL > dizzyFace.rotL + 5.0f && p.rotR < dizzyFace.rotR - 5.0f);
  {
    float tMin = 2.0f, tMax = 0.0f, hMin = 2.0f, hMax = 0.0f, gMax = 0.0f;
    for (uint32_t t = 3400; t < 4400; t += 20) {
      BuddyImuPose q = buddyImuPose(&sh, t);
      if (q.tremble < tMin) tMin = q.tremble;
      if (q.tremble > tMax) tMax = q.tremble;
      if (q.hot < hMin) hMin = q.hot;
      if (q.hot > hMax) hMax = q.hot;
      if (fabsf(q.gazeX) > gMax) gMax = fabsf(q.gazeX);
    }
    check("the angry tremble and heat pulse", tMax - tMin > 0.12f && hMax - hMin > 0.08f);
    check("the angry face holds its gaze, no slam", gMax < 1.0f);
    check("the pulse stays contained", tMax <= 0.45f && hMax <= 1.0f && hMin >= 0.85f);
  }
  p = buddyImuPose(&sh, 7000);
  check("anger expires", !p.angry);

  printf("-- repeated shakes anger it\n");
  BuddyImu ra;
  feed(ra, 0, 0, 1, 0, 100);
  for (uint32_t t = 100; t <= 400; t += 100) feed(ra, 0, 0, 3.0f, t, 100);
  check("the first burst is dizzy", buddyImuPose(&ra, 500).dizzy);
  for (uint32_t t = 3800; t <= 4100; t += 100) feed(ra, 0, 0, 3.0f, t, 100);
  p = buddyImuPose(&ra, 4100);
  check("a second burst inside the window is anger", p.angry && !p.dizzy);
  p = buddyImuPose(&ra, 9000);
  check("and it expires", !p.angry);

  printf("-- anger excludes dizziness even while shaking\n");
  {
    BuddyImu ex;
    feed(ex, 0, 0, 1, 0, 100);
    for (uint32_t t = 100; t <= 400; t += 100) feed(ex, 0, 0, 3.0f, t, 100);
    for (uint32_t t = 500; t <= 800; t += 100) feed(ex, 0, 0, 3.0f, t, 100);
    check("the second burst escalated to anger", buddyImuPose(&ex, 800).angry);
    // Keep shaking well past the 6 s burst window: in the old machine the
    // window rolled over and booked a fresh dizzy spell under the anger.
    for (uint32_t t = 900; t <= 7600; t += 100) feed(ex, 0, 0, 3.0f, t, 100);
    bool both = false, booked = false;
    for (uint32_t t = 800; t <= 7600; t += 50) {
      BuddyImuPose q = buddyImuPose(&ex, t);
      if (q.angry && q.dizzy) both = true;
      if (q.angry && (int32_t)(ex.dizzyUntil - t) > 0) booked = true;
    }
    check("anger and dizziness never appear together", !both);
    check("shaking during anger never books a dizzy spell", !booked);
    p = buddyImuPose(&ex, 7000);
    check("shaking past the 6 s window stays anger, not dizzy", p.angry && !p.dizzy);
  }

  printf("-- the idle game keeps the reactions calm\n");
  {
    BuddyImu calm;
    feed(calm, 0, 0, 1, 0, 100);
    for (uint32_t t = 100; t <= 400; t += 100) feed(calm, 0, 0, 3.0f, t, 100);
    check("the shake was a dizzy burst", buddyImuPose(&calm, 500).dizzy);
    buddyImuCalm(&calm);
    p = buddyImuPose(&calm, 500);
    check("calming drops dizziness at once", !p.dizzy && p.hot < 0.01f);
    check("and the burst counter", calm.shakeBursts == 0);
    for (uint32_t t = 600; t <= 900; t += 100) feed(calm, 0, 0, 3.0f, t, 100);
    p = buddyImuPose(&calm, 1000);
    check("a shake after the calm is dizzy, not angry", p.dizzy && !p.angry);
  }

  printf("-- the dizzy spiral loses reach\n");
  {
    // Item 5: dizzy is a spiral, not a fixed orbit: the radius has to shrink.
    BuddyImu dz;
    feed(dz, 0, 0, 1, 0, 100);
    for (uint32_t t = 100; t <= 400; t += 100) feed(dz, 0, 0, 3.0f, t, 100);
    float early = 0.0f, late = 0.0f;
    bool turned = false;
    float lastSign = 0.0f;
    for (uint32_t t = 400; t < 400 + BUDDY_DIZZY_MS; t += 60) {
      BuddyImuPose q = buddyImuPose(&dz, t);
      float r = fabsf(q.gazeX);
      float phase = (float)(t - 400) / (float)BUDDY_DIZZY_MS;
      if (phase < 0.25f && r > early) early = r;
      if (phase > 0.8f && r > late) late = r;
      if (fabsf(q.gazeX) > 1.0f) {
        float sign = q.gazeX > 0 ? 1.0f : -1.0f;
        if (lastSign != 0.0f && sign != lastSign) turned = true;
        lastSign = sign;
      }
    }
    check("the dizzy gaze turns", turned);
    check("and spirals inwards instead of orbiting", early > late + 3.0f);
    check("the dizzy eyes stay on the glass", early <= 12.1f);
    // Faster mareo: the whole spell is shorter than the old 2.5 s, the spiral
    // winds harder (3.5 turns instead of 2.5) and the wobble swings faster.
    check("the dizzy spell is shorter than the old 2.5 s", BUDDY_DIZZY_MS <= 1500u);
    int gazeCrossings = 0;
    float lastX = 0.0f;
    for (uint32_t t = 400; t < 400 + BUDDY_DIZZY_MS; t += 5) {
      float gx = buddyImuPose(&dz, t).gazeX;
      if (lastX != 0.0f && ((gx > 0.0f) != (lastX > 0.0f))) gazeCrossings++;
      lastX = gx;
    }
    check("the dizzy spiral winds faster", gazeCrossings >= 7);
    float lastRot = 1.0f, lastT = 0.0f, sumGap = 0.0f;
    int swings = 0;
    for (uint32_t t = 400; t < 400 + BUDDY_DIZZY_MS; t += 5) {
      float r = buddyImuPose(&dz, t).rot;
      if (r == 0.0f) continue;
      if ((r > 0.0f) != (lastRot > 0.0f) && lastT > 0.0f) {
        sumGap += (float)(t - lastT);
        swings++;
      }
      lastRot = r;
      lastT = (float)t;
    }
    check("the dizzy wobble swings faster than the old 900 ms",
          swings >= 4 && sumGap / (float)swings <= 350.0f);
  }

  printf("-- the mood the bead follows\n");
  {
    check("a shut face is sleeping, even mid-rage",
          buddyMoodFrom(true, true, 1.0f) == BUDDY_MOOD_SLEEPING);
    check("anger is angry", buddyMoodFrom(false, true, 0.0f) == BUDDY_MOOD_ANGRY);
    check("the tremble alone is angry too",
          buddyMoodFrom(false, false, 0.8f) == BUDDY_MOOD_ANGRY);
    check("everything else is calm",
          buddyMoodFrom(false, false, 0.0f) == BUDDY_MOOD_CALM);
  }

  printf("-- a sharp hit startles\n");
  BuddyImu st;
  feed(st, 0, 0, 1, 0, 100);
  feed(st, 0, 0, 3.6f, 100, 100);
  p = buddyImuPose(&st, 150);
  check("a hit opens the eyes wide", p.wide);
  p = buddyImuPose(&st, 800);
  check("startle expires", !p.wide);

  printf("-- lying flat, ZzZ and waking up\n");
  {
    // S15: face up on the table counts as lying, and the timer runs.
    BuddyImu ly;
    for (uint32_t t = 0; t <= 4000; t += 100) feed(ly, 0, 0, 1.0f, t, 100);
    p = buddyImuPose(&ly, 4000);
    check("resting face up is lying flat", p.lying && p.lyingMs >= 1000);
    // A real movement wakes it at once.
    feed(ly, 0, 0, 1.6f, 4100, 100);
    p = buddyImuPose(&ly, 4200);
    check("moving the board wakes it", p.wake);
    check("and stops counting the lying time", !p.lying || p.lyingMs < 200);
    BuddyImu fd2;
    for (uint32_t t = 0; t <= 3000; t += 100) feed(fd2, 0, 0, -1.0f, t, 100);
    p = buddyImuPose(&fd2, 3000);
    check("glass down on the table is lying too", p.lying && p.lyingMs >= 1000);
    BuddyImu up;
    for (uint32_t t = 0; t <= 3000; t += 100) feed(up, 0.55f, 0, 0.55f, t, 100);
    p = buddyImuPose(&up, 3000);
    check("leaning on a support is not lying down", !p.lying);
  }

  printf("-- face down and garbage\n");
  BuddyImu fd;
  for (uint32_t t = 0; t <= 300; t += 100) feed(fd, 0, 0, -1.0f, t, 100);
  p = buddyImuPose(&fd, 300);
  check("face down squints", p.squint && p.faceDown);
  BuddyImu g;
  feed(g, 0, 0, 1, 0, 100);  // valid baseline
  feed(g, 0, 0, 0, 100, 100);
  check("a zero reading is ignored, not a shake", buddyImuPose(&g, 200).dizzy == false);
  float nan = NAN;
  float bad[3] = {nan, nan, nan};
  float zeroG[3] = {0, 0, 0};
  buddyImuFeed(&g, bad, zeroG, 200, 100);
  check("NaN does not crash and does not shake", !buddyImuPose(&g, 200).dizzy);

  printf("-- follow, rhythmic shake, lift, soft hit\n");
  BuddyImu fo;
  feed(fo, 0, 0, 1, 0, 100);
  feedG(fo, 100, 100);
  p = buddyImuPose(&fo, 100);
  check("a quick turn pulls the gaze", fabsf(p.gazeX) > 1.0f);

  BuddyImu rh;
  feed(rh, 0, 0, 1, 0, 100);
  for (uint32_t t = 100; t <= 600; t += 100) feedG(rh, (t / 100) % 2 ? 100 : -100, t);
  p = buddyImuPose(&rh, 600);
  check("a soft rhythmic shake is pleasant", p.like);
  check("rhythmic is not dizzy", !p.dizzy);

  BuddyImu lf;
  feed(lf, 0, 0, 1, 0, 100);
  feed(lf, 0, 0, 1, 100, 100);
  for (uint32_t t = 200; t <= 500; t += 100) feed(lf, 0, 0, 0.3f, t, 100);
  p = buddyImuPose(&lf, 500);
  check("lifting it wakes the sleeping face", p.wake);

  BuddyImu sh2;
  feed(sh2, 0, 0, 1, 0, 100);
  feed(sh2, 0, 0, 2.0f, 100, 100);
  p = buddyImuPose(&sh2, 150);
  check("a soft landing is a short flinch", p.wide);

  printf("\n%s (%d failures)\n", g_failures == 0 ? "PASSED" : "FAILED",
         g_failures);
  return g_failures == 0 ? 0 : 1;
}
