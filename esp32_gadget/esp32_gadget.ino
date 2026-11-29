// ESP32 Gadget - seven screens on a Waveshare ESP32-S3-LCD-1.47B.
//
// Screens: CLOCK, SLOT MACHINE, DODGE (ASCII game), NETWORK, MUSIC, BUDDY and
// CONFIG (LCD and rear-LED brightness). One button drives everything: a short
// press acts on the current screen and a one-second hold opens the picker, where
// the owner's order and names apply.
//
// The serial console is a first-class part of the firmware, not debug leftovers.
// The panel has no readable bus, so `dump` (an ASCII render of the framebuffer)
// and `press`/`hold` (synthetic gestures) are how the display and the game can be
// verified without a finger on the board. See INSTALL.md.
#include <Arduino.h>
#include <WiFi.h>

#include "button.h"
#include "calendar.h"
#include "console.h"
#include "display.h"
#include "gfx.h"
#include "imu.h"
#include "net.h"
#include "power_policy.h"
#include "rgb.h"
#include "rotation.h"
#include "screen_buddy.h"
#include "buddy_led.h"
#include "screens.h"
#include "settings.h"
#include "spotify.h"
#include "weather.h"

static ButtonFsm s_button;
// The clock this loop is running at, so `setCpuFrequencyMhz` is called on the
// two transitions and never per pass (power_policy.h explains the rule).
static uint16_t s_cpuMhz = POWER_CPU_AWAKE_MHZ;

static void drawSplash() {
  gfxClear(GFX_BLACK);
  gfxTextCentered(26, 3, "ESP32", GFX_WHITE);
  gfxTextCentered(56, 3, "GADGET", gfxHex(0xFFD700));
  gfxHLine(40, 86, DISPLAY_W - 80, gfxHex(0x333333));
  gfxTextCentered(96, 1, "RELOJ TRAGAMONEDAS METEORITOS RED MUSICA SOFIA CONFIG",
                  gfxHex(0x8A8A8A));
  gfxTextCentered(112, 1, "CONECTATE A ESTA RED:", gfxHex(0x7A8CA0));
  gfxTextCentered(124, 2, settingsGet().apSsid, GFX_WHITE);
  gfxTextCentered(146, 1, "MANTENE 1S: MENU DE PANTALLAS", gfxHex(0xFFD700));
  displayPush(gfxBuffer());
}

// --- lifecycle --------------------------------------------------------------

void setup() {
  Serial.begin(115200);
  // A host that closes the port must never wedge the firmware: drop the write
  // instead of blocking on it.
  Serial.setTxTimeoutMs(0);

  // Reading the MAC for the default access point name needs the radio up.
  WiFi.persistent(false);
  WiFi.mode(WIFI_AP_STA);

  settingsBegin();

  if (!gfxBegin()) {
    Serial.println("FATAL: no framebuffer (PSRAM missing?)");
  }
  if (!displayBegin()) {
    Serial.println("FATAL: no panel buffer");
  }
  s_cpuMhz = (uint16_t)getCpuFrequencyMhz();
  // The mode, the lock and the stored image decide the first frame; the sensor
  // takes over from the first tick on if the owner left it in automatic.
  rotationBegin();
  displaySetBacklight(settingsGet().brightness);

  rgbBegin();
  // The bead level is persisted now, so it is restored before the first frame
  // instead of flashing the firmware default on every boot.
  rgbSetLevel(settingsGetRgbLevel());
  g_imuOk = imuBegin();
  pinMode(BTN_PIN, INPUT_PULLUP);

  // The first frame belongs to the owner, not to the sketch: a board with a
  // bridge wakes up as Sofía, while an unconfigured board keeps the text splash
  // because that splash names the access point it has to be joined to. The wake
  // must start after screensBegin so the face owns the glass and the first
  // screensTick can draw it; the splash keeps its place before netBegin.
  bool wakeAtBoot = buddyConfigured();
  if (!wakeAtBoot) drawSplash();

  netBegin();
  spotifyBegin();
  // El calendario tiene su propia tarea y su propio cliente TLS: no depende del
  // bridge y no comparte socket con Spotify ni con el long-poll de Sofía.
  calendarBegin();
  // El clima también tiene su propia tarea y su propio cliente TLS: no comparte
  // socket con el calendario ni con Spotify, y el vidrio sólo lee su snapshot.
  weatherBegin();
  screensBegin();
  if (wakeAtBoot) buddyWakeBegin(millis());

  Serial.printf("\n%s %s ready\n", "esp32-gadget", "1.0.0");
  Serial.printf("ap=%s  panel=http://%s\n", settingsGet().apSsid, NET_AP_IP);
  Serial.printf("imu=%s  heap=%lu\n", g_imuOk ? "ok" : "missing",
                (unsigned long)ESP.getFreeHeap());
  Serial.println("escribi 'help' para la consola");
}

void loop() {
  uint32_t now = millis();

  bool rawDown = digitalRead(BTN_PIN) == LOW;
  if (consoleSyntheticPressActive(now)) rawDown = true;

  ButtonEvent ev = s_button.update(rawDown, now);
  if (ev.longPress) {
    screensLongPress();
    // Report what actually happened: the picker opening is not a screen change,
    // and printing the old screen name there made the log read like a bug.
    if (screensMenuIsOpen()) {
      Serial.printf("hold -> menu en %s\n", screensMenuName());
    } else {
      Serial.printf("hold -> %s\n", screenName(screensCurrent()));
    }
  }
  if (ev.shortPress) {
    bool inMenu = screensMenuIsOpen();
    screensShortPress();
    if (inMenu) {
      Serial.printf("tap -> menu en %s\n", screensMenuName());
    } else {
      Serial.printf("tap en %s\n", screenName(screensCurrent()));
    }
  }

  consolePoll();
  netLoop();
  spotifyLoop();
  buddyLedTick(now);
  rgbTick();
  // After the network so a repaint requested by the panel and one requested by
  // the sensor land in the same frame.
  rotationTick(now);

  // The glass is the honest idle signal (power_policy.h): while it is lit the
  // core keeps the clock the FQBN boots with and the loop answers in 5 ms; once
  // the auto-off timer has turned it dark both knobs drop. Applied before the
  // frame so the first frame after a tap is already drawn at full speed.
  uint16_t wantMhz = powerCpuMhz(displayIsAwake());
  if (wantMhz != s_cpuMhz) {
    setCpuFrequencyMhz(wantMhz);
    s_cpuMhz = (uint16_t)getCpuFrequencyMhz();
  }

  if (screensTick(now, s_button.holdPermille(now))) {
    displayPush(gfxBuffer());
  }

  // Hand the core back between passes. Four times finer than a face frame while
  // the glass is lit, and a request's worth of patience while it is dark: this
  // loop has no blocking call of its own, so without the delay the task spins at
  // the full clock for the whole life of the board and the idle task never runs.
  vTaskDelay(pdMS_TO_TICKS(powerLoopDelayMs(displayIsAwake())));
}
