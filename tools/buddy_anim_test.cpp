// Host-side test for the eye pose ladders (Sofía's brief, tasks 3 and 4 of the
// firmware list).
//
//   g++ -std=c++17 -O1 -I esp32_gadget tools/buddy_anim_test.cpp -o /tmp/bat && /tmp/bat
//
// Pins the duration ladders: bored escalates, long thinking never sleeps, tool
// entry surprises, error crosses the eyes, done is happy for a second, and a
// one-poll state flicker is held back.

#include <cstdio>

#include "buddy_anim.h"

static int g_failures = 0;

static void check(const char *what, bool ok) {
  if (!ok) {
    printf("FAIL %s\n", what);
    g_failures++;
  } else {
    printf("ok   %s\n", what);
  }
}

static void checkNear(const char *what, float got, float want, float eps) {
  bool ok = fabsf(got - want) <= eps;
  if (!ok) printf("  got %.4f want %.4f\n", got, want);
  check(what, ok);
}

int main() {
  const uint32_t seed = 1234;

  printf("-- anti-flicker hold\n");
  check("a state younger than the hold is not shown",
        buddyShownState(BUDDY_IDLE, BUDDY_TOOL, 100) == BUDDY_IDLE);
  check("a state that survives the hold is shown",
        buddyShownState(BUDDY_IDLE, BUDDY_TOOL, 300) == BUDDY_TOOL);
  check("the same state is always shown",
        buddyShownState(BUDDY_IDLE, BUDDY_IDLE, 0) == BUDDY_IDLE);

  printf("-- asleep ladder (the local sleep clock drives its bands)\n");
  BuddyPose p = buddyPose(BUDDY_ASLEEP, 1000, 1000, seed);
  check("under 60 s it is neutral and open", !p.closed && p.lid < 0.02f);
  {
    float maxOpen = 0.0f, maxLid = 0.0f, minGazeY = 0.0f;
    for (uint32_t age = 60000u; age < 68000u; age += 40u) {
      BuddyPose q = buddyPose(BUDDY_ASLEEP, age, age, seed);
      if (q.open > maxOpen) maxOpen = q.open;
      if (q.lid > maxLid) maxLid = q.lid;
      if (q.gazeY < minGazeY) minGazeY = q.gazeY;
    }
    check("60-120 s opens a sleepy crack (S6)", maxOpen > 0.3f && maxLid > 0.3f);
    check("and looks up unfocused before sinking", minGazeY < -3.0f);
  }
  p = buddyPose(BUDDY_ASLEEP, 130000, 130000, seed);
  check("120-180 s drops the lids", p.lid >= 0.3f && !p.closed);
  p = buddyPose(BUDDY_ASLEEP, 190000, 190000, seed);
  check("180 s+ is asleep", p.closed);

  printf("-- new pose channels default to off\n");
  {
    BuddyPose base;
    check("hot starts at the owner colour", base.hot == 0.0f);
    check("per-eye rotation starts neutral",
          base.rotL == 0.0f && base.rotR == 0.0f);
    check("bob starts still", base.bob == 0.0f);
    check("the eye box is square", base.rx == base.ry);
  }

  printf("-- waiting (\"te necesita\"): insistencia con techo\n");
  {
    // design/estados-sofia/03-te-necesita.html: entrada de ojos anchos, sostén
    // con pulso, doble toque cada 25 s, cinco avisos y techo quieto.
    BuddyPose ent = buddyPose(BUDDY_WAITING, 350, 350, seed);
    check("la entrada abre el ojo a 57x58", ent.rx == 57 && ent.ry == 58);
    check("la entrada abre el párpado a 0", ent.lid < 0.02f);

    BuddyPose sost = buddyPose(BUDDY_WAITING, 5000, 5000, seed);
    check("sostén: ojo 53x53", sost.rx == 53 && sost.ry == 53);
    checkNear("sostén: párpado 0.18", sost.lid, 0.18f, 0.01f);
    check("sostén: mirada fija en (−6,−6)",
          fabsf(sost.gazeX + 6.0f) < 0.01f && fabsf(sost.gazeY + 6.0f) < 0.01f);
    check("no ladea la cabeza", sost.turn == 0.0f && sost.tilt == 0.0f);
    check("no parpadea al ritmo del idle", !sost.blink);
    check("no usa el calor del ojo (atención, no falla)", sost.hot == 0.0f);

    // Pulso de brillo 0.4 Hz: 1 → 0.72 → 1 en 2.5 s.
    BuddyPose pmax = buddyPose(BUDDY_WAITING, 800, 800, seed);
    checkNear("el pulso arranca en 1", pmax.glow, 1.0f, 0.01f);
    BuddyPose pmin = buddyPose(BUDDY_WAITING, 800 + 1250, 800 + 1250, seed);
    checkNear("el pulso baja a 0.72", pmin.glow, 0.72f, 0.01f);
    BuddyPose pvuelta = buddyPose(BUDDY_WAITING, 800 + 2500, 800 + 2500, seed);
    checkNear("y vuelve a 1 en 2.5 s", pvuelta.glow, 1.0f, 0.01f);

    // Insistencia: doble toque de 1 → 0.6 → 1 en 300 ms, cada 25 s.
    BuddyPose toque1 = buddyPose(BUDDY_WAITING, 800 + 75, 800 + 75, seed);
    checkNear("primer toque a 0.6", toque1.glow, 0.6f, 0.01f);
    BuddyPose entre = buddyPose(BUDDY_WAITING, 800 + 150, 800 + 150, seed);
    checkNear("entre toque y toque vuelve a 1", entre.glow, 1.0f, 0.01f);
    BuddyPose toque2 = buddyPose(BUDDY_WAITING, 800 + 225, 800 + 225, seed);
    checkNear("segundo toque a 0.6", toque2.glow, 0.6f, 0.01f);
    BuddyPose fin = buddyPose(BUDDY_WAITING, 800 + 300, 800 + 300, seed);
    check("al cerrar la ventana retoma el pulso (ya no está el toque)",
          fin.glow > 0.9f);

    // Cinco ventanas (una cada 25 s) y ninguna más en 200 s.
    int toques = 0, ventanas = 0;
    bool dentro = false;
    uint32_t ultimaVentana = UINT32_MAX;
    for (uint32_t t = 0; t < 200000; t += 10) {
      BuddyPose q = buddyPose(BUDDY_WAITING, t, t, seed);
      bool dip = q.glow < 0.68f;
      if (dip && !dentro) {
        toques++;
        uint32_t v = (t >= 800) ? (t - 800) / 25000u : 0u;
        if (v != ultimaVentana) { ventanas++; ultimaVentana = v; }
      }
      dentro = dip;
    }
    check("cinco avisos: diez toques", toques == 10);
    check("repartidos en cinco ventanas de 25 s", ventanas == 5);

    // Techo: a partir de los cinco avisos, quieto en la pose de sostén.
    BuddyPose techo = buddyPose(BUDDY_WAITING, 130000, 130000, seed);
    check("techo: pose quieta 50x50", techo.rx == 50 && techo.ry == 50);
    checkNear("techo: párpado 0.22", techo.lid, 0.22f, 0.01f);
    check("techo: mirada en (−5,−5)",
          fabsf(techo.gazeX + 5.0f) < 0.01f && fabsf(techo.gazeY + 5.0f) < 0.01f);
    checkNear("techo: sin pulso, brillo 1", techo.glow, 1.0f, 0.01f);
    BuddyPose tarde = buddyPose(BUDDY_WAITING, 300000, 300000, seed);
    check("a los 300 s no reinicia la insistencia",
          tarde.glow == 1.0f && tarde.rx == 50 && tarde.ry == 50);

    // Nada de calor, nada de achicar el ojo, nada de parpadeo genérico.
    bool anyHot = false, anySquint = false, anyBlink = false;
    for (uint32_t t = 0; t < 140000; t += 137) {
      BuddyPose q = buddyPose(BUDDY_WAITING, t, t, seed);
      if (q.hot > 0.001f) anyHot = true;
      if (q.ry < 48) anySquint = true;
      if (q.blink) anyBlink = true;
    }
    check("nunca se calienta", !anyHot);
    check("el ojo nunca se achica", !anySquint);
    check("sin parpadeo genérico", !anyBlink);
  }

  printf("-- error: startle -> frustration -> apology\n");
  {
    BuddyPose s = buddyPose(BUDDY_ERROR, 200, 10, seed);
    check("it startles crossed", s.eyeGazeL > 0 && s.eyeGazeR < 0);
    check("the startle blinks hard", s.blink);
    check("error tints hot", s.hot > 0.2f);

    BuddyPose f = buddyPose(BUDDY_ERROR, 3000, 3000, seed);
    check("frustration squeezes the eyes", f.ry < 45);
    check("frustration looks down", f.gazeY > 3.0f);
    check("frustration shakes", f.tremble > 0.3f);
    check("frustration is hotter than the startle", f.hot > s.hot);

    BuddyPose ap = buddyPose(BUDDY_ERROR, 9000, 9000, seed);
    check("the apology droops the lids", ap.lid > 0.35f);
    check("the apology turns away", ap.turn < 0.0f);
    check("the apology stops shaking", ap.tremble < 0.01f);
    check("the apology looks down", ap.gazeY > 6.0f);
  }

  printf("-- done bounces then relaxes\n");
  {
    BuddyPose happy = buddyPose(BUDDY_DONE, 500, 500, seed);
    BuddyPose late = buddyPose(BUDDY_DONE, 4000, 4000, seed);
    check("the happy second bounces", fabsf(happy.bob) > 0.5f);
    check("it relaxes after the happy second", !late.happy && late.lid > 0.05f);
    check("the afterglow raises the lower lid", late.bottom > 0.05f);
    check("the afterglow is not the full arc", !late.happy);
  }

  printf("-- the new channels default to the old look\n");
  {
    BuddyPose base;
    check("no tilt by default", base.tilt == 0.0f);
    check("no head turn by default", base.turn == 0.0f);
    check("no tilt by default", base.tilt == 0.0f);
    check("idle never turns the head", buddyPose(BUDDY_IDLE, 1000, 1000, seed).turn == 0.0f);
    check("tool never turns the head", buddyPose(BUDDY_TOOL, 5000, 5000, seed).turn == 0.0f);
  }

  printf("-- breathing while idle and asleep\n");
  {
    float bobA = buddyPose(BUDDY_IDLE, 0, 0, seed).bob;
    float bobB = buddyPose(BUDDY_IDLE, 0, 900, seed).bob;
    check("idle breathes", fabsf(bobA - bobB) > 0.2f);
    float asleep = buddyPose(BUDDY_ASLEEP, 180000u + 1000u, 181000u, seed).bob;
    float asleepLater = buddyPose(BUDDY_ASLEEP, 180000u + 2500u, 182500u, seed).bob;
    check("light sleep breathes (S6)",
          fabsf(buddyPose(BUDDY_ASLEEP, 60000u, 60000u, seed).bob -
                buddyPose(BUDDY_ASLEEP, 64000u, 64000u, seed).bob) > 0.3f);
    check("deep sleep keeps breathing slowly (S1)", fabsf(asleep - asleepLater) > 0.5f);
  }

  printf("-- gesture rotation\n");
  BuddyGesture g0 = buddyGestureAt(0, seed);
  check("starts on the first gesture", g0.slot == 0 && g0.startMs == 0);
  check("a gesture lasts at least 3 s", buddyGestureAt(3000, seed).slot == 0);
  check("and at most 6 s", buddyGestureAt(6200, seed).slot >= 1);

  printf("-- thinking cycle\n");
  p = buddyPose(BUDDY_THINKING, 1000, 1000, seed);
  check("first gesture looks up-left", p.gazeY <= -8.0f);
  check("first gesture tilts the eyes", p.rot != 0.0f);
  check("first gesture squints one eye", p.lidR > p.lidL);
  int seenThinking[5] = {0};
  for (uint32_t age = 0; age < 20000; age += 100) {
    BuddyGesture g = buddyGestureAt(age, seed);
    seenThinking[g.slot % 5] = 1;
  }
  check("the cycle uses all five thinking gestures",
        seenThinking[0] && seenThinking[1] && seenThinking[2] &&
        seenThinking[3] && seenThinking[4]);
  bool tired = false;
  bool asleep = false;
  for (uint32_t age = 20000; age < 40000; age += 100) {
    BuddyGesture g = buddyGestureAt(age, seed);
    BuddyPose q = buddyPose(BUDDY_THINKING, age, age, seed);
    if (q.closed) asleep = true;
    if (g.slot % 8 == 5 && q.bottom > 0.2f) tired = true;
  }
  check("20 s+ adds the tired bottom-lid gesture", tired);
  check("thinking never falls asleep", !asleep);
  {
    // Chosen slots: P1 "barrido de lectura" (slot 6, from the start) and
    // P3 "duda" (slot 7, once the cycle grows to 8 after 20 s).
    float scanMin = 99.0f, scanMax = -99.0f;
    bool scanLid = false;
    for (uint32_t age = 0; age < 90000u; age += 20u) {
      BuddyGesture g = buddyGestureAt(age, seed);
      uint32_t count = age > 20000u ? 8u : 7u;
      if (g.slot % count != 6u) continue;
      BuddyPose q = buddyPose(BUDDY_THINKING, age, age, seed);
      if (q.gazeX < scanMin) scanMin = q.gazeX;
      if (q.gazeX > scanMax) scanMax = q.gazeX;
      if (q.lid >= 0.13f && q.lid <= 0.15f && q.bottom >= 0.05f) scanLid = true;
    }
    check("P1 scan reaches both sides", scanMin <= -13.0f && scanMax >= 13.0f);
    check("P1 scan carries the reading lid", scanLid);
    float doubtTilt = 0.0f, doubtLidL = 0.0f;
    bool blinkMid = false;
    for (uint32_t age = 20000u; age < 90000u; age += 10u) {
      BuddyGesture g = buddyGestureAt(age, seed);
      if (g.slot % 8u != 7u) continue;
      uint32_t inSlot = age - g.startMs;
      BuddyPose q = buddyPose(BUDDY_THINKING, age, age, seed);
      if (q.tilt > doubtTilt) doubtTilt = q.tilt;
      if (q.lidL > doubtLidL) doubtLidL = q.lidL;
      if (inSlot >= 2600u && inSlot < 2740u && q.blink) blinkMid = true;
    }
    check("P3 doubt tilts the head", doubtTilt >= 7.0f);
    check("P3 doubt squints one eye", doubtLidL >= 0.25f);
    check("P3 doubt blinks mid-slot", blinkMid);
  }

  printf("-- tool cycle\n");
  p = buddyPose(BUDDY_TOOL, 50, 50, seed);
  check("tool entry surprises (tall eyes, not touching)",
        p.surprise && p.ry > 56 && p.rx <= 50);
  int seenTool[4] = {0};
  bool doubleBlink = false;
  for (uint32_t age = 200; age < 30000; age += 50) {
    BuddyGesture g = buddyGestureAt(age, seed ^ 0x51ed270bu);
    uint32_t which = g.slot % 4;
    seenTool[which] = 1;
    if (which == 3 && buddyPose(BUDDY_TOOL, age, age, seed).blink) {
      doubleBlink = true;
    }
  }
  check("the tool cycle uses reading, focus, tension and double blink",
        seenTool[0] && seenTool[1] && seenTool[2] && seenTool[3]);
  check("the double blink fires in its gesture", doubleBlink);
  bool sigh = false;
  for (uint32_t age = 30000; age < 45000; age += 100) {
    BuddyGesture g = buddyGestureAt(age, seed ^ 0x51ed270bu);
    if (g.slot % 5 != 4) continue;
    BuddyPose q = buddyPose(BUDDY_TOOL, age, age, seed);
    if (q.lid >= 0.15f && q.gazeY > 0) sigh = true;
  }
  check("30 s+ adds the sigh gesture", sigh);

  printf("-- tool, error, done, offline\n");
  p = buddyPose(BUDDY_TOOL, 50, 50, seed);
  check("tool entry surprises (tall eyes, not touching)",
        p.surprise && p.ry > 56 && p.rx <= 50);
  p = buddyPose(BUDDY_ERROR, 1000, 1000, seed);
  check("error crosses the eyes", p.eyeGazeL > 0 && p.eyeGazeR < 0);
  p = buddyPose(BUDDY_DONE, 100, 100, seed);
  check("done is happy for the first second", p.happy);
  p = buddyPose(BUDDY_DONE, 2000, 2000, seed);
  check("done relaxes afterwards", !p.happy && p.lid > 0.0f);
  p = buddyPose(BUDDY_OFFLINE, 1000, 1000, seed);
  check("offline is dim", p.dim);
  p = buddyPose(BUDDY_UNCONFIGURED, 1000, 1000, seed);
  check("unconfigured is dim", p.dim);

  printf("-- blink rhythm\n");
  int blinks = 0;
  int frames = 0;
  for (uint32_t t = 0; t < 20000; t += 50) {
    if (buddyPose(BUDDY_IDLE, 1000, t, seed).blink) blinks++;
    frames++;
  }
  check("the idle face blinks", blinks > 0);
  check("but not constantly", blinks * 100 < frames * 30);

  printf("-- microsaccades\n");
  {
    // S1: 1-3 px jumps, one every 2-5 s while idle.
    float maxMag = 0.0f;
    uint32_t lastStart = 0;
    uint32_t minGap = 0xFFFFFFFFu;
    uint32_t maxGap = 0;
    int jumps = 0;
    bool moved = false;
    float prevToX = 0.0f;
    float prevToY = 0.0f;
    bool out_of_range = false;
    for (uint32_t t = 0; t < 120000; t += 50) {
      BuddySaccade s = buddySaccadeAt(t, seed);
      if (fabsf(s.x) > 3.001f || fabsf(s.y) > 3.001f) out_of_range = true;
      float m = fabsf(s.toX) > fabsf(s.toY) ? fabsf(s.toX) : fabsf(s.toY);
      if (m > maxMag) maxMag = m;
      if (s.startMs != lastStart) {
        if (lastStart) {
          uint32_t gap = s.startMs - lastStart;
          if (gap < minGap) minGap = gap;
          if (gap > maxGap) maxGap = gap;
        }
        lastStart = s.startMs;
        jumps++;
        if (fabsf(s.toX - prevToX) > 0.5f || fabsf(s.toY - prevToY) > 0.5f) {
          moved = true;
        }
        prevToX = s.toX;
        prevToY = s.toY;
      }
    }
    check("a microsaccade is 1-3 px, never more", maxMag >= 1.0f && maxMag <= 3.001f);
    check("the drawn gaze stays inside 3 px", !out_of_range);
    check("the eye looks somewhere every 2-5 s", minGap >= 2000 && maxGap <= 5000);
    check("there is a new look every few seconds", jumps >= 20);
    check("the fixation lands on a new point", moved);
    uint32_t fire = 0;
    for (uint32_t t = 200; t < 20000; t += 200) {
      if (buddySaccadeAt(t, seed).startMs == t - 1) {
        fire = t - 1;
        break;
      }
    }
    BuddySaccade at0 = buddySaccadeAt(fire, seed);
    BuddySaccade atEnd = buddySaccadeAt(fire + BUDDY_SACCADE_JUMP_MS, seed);
    check("the saccade starts from the previous fixation",
          fabsf(at0.x - at0.fromX) < 0.01f && fabsf(at0.y - at0.fromY) < 0.01f);
    check("and lands inside one jump window", fabsf(atEnd.x - atEnd.toX) < 0.01f &&
                                                 fabsf(atEnd.y - atEnd.toY) < 0.01f);
    check("a saccade is quick, under 100 ms", BUDDY_SACCADE_JUMP_MS <= 100);
  }

  printf("-- side glances\n");
  {
    // S7: every so often the idle eye looks to a side and comes back.
    int glances = 0;
    uint32_t lastStart = 0xFFFFFFFFu;
    float maxAbs = 0.0f;
    bool back_to_centre = false;
    for (uint32_t t = 0; t < 120000; t += 50) {
      BuddyGlance g = buddyGlanceAt(t, seed);
      if (g.startMs != lastStart) {
        lastStart = g.startMs;
        glances++;
      }
      if (fabsf(g.x) > maxAbs) maxAbs = fabsf(g.x);
      if (!g.active) back_to_centre = true;
    }
    check("the idle face looks to a side now and then", glances >= 6);
    check("the glance is a wide look, not a saccade", maxAbs >= 8.0f);
    check("and it stays on the glass", maxAbs <= 20.0f);
    check("the face comes back to centre", back_to_centre);
    BuddyGlance down = buddyGlanceAt(0, seed);
    BuddyGlance after = buddyGlanceAt(BUDDY_GLANCE_MS + 4000, seed);
    check("the glance expires", !down.active || !after.active);
  }

  printf("-- blink bursts\n");
  {
    // S2: random 2-6 s, with bursts and the occasional long blink.
    bool blink = false;
    bool prev = false;
    int blinks = 0;
    int longBlink = 0;
    uint32_t opened = 0;
    uint32_t minGap = 0xFFFFFFFFu;
    uint32_t maxGap = 0;
    uint32_t last = 0;
    for (uint32_t t = 0; t < 120000; t += 10) {
      blink = buddyBlinkAt(t, seed);
      if (blink && !prev) {
        blinks++;
        if (last) {
          uint32_t gap = t - last;
          if (gap < minGap) minGap = gap;
          if (gap > maxGap) maxGap = gap;
        }
        last = t;
        opened = t;
      }
      if (!blink && prev && (t - opened) > 200) longBlink++;
      prev = blink;
    }
    check("the idle face blinks", blinks >= 10);
    check("but leaves the eyes open most of the time", blinks < 45);
    check("some gaps are short: a burst", minGap < 1500u);
    check("some gaps are long, so it is not a timer", maxGap > 4500u);
    check("every gap is inside 300 ms - 12 s", minGap >= 250u && maxGap <= 12000u);
    check("a burst comes right after a blink", minGap < 600u);
    check("the regular rhythm stays inside 2-6 s",
          maxGap <= 6200u && minGap < 1500u);
    check("there is at least one long blink", longBlink > 0);
  }

  printf("-- deep sleep breathes (S1) and settles (S4)\n");
  {
    // S1: past three minutes the eyes stay shut (the 4 px bar) and the face
    // breathes: a 4.5 s swing and one long inhale per 9 s loop, no blink.
    bool allClosed = true, blinked = false;
    float bobMin = 99.0f, bobMax = -99.0f, glowMin = 99.0f, glowMax = -99.0f;
    int rxMin = 999, rxMax = -999;
    for (uint32_t t = 0; t < 9000u; t += 40u) {
      BuddyPose a = buddyPose(BUDDY_ASLEEP, 180000u + t, 180000u + t, seed);
      if (!a.closed) allClosed = false;
      if (a.blink) blinked = true;
      if (a.bob < bobMin) bobMin = a.bob;
      if (a.bob > bobMax) bobMax = a.bob;
      if (a.glow < glowMin) glowMin = a.glow;
      if (a.glow > glowMax) glowMax = a.glow;
      if (a.rx < rxMin) rxMin = a.rx;
      if (a.rx > rxMax) rxMax = a.rx;
    }
    BuddyPose asleep = buddyPose(BUDDY_ASLEEP, 190000, 5000, seed);
    check("deep sleep shuts the eyes", asleep.closed && allClosed);
    check("and never blinks", !blinked);
    check("deep sleep breathes slowly", bobMax > 1.5f && bobMin < -1.5f);
    check("the long inhale swells the eye", rxMax - rxMin >= 3);
    check("the glow follows the breath", glowMax - glowMin > 0.1f);

    // S4: one 8 s settle window every 120 s of sleep, never before.
    uint32_t tl = 99;
    check("no settle right after falling asleep", !buddySleepSettleAt(1000u, &tl));
    check("no settle at 30 s", !buddySleepSettleAt(30000u, &tl));
    check("no settle mid-epoch", !buddySleepSettleAt(60000u, &tl));
    check("settle starts at the second minute",
          buddySleepSettleAt(120000u, &tl) && tl == 0u);
    check("settle lasts 8 s", buddySleepSettleAt(127999u, &tl) && tl == 7999u);
    check("settle stops after 8 s", !buddySleepSettleAt(128000u, &tl));
    BuddyPose outside = buddyPose(BUDDY_ASLEEP, 300000u, 300000u, seed);
    check("outside the window deep sleep stays shut", outside.closed);
    BuddyPose settle = buddyPose(BUDDY_ASLEEP, 240000u + 2600u, 242600u, seed);
    check("the settle tilts and shifts the pair",
          settle.tilt > 3.0f && fabsf(settle.gazeX) > 2.0f && !settle.closed);
    BuddyPose peek = buddyPose(BUDDY_ASLEEP, 240000u + 4500u, 244500u, seed);
    check("the settle opens a crack to peek", !peek.closed && peek.open > 0.12f);
    BuddyPose nod = buddyPose(BUDDY_ASLEEP, 120000u + 2600u, 122600u, seed);
    check("the settle also plays over the nodding band",
          nod.tilt > 3.0f && nod.lid >= 0.3f && !nod.closed);
  }

  printf("-- idle distractions\n");
  {
    // S13: a bug crawls across the glass now and then; the eyes follow it.
    int events = 0;
    uint32_t lastId = 0xFFFFFFFFu;
    bool offscreen = false;
    bool wentWide = false;
    bool monotone = true;
    float prevX = 0;
    float lastStep = 0.0f;
    // A full day, because the bugs went from a 50 s drumbeat to the same rare
    // clock as every other idle event: roughly one an hour, never in your face.
    for (uint32_t t = 0; t < 24u * 3600u * 1000u; t += 200) {
      BuddyBug b = buddyBugAt(t, seed);
      if (b.active) {
        if (b.eventId != lastId) {
          events++;
          lastId = b.eventId;
          prevX = b.x;
          lastStep = 0.0f;
        }
        if (b.x < -25.0f || b.x > 345.0f || b.y < 10.0f || b.y > 160.0f) {
          offscreen = true;
        }
        float gx = 0, gy = 0;
        buddyBugGaze(b, &gx, &gy);
        if (fabsf(gx) > 22.01f || fabsf(gy) > 14.01f) offscreen = true;
        if (fabsf(gx) > 12.0f) wentWide = true;
        if (b.eventId == lastId) {
          // The bug never turns around inside one event: the step keeps its
          // sign for the whole crawl.
          float step = b.x - prevX;
          if (fabsf(step) > 0.5f) {
            if (lastStep != 0.0f && step * lastStep < 0.0f) monotone = false;
            lastStep = step;
          }
          prevX = b.x;
        }
      }
    }
    check("a bug shows up now and then", events >= 8);
    check("but the glass is not crawling with them", events <= 120);
    check("the bug stays on the glass", !offscreen);
    check("the eyes have to travel to follow it", wentWide);
    check("the bug crawls one way, it does not bounce", monotone);
    BuddyBug none = buddyBugAt(0, seed);
    check("the schedule is deterministic", none.active == buddyBugAt(0, seed).active);
  }

  printf("-- sleeping ZzZ\n");
  {
    // S15: three letters rise and fade on a loop, always moving up and right.
    int prevY[3] = {0, 0, 0};
    bool rises = true;
    bool fades = true;
    int minAlpha = 100, maxAlpha = 0;
    bool inBox = true;
    for (uint32_t t = 0; t < 4800; t += 40) {
      for (int i = 0; i < 3; i++) {
        int x = 0, y = 0, a = 0;
        buddyZzz(t, i, &x, &y, &a);
        if (x < 230 || x > 285 || y < 40 || y > 120) inBox = false;
        if (a < minAlpha) minAlpha = a;
        if (a > maxAlpha) maxAlpha = a;
        // A wrap from the top back to the bottom is the loop restarting, not a
        // fall: only a small backward step counts as going down.
        if (t > 0 && y > prevY[i] && (y - prevY[i]) < 40) rises = false;
        prevY[i] = y;
        if (a < 0 || a > 80) fades = false;
      }
    }
    check("a Z drifts up and to the right", rises);
    check("the letters stay next to the face", inBox);
    check("and fade as they rise", fades && minAlpha < 10 && maxAlpha > 60);
  }

  printf("-- waking up is an eased opening, not a pop\n");
  {
    // Item 7: from asleep the eyes open over ~100 ms. A shut eye is a different
    // shape (a bar), so the pose hands over to a nearly shut lid and the filter
    // does the rest; a hard pop is what this pins against.
    BuddyPose asleep;
    asleep.closed = true;
    asleep.lid = 0.0f;
    buddyWakeEyes(&asleep);
    check("the shut face lets go of the bar", !asleep.closed);
    check("and its target is a fully open eye", asleep.lid == 0.0f);
    check("waking is a startle", asleep.surprise && asleep.ry >= 60);
    check("and it is not a blink or a happy face",
          !asleep.blink && !asleep.happy);

    BuddyPose nodding;
    nodding.lid = 0.35f;
    nodding.lidR = 0.2f;
    nodding.blink = true;
    buddyWakeEyes(&nodding);
    check("a nodding face opens all the way and drops its blink",
          nodding.lid == 0.0f && nodding.lidR == 0.0f && nodding.surprise &&
              !nodding.blink);
  }

  printf("-- idle breathing\n");
  {
    // S3: a 4-5 s cycle moving the eye line about one pixel.
    checkNear("the breath has a 4.5 s cycle", buddyBreath(1000),
              buddyBreath(1000 + 4500), 0.01f);
    check("it moves", fabsf(buddyBreath(0) - buddyBreath(1125)) > 0.5f);
    float peak = 0.0f;
    float idlePeak = 0.0f;
    for (uint32_t t = 0; t < 4500; t += 20) {
      float b = buddyBreath(t);
      if (fabsf(b) > peak) peak = fabsf(b);
      float bob = buddyPose(BUDDY_IDLE, 1000, t, seed).bob;
      if (fabsf(bob) > idlePeak) idlePeak = fabsf(bob);
    }
    check("the breath is a full sine", peak > 0.98f);
    check("the idle eye line rises and falls about one pixel",
          idlePeak > 0.9f && idlePeak < 1.2f);
  }

  printf("-- idle events: rare, varied, and never on top of each other\n");
  {
    uint32_t seed2 = 0x5EED1234u;
    // Purity: the schedule is a function of the clock and the seed alone.
    BuddyIdleEvent a1 = buddyIdleEventAt(1234567u, seed2);
    BuddyIdleEvent a2 = buddyIdleEventAt(1234567u, seed2);
    check("the idle schedule is deterministic", a1.active == a2.active &&
                                                   a1.kind == a2.kind &&
                                                   a1.startMs == a2.startMs);

    // Rarity: over a simulated day, most of the clock has no event at all.
    const uint32_t DAY = 24u * 60u * 60u * 1000u;
    uint32_t busyMs = 0;
    uint32_t prevEnd = 0;
    bool overlap = false;
    uint32_t seen[16] = {0};
    int kinds = 0;
    BuddyIdleEvent last;
    for (uint32_t now = 0; now < DAY; now += 500u) {
      BuddyIdleEvent e = buddyIdleEventAt(now, seed2);
      if (!e.active) continue;
      busyMs += 500u;
      if (e.eventId != last.eventId) {
        // A new event: it must not start before the previous one ended.
        if (prevEnd != 0 && e.startMs < prevEnd) overlap = true;
        prevEnd = e.startMs + e.durationMs;
        last = e;
        if (e.kind < 16) seen[e.kind]++;
      }
    }
    check("idle events take under 8% of the day", busyMs * 100u < DAY * 8u);
    check("idle events take at least 1% of the day", busyMs * 100u > DAY * 1u);
    check("two idle events never overlap", !overlap);

    // Variety: every kind gets its turn over a day, so no event is dead code.
    for (int k = 1; k < (int)BUDDY_IDLE_COUNT; k++) {
      if (seen[k] > 0) kinds++;
    }
    check("every kind of idle event shows up", kinds == (int)BUDDY_IDLE_COUNT - 1);

    // Each event is short enough to live inside one epoch, so the "one event
    // per epoch" guarantee actually holds.
    bool tooLong = false;
    for (int k = 1; k < (int)BUDDY_IDLE_COUNT; k++) {
      if (buddyIdleDuration((uint8_t)k, 0x1234u) == 0) tooLong = true;
      if (buddyIdleDuration((uint8_t)k, 0x1234u) >= BUDDY_IDLE_EPOCH_MS) tooLong = true;
    }
    check("every event fits inside its epoch", !tooLong);

    // Every non-bug event has to actually move the eyes. This is the test that
    // keeps a new kind from being declared and then forgotten.
    bool allMove = true;
    for (int k = 1; k < (int)BUDDY_IDLE_COUNT; k++) {
      if (k == BUDDY_IDLE_BUG) continue;
      BuddyPose base;
      BuddyPose moved;
      BuddyIdleEvent e;
      e.active = true;
      e.kind = (uint8_t)k;
      e.hash = 0x00A50000u;
      e.durationMs = 3000;
      // Mid-event is where the effect peaks.
      e.t = 0.5f;
      buddyIdleApply(e, 1000u, &moved);
      bool same = moved.turn == base.turn && moved.tilt == base.tilt &&
                  moved.lid == base.lid && moved.lidL == base.lidL &&
                  moved.lidR == base.lidR && moved.gazeX == base.gazeX &&
                  moved.gazeY == base.gazeY && moved.bottom == base.bottom &&
                  moved.tremble == base.tremble && moved.ry == base.ry &&
                  !moved.surprise;
      if (same) allMove = false;
    }
    check("every idle event actually moves the eyes", allMove);

    // And none of them may run while Sofía is talking: the renderer cancels by
    // eventId, so the id has to be unique per event.
    uint32_t probe = 0;
    uint32_t probeEpoch = 0;
    for (uint32_t now = 0; now < DAY; now += 250u) {
      BuddyIdleEvent e = buddyIdleEventAt(now, seed2);
      if (e.active) {
        probe = e.eventId;
        probeEpoch = e.startMs / BUDDY_IDLE_EPOCH_MS;
        break;
      }
    }
    check("idle events carry the epoch as their id", probe == probeEpoch);

    // A shiver is short and a bug is long: the durations are not all the same.
    check("a shiver is quicker than a bug", buddyIdleDuration(BUDDY_IDLE_SHIVER, 1u) <
                                                 buddyIdleDuration(BUDDY_IDLE_BUG, 1u));
  }

  // The six idle events added on top of the original seven. Each one exists
  // because it does something structurally new; these checks pin down exactly
  // what, so a later tweak cannot quietly turn it into a copy of a neighbour.
  printf("\n-- the newer idle events\n");
  {
    struct Case {
      BuddyIdleKind kind;
      float t;
    };

    // Squint: narrows from BELOW. A heavy upper lid reads as sleepy, not focused.
    {
      BuddyPose p;
      BuddyIdleEvent e;
      e.active = true;
      e.kind = BUDDY_IDLE_SQUINT;
      e.hash = 0x11u;
      e.durationMs = buddyIdleDuration(BUDDY_IDLE_SQUINT, 0x11u);
      e.t = 0.5f;
      buddyIdleApply(e, 1000u, &p);
      check("squint narrows from below, not above", p.bottom > 0.2f && p.lid < 0.2f);
      check("squint leans in", p.grow > 1.0f);
    }

    // Bliss: shut and flattened, and explicitly NOT the doze's startle.
    {
      BuddyPose p;
      BuddyIdleEvent e;
      e.active = true;
      e.kind = BUDDY_IDLE_BLISS;
      e.hash = 0x22u;
      e.durationMs = buddyIdleDuration(BUDDY_IDLE_BLISS, 0x22u);
      e.t = 0.5f;
      buddyIdleApply(e, 1000u, &p);
      check("bliss closes the eyes", p.lid > 0.5f);
      // ry is PIXELS here (48 is normal). Writing a factor of 0.88 left the eye
      // at 1% of its size, so the range matters more than the exact value.
      check("bliss flattens without shrinking", p.ry >= 39 && p.ry < 48);
      check("bliss is not a startle", !p.surprise);
    }

    // Greet: the head turns, but the eyes come back LAST. Moving both in step
    // is a twitch; the lag is the whole gesture.
    {
      BuddyPose peak, tail;
      BuddyIdleEvent e;
      e.active = true;
      e.kind = BUDDY_IDLE_GREET;
      e.hash = 0x33u;
      e.durationMs = buddyIdleDuration(BUDDY_IDLE_GREET, 0x33u);
      e.t = 0.55f;
      buddyIdleApply(e, 1000u, &peak);
      e.t = 0.95f;
      buddyIdleApply(e, 1000u, &tail);
      check("greet turns the head", fabsf(peak.turn) > 0.15f);
      check("greet leaves the eyes a beat behind", fabsf(tail.gazeX) > 0.5f);
    }

    // Sheepish: the two eyes must DISAGREE. Both drifting together is just
    // looking away; one leading is what says "you caught me".
    {
      BuddyPose p;
      BuddyIdleEvent e;
      e.active = true;
      e.kind = BUDDY_IDLE_SHEEPISH;
      e.hash = 0x44u;
      e.durationMs = buddyIdleDuration(BUDDY_IDLE_SHEEPISH, 0x44u);
      e.t = 0.5f;
      buddyIdleApply(e, 1000u, &p);
      check("sheepish looks down", p.gazeY > 1.0f);
      check("sheepish eyes disagree", fabsf(p.eyeGazeR) > 0.5f);
      check("sheepish turns away", fabsf(p.turn) > 0.1f);
    }

    // Puff: the breath has to be visible in the eye itself. A breath that only
    // moves `bob` is invisible on a 1.47" glass at arm's length.
    {
      BuddyPose p;
      BuddyIdleEvent e;
      e.active = true;
      e.kind = BUDDY_IDLE_PUFF;
      e.hash = 0x55u;
      e.durationMs = buddyIdleDuration(BUDDY_IDLE_PUFF, 0x55u);
      e.t = 0.30f;   // top of the inhale
      buddyIdleApply(e, 1000u, &p);
      check("puff inflates the eye", p.ry > 50);
      check("puff lifts the chest", p.bob > 1.0f);
    }

    // Track: it crosses the glass instead of turning once and holding, which is
    // what separates it from Peek.
    {
      float minX = 1e9f, maxX = -1e9f, maxGrow = 1.0f;
      BuddyIdleEvent e;
      e.active = true;
      e.kind = BUDDY_IDLE_TRACK;
      e.hash = 0x66u;
      e.durationMs = buddyIdleDuration(BUDDY_IDLE_TRACK, 0x66u);
      for (int i = 0; i <= 40; ++i) {
        BuddyPose p;
        e.t = i / 40.0f;
        buddyIdleApply(e, 1000u, &p);
        if (p.gazeX < minX) minX = p.gazeX;
        if (p.gazeX > maxX) maxX = p.gazeX;
        if (p.grow > maxGrow) maxGrow = p.grow;
      }
      check("track crosses the whole glass", maxX > 8.0f && minX < -8.0f);
      check("track comes towards the glass", maxGrow > 1.01f);
    }
  }

  // --- the two quiet-time gestures -----------------------------------------
  //
  // They are not one more piece of business in the random idle pool: they are
  // about how long the face has been quiet. A stretch after four minutes of
  // nothing, and a look up at the owner every 45-105 s. Both are pure functions
  // of the idle age and the seed, so they can be pinned here.
  printf("\n-- quiet-time gestures\n");
  {
    check("no stretch during the first four minutes",
          !buddyStretchAt(BUDDY_STRETCH_PERIOD_MS - 1));
    check("the stretch starts at four minutes",
          buddyStretchAt(BUDDY_STRETCH_PERIOD_MS));
    check("the stretch lasts its documented window",
          buddyStretchAt(BUDDY_STRETCH_PERIOD_MS + BUDDY_STRETCH_MS - 1));
    check("the stretch ends after its window",
          !buddyStretchAt(BUDDY_STRETCH_PERIOD_MS + BUDDY_STRETCH_MS));
    check("the stretch comes back in the next period",
          buddyStretchAt(2 * BUDDY_STRETCH_PERIOD_MS + 10));
    check("the stretch is at most once every four minutes",
          BUDDY_STRETCH_PERIOD_MS >= 240000u);

    // One glance per epoch, always inside the first part of it, and never two
    // glances closer than the floor the design promises.
    int glances = 0;
    bool wasActive = false;
    uint32_t lastEnd = 0;
    bool wellBehaved = true;
    for (uint32_t age = 0; age < 12u * BUDDY_OWNER_EPOCH_MS; age += 10u) {
      BuddyOwnerLook look = buddyOwnerLookAt(age, 0xA5A5u);
      if (look.active && !wasActive) {
        glances++;
        const uint32_t offset = age % BUDDY_OWNER_EPOCH_MS;
        if (offset >= BUDDY_OWNER_SPREAD_MS) wellBehaved = false;
        if (lastEnd && age - lastEnd < 45000u) wellBehaved = false;
      }
      if (look.active) lastEnd = age + 10u;
      wasActive = look.active;
    }
    check("one look at the owner per epoch", glances == 12);
    check("every look starts early in its own epoch and never crowds the last one",
          wellBehaved);

    // The pose side: a quiet gesture must move the eyes without fighting the
    // idle life underneath.
    BuddyPose p;
    buddyQuietGestures(1000u, 7u, &p);
    check("no stretch, no look: the pose is untouched",
          p.gazeX == 0.0f && p.gazeY == 0.0f && p.lid == 0.0f);
    p = BuddyPose();
    buddyQuietGestures(BUDDY_STRETCH_PERIOD_MS + 700u, 7u, &p);
    check("the stretch lifts the gaze", p.gazeY < -4.0f);
    check("the stretch drops the lids", p.lid > 0.3f);
    check("the stretch narrows the eyes", p.rx < 48);

    // Drive a real owner look through the pose and check where it looks.
    uint32_t lookAge = 0;
    for (uint32_t age = 0; age < BUDDY_OWNER_EPOCH_MS; age += 10u) {
      BuddyOwnerLook l = buddyOwnerLookAt(age, 0xA5A5u);
      if (l.active && l.t > 0.4f && l.t < 0.6f) { lookAge = age; break; }
    }
    p = BuddyPose();
    buddyQuietGestures(lookAge, 0xA5A5u, &p);
    check("a look at the owner goes up and to the left",
          p.gazeX < -8.0f && p.gazeY < -3.0f);
    check("a look at the owner opens the eye a little", p.rx > 48);
  }

  printf("-- upcoming: the calendar reminder drives the escalation\n");
  {
    BuddyPose early;
    buddyUpcomingPose(20 * 60000, 20, 5000, &early);
    check("it looks up at the clock corner",
          early.gazeX > 5.0f && early.gazeY < -5.0f);
    check("it turns a little towards the clock", early.turn < 0.0f);
    check("early is calm: no shake", early.tremble < 0.01f);
    check("early barely opens the eye box", early.rx <= 52);

    BuddyPose near;
    buddyUpcomingPose(8 * 60000, 73, 8000, &near);
    check("nearer opens the eyes more", near.ry > early.ry);
    check("nearer lifts the lids", near.lid <= early.lid);

    BuddyPose starting;
    buddyUpcomingPose(2 * 60000, 93, 9000, &starting);
    check("the last stretch opens wider than near", starting.ry > near.ry);
    check("the last stretch shakes", starting.tremble > 0.1f);

    BuddyPose now;
    buddyUpcomingPose(-60000, 100, 0, &now);
    check("an event that started opens wide", now.surprise && now.ry >= 60);
    check("it is wider than the last stretch", now.ry > starting.ry);
    check("the started face is not shaking", now.tremble < 0.01f);

    BuddyPose blink1, blink2, gap, gap2;
    buddyUpcomingPose(-1000, 100, 100, &blink1);
    buddyUpcomingPose(-1000, 100, 400, &blink2);
    buddyUpcomingPose(-1000, 100, 800, &gap);
    buddyUpcomingPose(-1000, 100, 1200, &gap2);
    check("the first blink of the double", blink1.blink);
    check("the second blink of the double", blink2.blink);
    check("then the eyes stay open", !gap.blink && !gap2.blink);
  }

  printf("\n%s (%d failures)\n", g_failures == 0 ? "PASSED" : "FAILED",
         g_failures);
  return g_failures == 0 ? 0 : 1;
}
