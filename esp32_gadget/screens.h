// Screen registry and shared chrome.
//
// The gadget is a four-screen carousel behind a picker: a one-second hold opens a
// centred menu with the screen names, a tap moves the highlight and a second hold
// enters. Each screen owns
// its own state and draws into the shared 320x172 framebuffer, returning
// whether it changed anything so an idle screen does not push 30 frames a
// second for nothing.
#pragma once

#include <Arduino.h>

#include "gfx.h"
#include "screen_name.h"

// Reloj, Tragamonedas and Meteoritos were removed and the remaining screens
// moved down to contiguous ids. Stored order, names and sleep masks migrate in
// settings.cpp through screen_layout.h.
#define SCREEN_NETWORK 0
#define SCREEN_MUSIC 1
#define SCREEN_BUDDY 2
#define SCREEN_SETTINGS 3
#define SCREEN_COUNT 4

// Shared layout bands, in landscape pixels. There is no header band: the screens
// own the whole canvas from y=0, and only the footer and hold bar are shared.
#define CHROME_FOOTER_Y 158
#define CHROME_HOLD_BAR_Y 168

// Ugly but deliberate palette: the clock must stay black-on-white, so the
// chrome uses the same neutrals the whole gadget reads as one device.
#define CHROME_DIM gfxHex(0x8A8A8A)
#define CHROME_LINE gfxHex(0x333333)

void screensBegin();

// Switches screen, calling the previous screen's exit and the next one's enter.
void screensGoTo(uint8_t index);
// Pushes the current framebuffer again without re-entering the screen. What a
// rotation change needs: the image is the same, only the blit is transposed
// differently, and re-running the enter hook would reset the CONFIG row and the
// pending tap of a screen that is still on the glass.
void screensRepaint();
void screensNext();
uint8_t screensCurrent();

// Screen picker: hold opens it, tap moves the highlight, hold enters.
bool screensMenuIsOpen();
// Name currently highlighted in the picker, or "" when it is closed.
const char *screensMenuName();
void screensMenuClose();

// Configured pick order: a permutation of screen ids. The order decides what a
// tap walks through in the picker and what "next" means.
void screensGetOrder(uint8_t *out);
bool screensSetOrder(const uint8_t *order);

// Owner-chosen name for one screen. Cleaned with `screenNameClean`, stored in
// NVS and persisted across power cycles; an empty name restores the built-in
// one. The returned name is what was stored, so the API and the panel can keep
// accents while the glass folds them with `textFoldAscii`.
bool screensSetName(uint8_t index, const char *name);
void screensResetNames();

// Draws the active screen and the long-press indicator. Returns true when the
// framebuffer changed and needs to be pushed to the panel. While the panel is
// asleep it draws nothing and reports no change.
bool screensTick(uint32_t nowMs, uint16_t holdPermille);

// Button gestures forwarded to the active screen.
void screensShortPress();
void screensLongPress();

const char *screenName(uint8_t index);

// --- chrome, used by the screen modules -------------------------------------

// Centred hint at the bottom of the canvas.
void chromeFooter(const char *hint);
// Progress toward the long-press threshold, drawn above the footer.
void chromeHoldBar(uint16_t permille);
// Right-aligned text helper, returns the left edge it used.
int gfxTextRight(int rightX, int y, int scale, const char *text, uint16_t color);

// --- screen modules ---------------------------------------------------------

// True once the IMU has answered. Set by the sketch during startup.
extern bool g_imuOk;

void netEnter();
bool netTick(uint32_t nowMs);
void netShortPress();

// Spotify "now playing". Appended last on purpose: the screen indices are part
// of the HTTP API, so inserting a screen earlier would move what an existing
// panel already controls.
void musicEnter();
void musicLeave();
bool musicTick(uint32_t nowMs);
void musicShortPress();

// Brightness configuration. The only screen whose gestures are not a plain tap:
// a tap raises the highlighted value and a double tap moves the highlight, while
// the hold still opens the picker so the screen can never trap the owner.
void configEnter();
// Persists a value whose debounced NVS write has not fired yet.
void configLeave();
bool configTick(uint32_t nowMs);
void configShortPress();
// Claims a long press while the calibration wizard is open, so a hold cancels it
// instead of opening the screen menu. Returns false otherwise.
bool configLongPress();
// The wizard owns the glass and the sensor while it runs: CONFIG is then kept
// awake and the image is not auto-rotated by the very tilts being measured.
bool configWizardActive();
// Starts the wizard from outside the screen (the panel's "recalibrar" button);
// only meaningful after screensGoTo(SCREEN_SETTINGS).
void configStartCalibration();
