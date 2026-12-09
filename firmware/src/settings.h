#pragma once
// Runtime configuration, with the compile-time values as its defaults.
//
// WHY THIS EXISTS. Seventeen things that are properly per-household -- the WiFi
// credentials, the MQTT broker, the Hatch account, the baby's birth weight and
// date, and the BLE address of the scale itself -- were #defines baked into the
// image. Changing any of them meant a toolchain, a checkout and a rebuild, so
// nobody but the author could ever own one of these. The scale's MAC was the
// worst of them: it sat as a string literal in app8.cpp, in a public repo, and a
// new owner has no way to discover their own scale's address anyway.
//
// THE RULE: NVS first, the compile-time value as the fallback. An absent key
// yields exactly what the old build did, so a device whose NVS has never been
// written behaves bit-for-bit as before. (Same contract the calibration keys
// already follow -- see g_calFromNvs in app8.cpp.)
//
// WHAT IS DELIBERATELY NOT HERE:
//   LOG_PORT -- `static WiFiServer logServer(LOG_PORT)` is a global constructor,
//     so it runs before setup() and therefore before NVS exists. It is a
//     diagnostic port, not household config; it stays compile-time.
//
// Values are read ONCE, at boot, into this struct, and every use site reads the
// struct. Two reasons, both load-bearing: the WiFi re-association path runs
// from the loop and must not touch NVS, and PubSubClient::setServer KEEPS THE
// POINTER it is handed rather than copying the string -- so the broker hostname
// has to live somewhere with static lifetime. It lives here.
//
// Changing a value writes NVS; it takes effect on the next boot, because the
// radio, the broker and the BLE link are all configured during setup().

#include <Preferences.h>
#include "secrets.h"

// A secrets.h that omits an optional value still has to compile. Empty / zero
// is also the signal a first-boot setup flow will look for: no scale address
// means "ask the user to pick one", not "connect to the author's scale".
#ifndef SCALE_MAC
#define SCALE_MAC ""
#endif
#ifndef BABY_BIRTH_G
#define BABY_BIRTH_G 0
#endif
#ifndef BABY_BIRTH_Y
#define BABY_BIRTH_Y 1970
#endif
#ifndef BABY_BIRTH_MON
#define BABY_BIRTH_MON 1
#endif
#ifndef BABY_BIRTH_DAY
#define BABY_BIRTH_DAY 1
#endif
#ifndef HATCH_BABY_ID
#define HATCH_BABY_ID 0
#endif

// field name == NVS key. NVS keys are capped at 15 characters; every name below
// is checked against that by a static_assert at the bottom of this file, so a
// future addition cannot silently become a key that NVS refuses to store.
//      field         default          buffer
#define CFG_STRS(X)                             \
  X(wifiSsid,   WIFI_SSID,          33)         \
  X(wifiPass,   WIFI_PASS,          64)         \
  X(mqttHost,   MQTT_HOST,          64)         \
  X(mqttUser,   MQTT_USER,          33)         \
  X(mqttPass,   MQTT_PASS,          65)         \
  X(hatchEmail, HATCH_EMAIL,        64)         \
  X(hatchPass,  HATCH_PASS,         64)         \
  X(otaHost,    OTA_HOSTNAME,       32)         \
  X(otaPass,    OTA_PASSWORD,       32)         \
  X(scaleMac,   SCALE_MAC,          18)

//      field         default
#define CFG_INTS(X)                             \
  X(mqttPort,     MQTT_PORT)                    \
  X(hatchBabyId,  HATCH_BABY_ID)                \
  X(babyBirthG,   BABY_BIRTH_G)                 \
  X(babyBirthY,   BABY_BIRTH_Y)                 \
  X(babyBirthMon, BABY_BIRTH_MON)               \
  X(babyBirthDay, BABY_BIRTH_DAY)

struct Cfg {
#define X(f, d, n) char f[n];
  CFG_STRS(X)
#undef X
#define X(f, d) int32_t f;
  CFG_INTS(X)
#undef X
};

extern Cfg g_cfg;

// Call once, immediately after Preferences::begin(). Until it runs, g_cfg is
// all zeroes -- an empty SSID and a null broker -- so nothing may read it first.
inline void cfgLoad(Preferences &p) {
#define X(f, d, n) snprintf(g_cfg.f, n, "%s", p.getString(#f, d).c_str());
  CFG_STRS(X)
#undef X
#define X(f, d) g_cfg.f = (int32_t)p.getLong(#f, (int32_t)(d));
  CFG_INTS(X)
#undef X
}

// True when NVS actually carries an override, as opposed to the value having
// come from the built-in default. A setup screen needs this to tell "the owner
// chose this" from "this is whatever shipped".
inline bool cfgOverridden(Preferences &p, const char *key) { return p.isKey(key); }

// Writes take effect at the next boot (see the header comment).
inline bool cfgSetStr(Preferences &p, const char *key, const char *val) {
  return p.putString(key, val) > 0 || val[0] == '\0';
}
inline bool cfgSetInt(Preferences &p, const char *key, int32_t val) {
  return p.putLong(key, val) > 0;
}
inline void cfgClear(Preferences &p, const char *key) { p.remove(key); }

// NVS refuses a key longer than 15 characters, and it does so at RUNTIME, by
// silently storing nothing. Catch it at compile time instead.
#define X(f, d, n) static_assert(sizeof(#f) <= 16, "NVS key '" #f "' exceeds 15 characters");
CFG_STRS(X)
#undef X
#define X(f, d) static_assert(sizeof(#f) <= 16, "NVS key '" #f "' exceeds 15 characters");
CFG_INTS(X)
#undef X
