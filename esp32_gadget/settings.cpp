#include "settings.h"

#include <Preferences.h>
#include <esp_mac.h>

#include "buddy_face.h"
#include "buddy_url.h"
#include "config_value.h"
#include "display.h"
#include "rotation_policy.h"
#include "screen_layout.h"
#include "screen_sleep.h"

static Preferences s_prefs;
// Cached UI accent: read once at boot, updated by the panel, never from NVS on
// a draw (the screens ask for it every frame).
static uint32_t s_uiColor = SETTINGS_UI_COLOR_DEFAULT;
// Cached the same way: the face reads it on every draw.
static uint32_t s_buddyEyeColor = BUDDY_EYE_COLOR_DEFAULT;
static Settings s_settings;
static bool s_loaded = false;

static void copyInto(char *dst, size_t cap, const char *src) {
  if (!src) src = "";
  size_t n = strlen(src);
  if (n >= cap) n = cap - 1;
  memcpy(dst, src, n);
  dst[n] = '\0';
}

static void deriveApSsid(char *out, size_t cap) {
  // Last three bytes of the factory MAC keep the default name unique between
  // boards, which matters as soon as two of them sit on the same table.
  // esp_read_mac reads the eFuse directly: WiFi.macAddress() returns zeros until
  // the radio has actually started, which produced a useless -000000 default.
  uint8_t mac[6] = {0};
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  snprintf(out, cap, "ESP32-GADGET-%02X%02X%02X", mac[3], mac[4], mac[5]);
}

void settingsResetDefaults() {
  Settings &s = s_settings;
  memset(&s, 0, sizeof(s));
  s.staSsid[0] = '\0';
  s.staPass[0] = '\0';
  deriveApSsid(s.apSsid, sizeof(s.apSsid));
  copyInto(s.apPass, sizeof(s.apPass), SETTINGS_AP_PASS_DEFAULT);
  s.tzOffsetHours = -3;  // Tucuman, Argentina: no daylight saving
  // 90% lit the panel beautifully and baked the board: the backlight is a lamp
  // glued to an already warm chip, and half of it is still readable in a lit
  // room. The owner can still turn it up from CONFIG, it is stored per device.
  s.brightness = 50;
  s.slotHighScore = 0;
  s.gameHighScore = 0;
  s.clock24h = true;
}

// One-time move from the seven-screen layout to the four-screen one.
//
// The old ids 0..2 (Reloj, Tragamonedas, Meteoritos) disappeared and the rest
// moved down by three. Order, per-screen names and the auto-off mask are all
// keyed by screen id in NVS, so they have to move together before the picker
// reads them: otherwise a stored name for Reloj would rename RED, and the sleep
// mask would put MUSICA to sleep instead of the network screen. `scrV` makes the
// migration run once and never touch keys written by the new layout.
static void migrateScreenLayout() {
  const uint8_t version = s_prefs.getUChar("scrV", 0);
  if (version >= SCREEN_LAYOUT_VERSION) return;

  // Order and names only ever moved once, from the 7-screen layout. A board
  // already at version 2 has the new keys and must not have them remapped again.
  if (version < 2) {
    uint8_t oldOrder[SCREEN_LAYOUT_OLD_COUNT];
    if (s_prefs.getBytesLength("order") == SCREEN_LAYOUT_OLD_COUNT &&
        s_prefs.getBytes("order", oldOrder, sizeof(oldOrder)) ==
            sizeof(oldOrder)) {
      uint8_t newOrder[SCREEN_LAYOUT_COUNT];
      if (screenLayoutMigrateOrder(oldOrder, SCREEN_LAYOUT_OLD_COUNT, newOrder,
                                   SCREEN_LAYOUT_COUNT)) {
        s_prefs.putBytes("order", newOrder, SCREEN_LAYOUT_COUNT);
      } else {
        s_prefs.remove("order");
      }
    }

    char names[SCREEN_LAYOUT_COUNT][SCREEN_NAME_MAX + 1];
    bool hasName[SCREEN_LAYOUT_COUNT] = {false};
    for (uint8_t i = 0; i < SCREEN_LAYOUT_COUNT; i++) {
      names[i][0] = '\0';
      char key[8];
      snprintf(key, sizeof(key), "sn%d", screenLayoutNameSource(i));
      size_t got = s_prefs.getBytesLength(key);
      if (got == 0 || got > SCREEN_NAME_MAX) continue;
      if (s_prefs.getBytes(key, names[i], got) != got) continue;
      names[i][got] = '\0';
      char cleaned[SCREEN_NAME_MAX + 1];
      if (screenNameClean(names[i], cleaned, sizeof(cleaned))) {
        snprintf(names[i], sizeof(names[i]), "%s", cleaned);
        hasName[i] = true;
      }
    }
    for (uint8_t i = 0; i < 10; i++) {
      char key[8];
      snprintf(key, sizeof(key), "sn%u", (unsigned)i);
      s_prefs.remove(key);
    }
    for (uint8_t i = 0; i < SCREEN_LAYOUT_COUNT; i++) {
      if (!hasName[i]) continue;
      char key[8];
      snprintf(key, sizeof(key), "sn%u", (unsigned)i);
      s_prefs.putBytes(key, names[i], strlen(names[i]));
    }
  }

  // The mask is a scalar UChar, so isKey is the right probe; getBytesLength
  // returns 0 for it and that bug left the old bits in place on version 2.
  if (s_prefs.isKey("slpMask")) {
    uint8_t oldMask = s_prefs.getUChar("slpMask", 0);
    s_prefs.putUChar("slpMask", screenLayoutMigrateMask(oldMask));
  }
  s_prefs.putUChar("scrV", SCREEN_LAYOUT_VERSION);
}

void settingsBegin() {
  settingsResetDefaults();

  if (!s_prefs.begin("gadget", false)) return;
  migrateScreenLayout();

  s_uiColor = s_prefs.getUInt("uiClr", SETTINGS_UI_COLOR_DEFAULT) & 0xFFFFFFu;
  s_buddyEyeColor =
      s_prefs.getUInt("bdEye", BUDDY_EYE_COLOR_DEFAULT) & 0xFFFFFFu;

  size_t got = s_prefs.getBytesLength("cfg");
  if (got == sizeof(Settings)) {
    s_prefs.getBytes("cfg", &s_settings, sizeof(Settings));
    // A short read or an older layout leaves a zeroed struct; fall back to the
    // defaults rather than booting with an empty name. The -000000 suffix is
    // also repaired, because earlier builds stored it before the MAC was
    // readable.
    if (s_settings.apSsid[0] == '\0' ||
        strcmp(s_settings.apSsid + strlen(s_settings.apSsid) - 7, "-000000") == 0) {
      deriveApSsid(s_settings.apSsid, sizeof(s_settings.apSsid));
    }
    if (s_settings.brightness > 100) s_settings.brightness = 50;
    // Migration: everything up to this build used a word-like password.
    if (strcmp(s_settings.apPass, SETTINGS_AP_PASS_LEGACY) == 0) {
      copyInto(s_settings.apPass, sizeof(s_settings.apPass),
               SETTINGS_AP_PASS_DEFAULT);
      settingsSave();
    }
    if (s_settings.tzOffsetHours < -12 || s_settings.tzOffsetHours > 14) {
      s_settings.tzOffsetHours = -3;
    }
  } else {
    settingsSave();
  }
  s_loaded = true;
}

bool settingsSave() {
  // The struct is stored whole, so the string fields are re-terminated first in
  // case a caller filled them without the room for a terminator.
  s_settings.staSsid[SETTINGS_SSID_MAX] = '\0';
  s_settings.staPass[SETTINGS_PASS_MAX] = '\0';
  s_settings.apSsid[SETTINGS_AP_SSID_MAX] = '\0';
  s_settings.apPass[SETTINGS_AP_PASS_MAX] = '\0';
  return s_prefs.putBytes("cfg", &s_settings, sizeof(Settings)) ==
         sizeof(Settings);
}

const Settings &settingsGet() { return s_settings; }
Settings &settingsMutable() { return s_settings; }

bool settingsHasSta() { return s_settings.staSsid[0] != '\0'; }

// Kept out of the settings blob on purpose: the blob is versioned only by its
// size, so adding a field would make every stored credential unreadable.
uint8_t settingsGetOrientation() {
  uint8_t value = s_prefs.getUChar("orient", ORIENT_DEFAULT);
  return value > 3 ? ORIENT_DEFAULT : value;
}

void settingsSetOrientation(uint8_t value) {
  if (value > 3) value = ORIENT_DEFAULT;
  s_prefs.putUChar("orient", value);
}

// Automatic rotation. The mode byte is the same numbering `orient` always used
// plus ROT_MODE_AUTO, so a board upgraded from the build that only had the
// orientation keeps working: with no `rotMode` key the image follows the sensor
// and the first usable sample anchors it to the rotation already stored.
uint8_t settingsGetRotationMode() {
  if (!s_loaded && !s_prefs.begin("gadget", true)) return ROT_MODE_AUTO;
  uint8_t value = s_prefs.getUChar("rotMode", ROT_MODE_AUTO);
  return value <= ROT_MODE_AUTO ? value : ROT_MODE_AUTO;
}

void settingsSetRotationMode(uint8_t mode) {
  if (!s_loaded && !s_prefs.begin("gadget", false)) return;
  if (mode > ROT_MODE_AUTO) mode = ROT_MODE_AUTO;
  s_prefs.putUChar("rotMode", mode);
}

bool settingsGetRotationLocked() {
  if (!s_loaded && !s_prefs.begin("gadget", true)) return false;
  return s_prefs.getBool("rotLock", false);
}

void settingsSetRotationLocked(bool locked) {
  if (!s_loaded && !s_prefs.begin("gadget", false)) return;
  s_prefs.putBool("rotLock", locked);
}

uint32_t settingsGetUiColor() { return s_uiColor; }

bool settingsSetUiColor(uint32_t rgb) {
  s_uiColor = rgb & 0xFFFFFFu;
  if (!s_loaded && !s_prefs.begin("gadget", false)) return false;
  return s_prefs.putUInt("uiClr", s_uiColor);
}

uint32_t settingsGetBuddyEyeColor() { return s_buddyEyeColor; }

bool settingsSetBuddyEyeColor(uint32_t rgb) {
  s_buddyEyeColor = rgb & 0xFFFFFFu;
  if (!s_loaded && !s_prefs.begin("gadget", false)) return false;
  return s_prefs.putUInt("bdEye", s_buddyEyeColor);
}

// The bead's intensity used to live only in RAM, so every reboot dropped it back
// to the firmware default. It now has its own key, read once at boot and written
// by both the CONFIG screen and the panel.
uint8_t settingsGetRgbLevel() {
  if (!s_loaded && !s_prefs.begin("gadget", true)) {
    return SETTINGS_RGB_LEVEL_DEFAULT;
  }
  return s_prefs.getUChar("rgbLvl", SETTINGS_RGB_LEVEL_DEFAULT);
}

bool settingsSetRgbLevel(uint8_t level) {
  if (!s_loaded && !s_prefs.begin("gadget", false)) return false;
  return s_prefs.putUChar("rgbLvl", level) == 1;
}

bool settingsSetLcdBrightness(uint8_t percent) {
  uint8_t value = cfgClampLcd((int)percent);
  if (s_settings.brightness == value) return true;
  s_settings.brightness = value;
  return settingsSave();
}

// Network (0) is the only screen that is just ambient information now; Sofía
// owns the clock in her HUD, and MUSICA/CONFIG stay dark-free because they are
// being used.
#define SCREEN_TIMEOUT_DEFAULT_SEC 120
#define SCREEN_TIMEOUT_DEFAULT_MASK 0x01

ScreenTimeout settingsGetScreenTimeout() {
  ScreenTimeout t;
  t.seconds = s_prefs.getUShort("slpSec", SCREEN_TIMEOUT_DEFAULT_SEC);
  t.mask = s_prefs.getUChar("slpMask", SCREEN_TIMEOUT_DEFAULT_MASK);
  if (!screenSleepSecondsValid((int)t.seconds)) {
    t.seconds = SCREEN_TIMEOUT_DEFAULT_SEC;
  }
  return t;
}

void settingsSetScreenTimeout(const ScreenTimeout &t) {
  uint16_t seconds = screenSleepSecondsValid((int)t.seconds)
                         ? t.seconds
                         : (uint16_t)SCREEN_SLEEP_MAX_SEC;
  s_prefs.putUShort("slpSec", seconds);
  s_prefs.putUChar("slpMask", t.mask);
}

SteerCalibration settingsGetSteerCalibration() {
  SteerCalibration cal;
  cal.latAxis = s_prefs.getUChar("stLat", 0);
  cal.upAxis = s_prefs.getUChar("stUp", 2);
  cal.sign = (int8_t)s_prefs.getChar("stSign", 1);
  cal.signY = (int8_t)s_prefs.getChar("stSignY", 1);
  cal.gain = s_prefs.getUChar("stGain", 100);
  cal.valid = s_prefs.getBool("stValid", false);
  cal.baseline = s_prefs.getFloat("stBase", 0.0f);
  cal.baselineY = s_prefs.getFloat("stBaseY", 0.0f);
  if (cal.latAxis > 2) cal.latAxis = 0;
  if (cal.upAxis > 2) cal.upAxis = 2;
  if (cal.gain == 0) cal.gain = 100;
  if (cal.sign == 0) cal.sign = 1;
  if (cal.signY == 0) cal.signY = 1;
  return cal;
}

void settingsSetSteerCalibration(const SteerCalibration &cal) {
  s_prefs.putUChar("stLat", cal.latAxis);
  s_prefs.putUChar("stUp", cal.upAxis);
  s_prefs.putChar("stSign", cal.sign);
  s_prefs.putChar("stSignY", cal.signY);
  s_prefs.putUChar("stGain", cal.gain);
  s_prefs.putBool("stValid", cal.valid);
  s_prefs.putFloat("stBase", cal.baseline);
  s_prefs.putFloat("stBaseY", cal.baselineY);
}

bool settingsSetSteerValues(uint8_t latAxis, uint8_t upAxis, int8_t sign,
                            int8_t signY, uint8_t gain) {
  if (latAxis > 2 || upAxis > 2 || latAxis == upAxis) return false;
  SteerCalibration cal = settingsGetSteerCalibration();
  cal.latAxis = latAxis;
  cal.upAxis = upAxis;
  cal.sign = sign < 0 ? -1 : 1;
  cal.signY = signY < 0 ? -1 : 1;
  cal.gain = gain == 0 ? 100 : gain;
  cal.valid = true;
  settingsSetSteerCalibration(cal);
  return true;
}

void settingsResetSteerCalibration() {
  SteerCalibration cal = settingsGetSteerCalibration();
  cal.valid = false;
  cal.baseline = 0.0f;
  cal.baselineY = 0.0f;
  settingsSetSteerCalibration(cal);
}

void settingsSwapSteerAxis() {
  SteerCalibration cal = settingsGetSteerCalibration();
  uint8_t other = (uint8_t)(3 - cal.latAxis - cal.upAxis);
  if (other > 2 || other == cal.upAxis) return;
  cal.latAxis = other;
  // Both baselines belong to the axes of the previous calibration.
  cal.baseline = 0.0f;
  cal.baselineY = 0.0f;
  cal.valid = true;
  settingsSetSteerCalibration(cal);
}

// --- screen order -----------------------------------------------------------

void settingsGetScreenOrder(uint8_t *out, uint8_t count) {
  if (!out || count == 0) return;
  for (uint8_t i = 0; i < count; i++) out[i] = i;  // default: natural order
  if (!s_loaded && !s_prefs.begin("gadget", true)) return;
  uint8_t storage[8];
  if (count > sizeof(storage)) return;
  size_t got = s_prefs.getBytesLength("order");
  if (got == (size_t)count) {
    if (s_prefs.getBytes("order", storage, count) != count) return;
  } else if (count > 1 && got == (size_t)count - 1) {
    // Upgrade from the firmware that had one screen fewer: the new screen goes
    // last, the owner's order survives, and the migrated order is persisted so
    // the next boot does not migrate again.
    if (s_prefs.getBytes("order", storage, got) != got) return;
    storage[count - 1] = (uint8_t)(count - 1);
    s_prefs.putBytes("order", storage, count);
  } else {
    return;
  }
  for (uint8_t i = 0; i < count; i++) out[i] = storage[i];
}

bool settingsSetScreenOrder(const uint8_t *order, uint8_t count) {
  if (!order || count == 0 || count > 8) return false;
  if (!s_loaded && !s_prefs.begin("gadget", false)) return false;
  return s_prefs.putBytes("order", order, count) == count;
}

// --- buddy bridge -----------------------------------------------------------

// Where the local bridge for Sofía listens when the owner has not changed it.
#define BUDDY_URL_DEFAULT "http://192.168.100.64:8787"

void settingsGetBuddyUrl(char *out, size_t cap) {
  if (!out || cap == 0) return;
  out[0] = '\0';
  if (!s_loaded && !s_prefs.begin("gadget", true)) return;
  String value = s_prefs.getString("bdUrl", BUDDY_URL_DEFAULT);
  snprintf(out, cap, "%s", value.c_str());
}

void settingsGetBuddyToken(char *out, size_t cap) {
  if (!out || cap == 0) return;
  out[0] = '\0';
  if (!s_loaded && !s_prefs.begin("gadget", true)) return;
  String value = s_prefs.getString("bdTok", "");
  snprintf(out, cap, "%s", value.c_str());
}

bool settingsSetBuddyUrl(const char *url) {
  if (!url) return false;
  if (!s_loaded && !s_prefs.begin("gadget", false)) return false;
  // A value the transport cannot use is worse than no value: it would be stored,
  // read back, and fail every poll with no explanation. Store the normalised
  // form (lowercase scheme, no trailing slash) so what comes back out of NVS is
  // what the parser will accept.
  BuddyUrl parsed;
  if (buddyUrlParse(url, &parsed) != BUDDY_URL_OK) return false;
  return s_prefs.putString("bdUrl", parsed.base) > 0;
}

bool settingsSetBuddyToken(const char *token) {
  if (!s_loaded && !s_prefs.begin("gadget", false)) return false;
  if (!token || !*token) {
    // Clearing the token is how the owner unpairs the face.
    s_prefs.remove("bdTok");
    return true;
  }
  if (strlen(token) > SETTINGS_BUDDY_TOKEN_MAX) return false;
  return s_prefs.putString("bdTok", token) > 0;
}

void settingsGetBuddyAskToken(char *out, size_t cap) {
  if (!out || cap == 0) return;
  out[0] = '\0';
  if (!s_loaded && !s_prefs.begin("gadget", true)) return;
  String value = s_prefs.getString("bdAsk", "");
  snprintf(out, cap, "%s", value.c_str());
}

bool settingsSetBuddyAskToken(const char *token) {
  if (!s_loaded && !s_prefs.begin("gadget", false)) return false;
  if (!token || !*token) {
    // Borrar el token de administración deja el equipo en sólo lectura, que es
    // exactamente lo que el panel promete cuando dice "olvidar".
    s_prefs.remove("bdAsk");
    return true;
  }
  if (strlen(token) > SETTINGS_BUDDY_ASK_TOKEN_MAX) return false;
  return s_prefs.putString("bdAsk", token) > 0;
}

// --- screen names -----------------------------------------------------------

// "sn0".."sn9": short enough for the 15-byte NVS key limit and independent per
// screen, so renaming one never rewrites the others.
static void screenNameKey(uint8_t index, char *out, size_t cap) {
  snprintf(out, cap, "sn%u", (unsigned)index);
}

bool settingsGetScreenName(uint8_t index, char *out, size_t cap) {
  if (!out || cap == 0) return false;
  out[0] = '\0';
  if (!s_loaded && !s_prefs.begin("gadget", true)) return false;
  char key[8];
  screenNameKey(index, key, sizeof(key));
  // Stored as raw bytes, not as a String: the value is at most
  // SCREEN_NAME_MAX bytes by construction and this path runs on every boot.
  size_t got = s_prefs.getBytesLength(key);
  if (got == 0 || got >= cap) return false;
  if (s_prefs.getBytes(key, out, got) != got) return false;
  out[got] = '\0';
  return out[0] != '\0';
}

bool settingsSetScreenName(uint8_t index, const char *name) {
  if (!s_loaded && !s_prefs.begin("gadget", false)) return false;
  char key[8];
  screenNameKey(index, key, sizeof(key));
  if (!name || !*name) {
    s_prefs.remove(key);
    return true;
  }
  size_t n = strlen(name);
  if (n > SCREEN_NAME_MAX) return false;
  return s_prefs.putBytes(key, name, n) == n;
}

// --- web panel credentials ---------------------------------------------------
//
// `tools/gen_admin_defaults.py` writes the `.env` pair into this header as a salt
// and a digest. It is git-ignored, so a clean checkout has no header at all and
// that is a supported state: the firmware compiles and seeds the documented
// fallback, which the panel then forces the owner to change.
#if defined(__has_include)
#if __has_include("admin_seed.h")
#include "admin_seed.h"
#endif
#endif

#ifndef ADMIN_SEED_PRESENT
#define ADMIN_SEED_PRESENT 0
#endif

static AdminCredentials s_admin;
static bool s_adminLoaded = false;

// Salt of the no-.env fallback. Fixed on purpose: that password is public
// knowledge anyway, and what protects the board is the forced change, not the
// salt.
static const uint8_t ADMIN_FALLBACK_SALT[ADMIN_SALT_LEN] = {
    0x67, 0x61, 0x64, 0x67, 0x65, 0x74, 0x2d, 0x66,
    0x61, 0x6c, 0x6c, 0x62, 0x61, 0x63, 0x6b, 0x21};

// Reads the stored pair. False when any key is missing or has the wrong shape,
// which is exactly when the seed has to run: a value written by an older build
// must never be half-trusted.
static bool adminReadStored() {
  if (!s_loaded && !s_prefs.begin("gadget", true)) return false;
  if (s_prefs.getBytesLength("adSalt") != ADMIN_SALT_LEN) return false;
  if (s_prefs.getBytesLength("adHash") != ADMIN_HASH_LEN) return false;
  String user = s_prefs.getString("adUser", "");
  if (user.length() == 0 || user.length() > ADMIN_USER_MAX) return false;
  copyInto(s_admin.user, sizeof(s_admin.user), user.c_str());
  if (s_prefs.getBytes("adSalt", s_admin.salt, ADMIN_SALT_LEN) != ADMIN_SALT_LEN) {
    return false;
  }
  if (s_prefs.getBytes("adHash", s_admin.hash, ADMIN_HASH_LEN) != ADMIN_HASH_LEN) {
    return false;
  }
  s_admin.isDefault = s_prefs.getBool("adDef", false);
  return true;
}

static bool adminStore() {
  if (!s_loaded && !s_prefs.begin("gadget", false)) return false;
  bool ok = s_prefs.putString("adUser", s_admin.user) > 0;
  ok = ok && s_prefs.putBytes("adSalt", s_admin.salt, ADMIN_SALT_LEN) == ADMIN_SALT_LEN;
  ok = ok && s_prefs.putBytes("adHash", s_admin.hash, ADMIN_HASH_LEN) == ADMIN_HASH_LEN;
  ok = ok && s_prefs.putBool("adDef", s_admin.isDefault);
  return ok;
}

static void adminSeed() {
  memset(&s_admin, 0, sizeof(s_admin));
#if ADMIN_SEED_PRESENT
  memcpy(s_admin.salt, ADMIN_SEED_SALT, ADMIN_SALT_LEN);
  memcpy(s_admin.hash, ADMIN_SEED_HASH, ADMIN_HASH_LEN);
  copyInto(s_admin.user, sizeof(s_admin.user), ADMIN_SEED_USER);
  s_admin.isDefault = false;
#else
  memcpy(s_admin.salt, ADMIN_FALLBACK_SALT, ADMIN_SALT_LEN);
  copyInto(s_admin.user, sizeof(s_admin.user), "admin");
  adminHashDerive(s_admin.salt, s_admin.user, "admin", s_admin.hash);
  s_admin.isDefault = true;
#endif
  adminStore();
}

const AdminCredentials &settingsGetAdmin() {
  if (!s_adminLoaded) {
    s_adminLoaded = true;
    memset(&s_admin, 0, sizeof(s_admin));
    if (!adminReadStored()) adminSeed();
  }
  return s_admin;
}

bool settingsSetAdminCredentials(const char *user, const uint8_t *salt,
                                 const uint8_t *hash, bool isDefault) {
  if (!user || !salt || !hash) return false;
  if (!adminUserValid(user)) return false;
  settingsGetAdmin();  // make sure the cache holds the previous pair first
  copyInto(s_admin.user, sizeof(s_admin.user), user);
  memcpy(s_admin.salt, salt, ADMIN_SALT_LEN);
  memcpy(s_admin.hash, hash, ADMIN_HASH_LEN);
  s_admin.isDefault = isDefault;
  return adminStore();
}

bool settingsAdminMatches(const char *user, const char *pass) {
  const AdminCredentials &creds = settingsGetAdmin();
  return adminCredentialsMatch(user, pass, creds.user, creds.salt, creds.hash);
}

bool settingsResetAdminCredentials() {
  s_adminLoaded = true;
  memset(&s_admin, 0, sizeof(s_admin));
  if (!s_loaded && !s_prefs.begin("gadget", false)) return false;
  s_prefs.remove("adUser");
  s_prefs.remove("adSalt");
  s_prefs.remove("adHash");
  s_prefs.remove("adDef");
  adminSeed();
  return true;
}
