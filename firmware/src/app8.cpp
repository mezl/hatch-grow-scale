// ============================================================================
//  Hatch Grow — full app on Arduino 2.x: LVGL 8 UI + PROVEN NimBLE-1.x dual-role
//  relay (LCD + HA + phone Hatch app + cloud, all at once). Uses the relay's
//  NimBLE-1.x code that completes the tare handshake (the 2.x app could not).
//  Touch = raw I2C (axs_read). Build: pio run -e esp-appv8 -t upload
// ============================================================================
#include <Arduino.h>
#include <Wire.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>      // TLS to data.hatchbaby.com
#include <HTTPClient.h>            // Hatch cloud REST
#include <ArduinoOTA.h>
#include <ESPmDNS.h>            // browse _mqtt._tcp from the broker setup sheet
#include <NimBLEDevice.h>          // 1.4.x
#include <PubSubClient.h>          // MQTT -> Home Assistant
#include <ArduinoJson.h>           // Hatch cloud request/response JSON
#include <Arduino_GFX_Library.h>
#include <esp_sntp.h>
#include <esp_task_wdt.h>
#include <esp_system.h>
#include <esp_idf_version.h>
#include <lvgl.h>                  // 8.3.x
#include <time.h>                  // NTP timestamps for cloud records
#include <Preferences.h>           // NVS: persist LCD brightness across power cycles
#include "settings.h"              // the 17 per-household values: NVS first, #define as the default
#include "ui8.h"                   // declarations only; the scan code below needs UI8_SCAN_MAX
#include "ui8_i18n.h"
#include <nvs.h>                   // nvs_get_stats: the 20 KB partition is now shared three ways

Cfg g_cfg;                         // filled by cfgLoad() at the top of setup(); zeroes before that
#include "secrets.h"
#include "dynweigh.h"          // motion-tolerant weighing (a baby will not hold still)
#include "babyband.h"          // what this baby can plausibly weigh today

static volatile bool g_syncTestReq = false;   // set by the 'synctest' log command

// ---------- display (Canvas framebuffer, proven on Arduino 2.x) ----------
static Arduino_DataBus *bus   = new Arduino_ESP32QSPI(45, 47, 21, 48, 40, 39);
static Arduino_GFX     *panel = new Arduino_AXS15231B(bus, GFX_NOT_DEFINED, 0, false, 320, 480);
// The Canvas stays. Writing dirty rectangles straight to the panel is far
// cheaper — its flush() pushes all 307,200 bytes on every refresh — but it was
// TRIED on hardware and the display did not come up: this panel is driven
// through a QSPI bus where the Canvas's single full-frame write is evidently
// the access pattern it is happy with, and partial address windows via
// setRotation(1) + per-area draw16bitRGBBitmap are not. Do not remove it again
// without a device in front of you. The frame cost is paid down instead by not
// making LVGL invalidate the whole screen (see the fixed-width columns in
// build_scale) — which is where most of the stutter actually came from.
static Arduino_Canvas  *gfx   = new Arduino_Canvas(320, 480, panel, 0, 0, 0);
#define BL_PIN 1
static const int32_t SCR_W = 480, SCR_H = 320;

// ---------- touch (AXS15231B, I2C) ----------
#define TP_SDA 4
#define TP_SCL 8
#define TP_ADDR 0x3B
static bool axs_read(uint16_t &x, uint16_t &y) {
  static const uint8_t cmd[8] = {0xB5, 0xAB, 0xA5, 0x5A, 0x00, 0x00, 0x00, 0x08};
  Wire.beginTransmission(TP_ADDR); Wire.write(cmd, 8);
  if (Wire.endTransmission() != 0) return false;
  uint8_t d[8] = {0}; int n = Wire.requestFrom((int)TP_ADDR, 8);
  for (int i = 0; i < n && i < 8; i++) d[i] = Wire.read();
  if (d[1] == 0 || d[1] > 5) return false;
  x = ((uint16_t)(d[2] & 0x0F) << 8) | d[3];
  y = ((uint16_t)(d[4] & 0x0F) << 8) | d[5];
  return true;
}

#include "cloudq.h"            // CQRec + the pending-weigh-in queue: shared with the host test
// Weigh-ins waiting for the cloud, oldest first, mirrored into NVS on every
// change. Touched by the loop (a new record) and by cloudTask (a drain), hence
// the mutex -- an interleaved memmove here loses a weigh-in.
static CQRec g_cq[CQ_MAX];
static int   g_ncq = 0;
static SemaphoreHandle_t s_cqMux = nullptr;
static volatile bool     g_cqKick = false;   // retry now (a record arrived, or WiFi came back)
static uint32_t          g_cqNextMs = 0;     // backoff floor for the next drain attempt
// Only the attempt that follows a weigh-in raises a toast. Background retries
// must stay silent, or a long outage turns into a toast every fifteen seconds.
static volatile bool     g_cqToast = false;
// A dead link must not become a POST every 250 ms; a link that just came back
// must not wait five minutes. 15 s, doubling to a 5 min ceiling.
#define CQ_RETRY_MIN_MS  15000u
#define CQ_RETRY_MAX_MS 300000u

// ---------- WiFi log + OTA ----------
static WiFiServer logServer(LOG_PORT);
static WiFiClient logClient;
static WiFiServer httpServer(80);      // live weight over WiFi: phone opens http://<esp-ip>/
// Called from the loop, from bleTask and from cloudTask, so it needs a lock:
// two tasks interleaving writes into one WiFiClient lose and corrupt lines. That
// is not cosmetic — cloudsync_test.sh reads this log to decide whether a sync
// worked, and it reported failures for syncs that had in fact succeeded.
// Mutex rather than a critical section: logClient.print() can block on the
// socket, and that must not be done with interrupts disabled.
static SemaphoreHandle_t s_logMux = nullptr;
static void L(const char *fmt, ...) {
  char b[160]; va_list a; va_start(a, fmt); vsnprintf(b, sizeof(b), fmt, a); va_end(a);
  // Before setup() creates it, only the loop is running, so there is nothing to
  // serialise against; take it when it exists and never block forever on it.
  const bool held = s_logMux && xSemaphoreTake(s_logMux, pdMS_TO_TICKS(50)) == pdTRUE;
  Serial.print(b);
  if (logClient && logClient.connected()) logClient.print(b);
  if (held) xSemaphoreGive(s_logMux);
}
static void crashShow();   // defined with the rest of the forensics, below g_prefs
static void crashClear();
// Calibration handlers; defined further down, next to the ADC they sample.
static void calShow();
static void calStart();
static void calSet(String arg);
static void calClear();

static void cqShow();                   // the pending-cloud queue, defined with it below
static void cqClear();
static void wlogShow();                 // log-port commands, defined with the log below
static void wlogDel(const String &arg);
static void wlogCompact_cmd();
static void dhShow();                   // ...and the growth record behind it
static void dhPut_cmd(const String &arg);
static void dhDel_cmd(const String &arg);
static void serviceLog() {
  if (logServer.hasClient()) {
    if (logClient && logClient.connected()) logClient.stop();
    logClient = logServer.available();
    logClient.printf("[appv8 %s] connected. cmd: 'reboot'\n", g_cfg.otaHost);
  }
  if (logClient && logClient.connected() && logClient.available()) {
    String c = logClient.readStringUntil('\n'); c.trim();
    if (c == "reboot") { logClient.println("reboot"); delay(80); ESP.restart(); }
    else if (c == "synctest") { g_syncTestReq = true; logClient.println("cloud synctest queued (create+delete)"); }
    else if (c == "wifikill") {
      // Reproduce the real failure instead of waiting for it: drop the
      // association AND switch off the core's auto-reconnect, so only the link
      // watchdog can bring it back. onWifiConnected() turns auto-reconnect on
      // again when it succeeds. This is how the reconnect path gets tested.
      // Radio OFF, not just disassociated. A plain disconnect is recovered by
      // the core's own auto-reconnect within seconds, which is the easy case and
      // was never the bug. The bug is a stack that will not come back by itself;
      // powering the radio down reproduces that, and from there ONLY the link
      // watchdog can restore it.
      logClient.println("[wifi] radio OFF - only the link watchdog can recover this");
      WiFi.setAutoReconnect(false);
      WiFi.disconnect(true);
      WiFi.mode(WIFI_OFF);
    }
    else if (c == "hang") {
      // Deliberately wedge the loop, to prove the watchdog catches it. This is
      // the failure that used to need someone to walk over and unplug the scale,
      // so it is worth being able to reproduce on demand.
      logClient.println("[test] wedging the loop - the watchdog should reboot us");
      logClient.flush();
      for (;;) { }                 // no yield, no esp_task_wdt_reset()
    }
    else if (c == "crash")    { crashShow(); }
    else if (c == "crashclear") { crashClear(); }
    else if (c == "cal")      { calStart(); }
    else if (c == "calshow")  { calShow(); }
    else if (c.startsWith("calset "))  { calSet(c.substring(7)); }
    else if (c == "calclear") { calClear(); }
    else if (c == "wlogshow") { wlogShow(); }
    else if (c == "wlogcompact") { wlogCompact_cmd(); }
    else if (c == "cqshow")   { cqShow(); }
    else if (c == "cqsync")   { g_cqKick = true; logClient.println("cloud queue: drain requested"); }
    else if (c == "cqclear")  { cqClear(); }
    else if (c.startsWith("wlogdel ")) { wlogDel(c.substring(8)); }
    else if (c == "dhshow")   { dhShow(); }
    else if (c.startsWith("dhput "))   { dhPut_cmd(c.substring(6)); }
    else if (c.startsWith("dhdel "))   { dhDel_cmd(c.substring(6)); }
    else if (c.length())      { logClient.println("cmds: reboot synctest crash crashclear hang wifikill cal calshow calset calclear wlogshow wlogdel cqshow cqsync cqclear dhshow dhput dhdel"); }
  }
}
// ================= crash forensics + auto recovery ==========================
// A panic already reboots on its own (CONFIG_ESP_SYSTEM_PANIC_PRINT_REBOOT), so
// anything that needed a POWER CYCLE was a hang, not a crash — and nothing was
// watching for one. The task watchdog is enabled but only subscribes CPU0's idle
// task, while the Arduino loop runs on CPU1, so a wedged UI thread was invisible
// to it. loopWdtArm() subscribes the loop; loop() feeds it.
//
// RTC_NOINIT survives a panic reboot and a software restart but NOT a power
// cycle, which is exactly the lifetime wanted: it tells the next boot what the
// last run was doing when it died, and costs no flash wear.
#define CRASH_MAGIC 0xC0FFEE43u
RTC_NOINIT_ATTR static uint32_t rtcMagic, rtcUpSec, rtcHeap, rtcFlags, rtcBoots;
enum { CF_WIFI = 1 << 0, CF_SCALE = 1 << 1, CF_OTA = 1 << 2, CF_CLOUD = 1 << 3, CF_LCD = 1 << 4 };
static char     g_resetWhy[40] = "?";
static uint32_t g_prevUp = 0;              // seconds the previous run lasted, 0 = unknown
static uint32_t g_crashN = 0;              // abnormal resets ever, cached from NVS at boot
// 60 s, not 20. 20 s was tried on hardware and the watchdog fired ~34 s into
// the first run after every OTA — the loop genuinely blocks that long sometimes
// (the first MQTT connect republishes the whole 40-record weigh-in log over a
// link with 200-1300 ms RTT, synchronously). A watchdog that reboot-loops after
// every flash is far worse than the hang it is meant to catch. The hang this
// exists for is permanent, so 60 s costs nothing against it.
static const uint32_t LOOP_WDT_MS = 60000;
static const uint32_t SLOW_LOOP_MS = 3000;  // log anything blocking longer than this
// Arm only after the device has settled. The long blocks all happen in the
// post-boot burst — first MQTT connect, then republishing the whole 40-record
// weigh-in log synchronously over a 200-1300 ms RTT link. Arming in setup() and
// hitting that is how a watchdog turns into a reboot loop, which is strictly
// worse than the hang it exists to catch.
static const uint32_t WDT_ARM_AFTER_MS = 90000;

static const char *resetName(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_POWERON:  return "power-on";
    case ESP_RST_SW:       return "software restart";
    case ESP_RST_PANIC:    return "PANIC (crash)";
    case ESP_RST_INT_WDT:  return "interrupt watchdog";
    case ESP_RST_TASK_WDT: return "TASK WATCHDOG (hang)";
    case ESP_RST_WDT:      return "other watchdog";
    case ESP_RST_BROWNOUT: return "BROWNOUT (power dip)";
    case ESP_RST_DEEPSLEEP:return "deep sleep wake";
    case ESP_RST_EXT:      return "external reset";
    default:               return "unknown";
  }
}
static WiFiClient mqttNet;                    // the MQTT socket, declared up here with the rest of the net state
static PubSubClient mqtt(mqttNet);
// ---- WiFi and the screen ----
// THE RADIO DOES NOT FOLLOW THE SCREEN. It used to -- off whenever the backlight
// went out -- which saved ~2/3 of average power. That trade only makes sense on a
// battery, and this board is permanently USB powered, so what it actually bought
// was a device that vanished from the network minutes after anyone stopped
// touching it, taking OTA, the log port and HA with it. (It cost a real recovery:
// with the UI wedged, the screen never woke, so WiFi never came back and the fix
// could not be pushed.) The default was flipped first and the behaviour kept
// behind a "Keep WiFi on when screen off" checkbox on More -- but a checkbox that
// can make the scale unreachable is not a setting anyone wants to find ticked
// wrong at the moment they need the device, so the checkbox and the shutdown path
// are both gone. The radio is up from boot to reboot; the screen still sleeps
// normally, and power stays low through WiFi modem sleep, which BLE coexistence
// forces on anyway. Only the `wifikill` test command takes the radio down, and
// only the link watchdog below brings it back -- which is the point of it.
// See onWifiConnected and the link watchdog. ----
static uint32_t g_wifiUpMs = 0;
static volatile bool g_otaActive = false;    // true during an OTA flash: BLE quiet + screen/WiFi pinned up
// Weight-log reconcile with HA: the full log lives in a retained MQTT topic on HA's
// broker; on (re)connect the ESP reads it back and adopts it if it's more complete
// than local NVS. g_wlogSubMs starts a grace window; we don't republish (which would
// overwrite the retained copy) until we've had a chance to read it first.
static bool g_wlogSynced = false, g_wlogPubDone = false;
static uint32_t g_wlogSubMs = 0;
static uint8_t  g_bssid[6]; static int32_t g_chan = 0; static bool g_netCached = false;
// ---- link watchdog ----
// The radio being powered was never the thing to watch. What actually happens is
// the ASSOCIATION going away underneath it — AP reboot, AP channel change, or
// beacon loss under BLE coexistence — with the driver still reporting a station
// that is up. Nothing called WiFi.begin() again in that state, so the scale sat
// off the network until someone power-cycled it. This is what re-associates.
static uint32_t g_wifiLostAt = 0;        // millis() we first saw the link down, 0 = up
static uint8_t  g_wifiTries  = 0;
static const uint32_t WIFI_GRACE_LOST_MS = 15000;   // give the core's own retry a chance first
static const uint32_t WIFI_RETRY_MS      = 20000;   // then our own, every 20 s
static const uint32_t WIFI_DEAD_MS       = 600000;  // 10 min with no link -> reboot (screen off only)
// Fires whenever SNTP actually corrects the clock. The clock is only ever
// corrected while the link is up, so a link that never came back left it
// free-running — that is why the time drifted off after a WiFi drop.
static void onNtpSync(struct timeval *tv) {
  (void)tv;
  struct tm tmv; time_t t = time(nullptr); localtime_r(&t, &tmv);
  char b[32]; strftime(b, sizeof(b), "%Y-%m-%d %H:%M:%S", &tmv);
  L("[ntp] clock synced -> %s\n", b);
}
static void onWifiConnected() {              // (re)arm everything that needs the link — each connect
  memcpy(g_bssid, WiFi.BSSID(), 6); g_chan = WiFi.channel(); g_netCached = true;   // cache AP for fast reconnect
  // Local TZ (Pacific) for on-screen timestamps; cloud/HA writes use gmtime_r explicitly, so they stay UTC.
  sntp_set_time_sync_notification_cb(onNtpSync);
  configTzTime("PST8PDT,M3.2.0,M11.1.0", "pool.ntp.org", "time.nist.gov");   // time persists across WiFi-off; resync corrects drift
  // Stay reachable, but idle cheaply: modem sleep keeps the association while the
  // radio naps between beacons. Only ever enable it — turning modem sleep OFF while
  // BLE is up aborts coexistence init (see docs/POWER_AND_STABILITY.md).
  WiFi.setSleep(true);
  WiFi.setAutoReconnect(true);     // never relied on before; it is the first line of defence
  g_wifiLostAt = 0; g_wifiTries = 0;
  g_cqKick = true;                 // the radio is back: send whatever the cloud is still owed
  ArduinoOTA.begin();
  logServer.begin(); httpServer.begin();
  L("[wifi] connected ip=%s ch=%d up=%lums\n", WiFi.localIP().toString().c_str(), (int)WiFi.channel(),
    (unsigned long)(g_wifiUpMs ? millis() - g_wifiUpMs : 0));
}
// Escalating re-association. Each step is more disruptive than the last, so a
// link that comes back on its own never pays for the heavy ones.
static void wifiReconnect() {
  g_wifiTries++;
  // From the third try, stop targeting the cached BSSID/channel. If the AP moved
  // channel or is gone, WiFi.begin(ssid,pass,chan,bssid) can NEVER succeed, and
  // without this it would retry against an AP that is not there, forever.
  if (g_wifiTries >= 3) g_netCached = false;
  L("[wifi] link down %lus, reconnect try %u (fast=%d)\n",
    (unsigned long)((millis() - g_wifiLostAt) / 1000), (unsigned)g_wifiTries, (int)g_netCached);
  if (g_wifiTries == 1) {
    WiFi.reconnect();                       // cheapest: ask the driver to retry
    return;
  }
  WiFi.disconnect(true);
  if (g_wifiTries >= 3) {                   // full driver teardown for a wedged stack
    WiFi.mode(WIFI_OFF);
    delay(50);                              // once per 20 s at most; the UI can afford it
    WiFi.mode(WIFI_STA);
  }
  WiFi.setAutoReconnect(true);
  if (g_netCached) WiFi.begin(g_cfg.wifiSsid, g_cfg.wifiPass, g_chan, g_bssid);
  else             WiFi.begin(g_cfg.wifiSsid, g_cfg.wifiPass);
}
static void wifiOtaSetup() {                  // boot: identity + kick the first (DHCP) connect
  ArduinoOTA.setHostname(g_cfg.otaHost); ArduinoOTA.setPassword(g_cfg.otaPass);
  // ArduinoOTA defaults to giving up if the next chunk is more than ONE SECOND
  // late (_ota_timeout(1000) -> OTA_RECEIVE_ERROR -> the [ota] error 3 restart
  // in the log). On this panel's link, round trips spike past a second often
  // enough that a 2.7 MB image never finished: 22 honest attempts died between
  // 0% and 34%, every one of them with error 3. The device was not out of reach,
  // it was impatient. 20 s instead, which costs nothing when the link is healthy
  // -- a genuinely dead transfer still ends, just 20 s later instead of 1 s.
  ArduinoOTA.setTimeout(20000);
  g_wifiUpMs = millis();
  WiFi.mode(WIFI_STA); WiFi.begin(g_cfg.wifiSsid, g_cfg.wifiPass);
  // Kick it and walk away. This used to spin `for (40) delay(250)` -- up to TEN
  // SECONDS of boot with LVGL frozen -- waiting for an association that nothing
  // on this path needs. ArduinoOTA.begin(), the log and HTTP servers, NTP and
  // the BSSID cache are all armed by onWifiConnected(), which the loop fires on
  // the connect EDGE whenever it arrives, however late. So the wait bought
  // nothing and cost the one thing that matters: the scale is usable on the BLE
  // link alone, and WiFi has no business standing between power-on and a weight
  // on the glass. On a cold boot the radio now associates while the UI is
  // already live, and the top bar's WiFi icon is what says when it did.
  L("[wifi] connect started (non-blocking)\n");
}

// ---------- MQTT -> Home Assistant (HA = backend DB + dashboard) ----------
// (mqttNet + mqtt objects are declared up in the WiFi section, with the net state)
#define HB "hatch_grow"
static void pubDisc() {
  char buf[520];
  const char *dev = "\"dev\":{\"ids\":[\"" HB "\"],\"name\":\"Hatch Grow Scale\",\"mf\":\"Hatch via ESP32\",\"mdl\":\"JC3248W535\"}";
  snprintf(buf, sizeof(buf), "{\"name\":\"Weight\",\"uniq_id\":\"" HB "_w\",\"stat_t\":\"" HB "/weight\",\"unit_of_meas\":\"g\",\"dev_cla\":\"weight\",\"stat_cla\":\"measurement\",\"avty_t\":\"" HB "/status\",%s}", dev);
  mqtt.publish("homeassistant/sensor/" HB "/w/config", buf, true);
  snprintf(buf, sizeof(buf), "{\"name\":\"Phone connected\",\"uniq_id\":\"" HB "_ph\",\"stat_t\":\"" HB "/phone\",\"pl_on\":\"ON\",\"pl_off\":\"OFF\",\"dev_cla\":\"connectivity\",\"avty_t\":\"" HB "/status\",%s}", dev);
  mqtt.publish("homeassistant/binary_sensor/" HB "/ph/config", buf, true);
  snprintf(buf, sizeof(buf), "{\"name\":\"Recorded weight\",\"uniq_id\":\"" HB "_rec\",\"stat_t\":\"" HB "/recorded\",\"unit_of_meas\":\"g\",\"dev_cla\":\"weight\",\"avty_t\":\"" HB "/status\",%s}", dev);
  mqtt.publish("homeassistant/sensor/" HB "/rec/config", buf, true);
  // Full recorded-weight log: retained JSON {"n":N,"entries":[{g,d,t},..]} — HA keeps the
  // whole history (state=count, attribute "entries"=list) and the ESP reconciles from it.
  snprintf(buf, sizeof(buf), "{\"name\":\"Weight log\",\"uniq_id\":\"" HB "_wlog\",\"stat_t\":\"" HB "/weightlog\",\"val_tpl\":\"{{ value_json.n }}\",\"json_attr_t\":\"" HB "/weightlog\",\"unit_of_meas\":\"records\",\"icon\":\"mdi:scale-bathroom\",\"avty_t\":\"" HB "/status\",%s}", dev);
  mqtt.publish("homeassistant/sensor/" HB "/wlog/config", buf, true);
  // Settled weight: the motion-tolerant estimate, with its own quality attributes
  // (conf_g / motion / window_s). This is the number worth trending — hatch_grow/weight
  // is the raw live reading and is pure noise while the baby moves.
  snprintf(buf, sizeof(buf), "{\"name\":\"Settled weight\",\"uniq_id\":\"" HB "_set\",\"stat_t\":\"" HB "/weight_settled\",\"json_attr_t\":\"" HB "/weight_settled/attr\",\"unit_of_meas\":\"g\",\"dev_cla\":\"weight\",\"stat_cla\":\"measurement\",\"icon\":\"mdi:scale\",\"avty_t\":\"" HB "/status\",%s}", dev);
  mqtt.publish("homeassistant/sensor/" HB "/set/config", buf, true);
  snprintf(buf, sizeof(buf), "{\"name\":\"Scale battery\",\"uniq_id\":\"" HB "_bat\",\"stat_t\":\"" HB "/battery\",\"unit_of_meas\":\"%%\",\"dev_cla\":\"battery\",\"stat_cla\":\"measurement\",\"avty_t\":\"" HB "/status\",%s}", dev);
  mqtt.publish("homeassistant/sensor/" HB "/bat/config", buf, true);
  snprintf(buf, sizeof(buf), "{\"name\":\"Last activity\",\"uniq_id\":\"" HB "_log\",\"stat_t\":\"" HB "/log\",\"json_attr_t\":\"" HB "/log/attr\",\"icon\":\"mdi:baby\",\"avty_t\":\"" HB "/status\",%s}", dev);
  mqtt.publish("homeassistant/sensor/" HB "/log/config", buf, true);
  snprintf(buf, sizeof(buf), "{\"name\":\"Feed intake\",\"uniq_id\":\"" HB "_intk\",\"stat_t\":\"" HB "/intake\",\"json_attr_t\":\"" HB "/intake/attr\",\"unit_of_meas\":\"g\",\"icon\":\"mdi:baby-bottle-outline\",\"avty_t\":\"" HB "/status\",%s}", dev);
  mqtt.publish("homeassistant/sensor/" HB "/intake/config", buf, true);
  const char *ck[3] = {"feed", "diaper", "sleep"};
  const char *cn[3] = {"Feeds today", "Diapers today", "Sleeps today"};
  const char *ci[3] = {"mdi:baby-bottle", "mdi:human-baby-changing-table", "mdi:sleep"};
  for (int i = 0; i < 3; i++) {
    snprintf(buf, sizeof(buf), "{\"name\":\"%s\",\"uniq_id\":\"" HB "_c%s\",\"stat_t\":\"" HB "/count/%s\",\"stat_cla\":\"measurement\",\"icon\":\"%s\",\"avty_t\":\"" HB "/status\",%s}", cn[i], ck[i], ck[i], ci[i], dev);
    char tp[64]; snprintf(tp, sizeof(tp), "homeassistant/sensor/" HB "/c%s/config", ck[i]);
    mqtt.publish(tp, buf, true);
  }
  // per-activity timestamped log sensors (HA = local hatch-like backend; state = event time)
  const char *ak[5] = {"feed", "diaper", "sleep", "pump", "note"};
  const char *an[5] = {"Last feed", "Last diaper", "Last sleep", "Last pump", "Last note"};
  const char *ai[5] = {"mdi:baby-bottle", "mdi:human-baby-changing-table", "mdi:sleep", "mdi:mother-nurse", "mdi:note-text"};
  for (int i = 0; i < 5; i++) {
    snprintf(buf, sizeof(buf), "{\"name\":\"%s\",\"uniq_id\":\"" HB "_a%s\",\"stat_t\":\"" HB "/activity/%s\",\"json_attr_t\":\"" HB "/activity/%s/attr\",\"dev_cla\":\"timestamp\",\"icon\":\"%s\",\"avty_t\":\"" HB "/status\",%s}", an[i], ak[i], ak[i], ak[i], ai[i], dev);
    char tp[64]; snprintf(tp, sizeof(tp), "homeassistant/sensor/" HB "/a%s/config", ak[i]);
    mqtt.publish(tp, buf, true);
  }
}
// mqtt.connect() is BLOCKING, and it runs on the UI loop. PubSubClient's default
// socket timeout is 15 s, so with the broker unreachable the screen froze for up
// to 15 s out of every 3 — which is what "the scale is laggy" actually was. Two
// guards: a short socket timeout, and a backoff so a broker that is properly
// down is retried every 30 s instead of constantly.
static void mqttEnsure() {
  if (mqtt.connected() || WiFi.status() != WL_CONNECTED) return;
  static uint32_t last = 0, wait = 3000;
  if (millis() - last < wait) return;
  last = millis();
  if (mqtt.connect(HB "_esp", g_cfg.mqttUser, g_cfg.mqttPass, HB "/status", 0, true, "offline")) {
    wait = 3000;
    mqtt.publish(HB "/status", "online", true); pubDisc();
    // Retained, so a crash is visible in HA instead of being discovered by
    // noticing the scale is dead. Published on every connect because these only
    // change at boot.
    { char b[48];
      mqtt.publish(HB "/last_reset", g_resetWhy, true);
      snprintf(b, sizeof(b), "%lu", (unsigned long)g_crashN);
      mqtt.publish(HB "/crash_count", b, true);
      snprintf(b, sizeof(b), "%lu", (unsigned long)g_prevUp);
      mqtt.publish(HB "/prev_uptime_s", b, true); }
    mqtt.subscribe(HB "/weightlog");                 // read back the retained full log to reconcile
    g_wlogSynced = false; g_wlogPubDone = false; g_wlogSubMs = millis();
    L("[MQTT] connected + discovery\n");
  } else {
    if (wait < 30000) wait *= 2;                     // 3 -> 6 -> 12 -> 24 -> 30 s
    L("[MQTT] connect failed rc=%d, next try in %us\n", mqtt.state(), (unsigned)(wait / 1000));
  }
}

// ================= Hatch cloud sync (write weigh-ins to data.hatchbaby.com) =======
// The DEVICE authenticates with the creds in secrets.h and POSTs weight records the
// same way the official app does (gson-serialized Weight entity; date fmt
// "yyyy-MM-dd HH:mm:ss"; all writes are HTTP POST incl. delete). See docs/API.md.
#define HATCH_HOST "https://data.hatchbaby.com"
static String g_hToken; static long g_memberId = 0;
static volatile bool g_cloudPending = false, g_cloudTestDel = false;
// Result of the last queued sync, handed back to the loop (which owns LVGL).
// CLOUD_QUEUED is not a failure: the weigh-in is on flash and will be replayed.
// Saying "cloud sync failed" for it is what made a safe outage look like a lost
// measurement.
enum { CLOUD_IDLE = 0, CLOUD_OK = 1, CLOUD_OK_TEST = 2, CLOUD_QUEUED = 3, CLOUD_FAIL = -1 };
static volatile int8_t g_cloudResult = CLOUD_IDLE;
static volatile int  g_cloudGrams = 0;
static char g_cloudLast[32] = "idle";   // written by the cloud task only
#define CLOUD_STAT(s) snprintf(g_cloudLast, sizeof(g_cloudLast), "%s", (s))


// Timestamp for the Hatch API: "yyyy-MM-dd HH:mm:ss" in LOCAL time, no offset.
//
// The field carries no timezone and the API has no timezone field, so the only
// reading that works is the member's local wall clock — and the server confirms
// it: we send measurementTime == createDate, and the server overwrites
// createDate with its own clock in Pacific time. Sending UTC here put every
// weigh-in 7 hours into the future in the app (an 11:06 AM weigh-in read back
// as 6:06 PM); 101 records were written that way before this was caught.
//
// localtime_r follows the TZ set by configTzTime() in onWifiConnected(), so DST
// is handled. Like the official app, this assumes the device and the Hatch
// account are in the same timezone.
static void tsStrLocal(time_t t, char *out, size_t n) {
  struct tm tmv; localtime_r(&t, &tmv);
  strftime(out, n, "%Y-%m-%d %H:%M:%S", &tmv);
}
static bool nowStrLocal(char *out, size_t n) {
  time_t t = time(nullptr);
  if (t < 1700000000) return false;                 // NTP not synced yet
  tsStrLocal(t, out, n);
  return true;
}
// ISO-8601 UTC for HA timestamp sensors, e.g. 2026-07-09T20:15:03+00:00
static bool nowISO(char *out, size_t n) {
  time_t t = time(nullptr);
  if (t < 1700000000) return false;
  struct tm tmv; gmtime_r(&t, &tmv);
  strftime(out, n, "%Y-%m-%dT%H:%M:%S+00:00", &tmv);
  return true;
}
// Local date key for the on-screen weight log, e.g. "Fri, Jul 10 26". Stored with
// each record so date grouping survives a reboot; the UI shows "Today" for the key
// that matches ui8_set_today().
static void localDayStr(char *day, size_t nd) {
  time_t t = time(nullptr);
  if (t < 1700000000) { snprintf(day, nd, "Today"); return; }
  struct tm tmv; localtime_r(&t, &tmv);
  strftime(day, nd, "%a, %b %d %y", &tmv);
}
// 12-hour local time, e.g. "7:09 AM". False until NTP has set the clock, so
// callers can choose between a placeholder and showing nothing at all.
static bool localTimeStr(char *tm, size_t nt) {
  time_t t = time(nullptr);
  if (t < 1700000000) { if (nt) tm[0] = 0; return false; }
  struct tm tmv; localtime_r(&t, &tmv);
  strftime(tm, nt, "%I:%M %p", &tmv);          // e.g. "07:09 AM"
  if (tm[0] == '0') memmove(tm, tm + 1, strlen(tm));   // strip leading zero -> "7:09 AM"
  return true;
}
// Local wall-clock for the on-screen recorded-weight log: date key + 12h time.
static void nowLocalDayTime(char *day, size_t nd, char *tm, size_t nt) {
  localDayStr(day, nd);
  if (!localTimeStr(tm, nt)) snprintf(tm, nt, "just now");
}
static int hatchReq(bool post, const char *path, const String &body, String &resp) {
  // A TLS handshake wants tens of KB in one go, so it is the first thing to fail
  // when internal RAM gets tight — and it fails as a bare connect error (-1),
  // which looks nothing like "out of memory". Log the heap alongside it.
  L("[cloud] req %s  heap free=%u largest=%u\n", path,
    (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
  WiFiClientSecure tls; tls.setInsecure();          // known host; skip cert pinning
  HTTPClient http; http.setTimeout(6000); http.setConnectTimeout(6000);
  if (!http.begin(tls, String(HATCH_HOST) + path)) return -1;
  http.addHeader("Content-Type", "application/json");
  http.addHeader("User-Agent", "ha-hatch-grow/esp");
  if (g_hToken.length()) http.addHeader("X-HatchBaby-Auth", g_hToken);
  int code = post ? http.POST(body) : http.GET();
  resp = code > 0 ? http.getString() : String();
  http.end();
  return code;
}
static bool hatchLogin() {
  g_hToken = "";
  String body = String("{\"email\":\"") + g_cfg.hatchEmail + "\",\"password\":\"" + g_cfg.hatchPass + "\"}";
  String resp; int code = hatchReq(true, "/public/v1/login", body, resp);
  if (code != 200) { L("[cloud] login http %d\n", code); return false; }
  JsonDocument doc;
  if (deserializeJson(doc, resp)) { L("[cloud] login parse err\n"); return false; }
  const char *tok = doc["token"] | doc["payload"]["token"] | "";
  if (!tok[0]) { L("[cloud] login: no token (%s)\n", (const char *)(doc["status"] | "?")); return false; }
  g_hToken = tok;
  long mid = doc["payload"]["member"]["id"] | (long)0;   // sometimes present in login payload
  if (mid) g_memberId = mid;
  L("[cloud] login ok, member=%ld\n", g_memberId);
  return true;
}
static bool hatchFetchMember() {
  String resp; int code = hatchReq(false, "/service/app/refresh/v1/extendedMemberData", "", resp);
  if (code != 200) { L("[cloud] member http %d\n", code); return false; }
  JsonDocument doc; if (deserializeJson(doc, resp)) return false;
  long mid = doc["payload"]["member"]["id"] | doc["member"]["id"] | (long)0;
  if (mid) { g_memberId = mid; L("[cloud] member=%ld\n", mid); return true; }
  return false;
}
static bool hatchEnsureAuth() {
  if (g_hToken.length() == 0 && !hatchLogin()) return false;
  if (g_memberId == 0) hatchFetchMember();
  return g_hToken.length() > 0;
}
// Create a weigh-in; returns the server record id (for delete) or 0 on failure.
static long hatchWeightCreate(int grams, uint32_t when) {
  if (WiFi.status() != WL_CONNECTED) { CLOUD_STAT("no wifi"); return 0; }
  // The MEASUREMENT's time, not the replay's. A record that sat in the queue
  // through an outage has to land in the chart where the baby was actually
  // weighed, which is the whole point of keeping the timestamp with it. A
  // record taken before NTP (when == 0) has no such time and falls back to now;
  // the only alternative is to never send it, which loses it for good.
  uint32_t eff = when;
  if (!eff) {
    const time_t t = time(nullptr);
    if (t < 1700000000) { CLOUD_STAT("no time"); L("[cloud] no NTP time yet\n"); return 0; }
    eff = (uint32_t)t;
  }
  char ts[24]; tsStrLocal((time_t)eff, ts, sizeof(ts));
  if (!hatchEnsureAuth()) { CLOUD_STAT("auth failed"); return 0; }
  // Derived from the record, not esp_random(): a retry of a POST that actually
  // landed must carry the SAME key, or the baby gets weighed twice. See cq_key().
  char uk[24]; cq_key(eff, (int32_t)grams, uk, sizeof(uk));
  JsonDocument doc;
  doc["weight"] = (double)grams; doc["rawWeight"] = (double)grams;   // grams
  doc["measurementTime"] = ts; doc["createDate"] = ts; doc["updateDate"] = ts;
  doc["category"] = "Grow"; doc["manualEntry"] = false; doc["deleted"] = false;
  doc["uniqueKey"] = uk; doc["babyId"] = (long)g_cfg.hatchBabyId;
  if (g_memberId) doc["memberId"] = g_memberId;
  String body; serializeJson(doc, body);
  String resp; int code = hatchReq(true, "/service/app/weight/v2/create", body, resp);
  if ((code == 401 || code == 403) && hatchLogin()) code = hatchReq(true, "/service/app/weight/v2/create", body, resp);
  if (code != 200) { L("[cloud] weight create http %d %s\n", code, resp.substring(0, 100).c_str()); snprintf(g_cloudLast, sizeof(g_cloudLast), "http %d", code); return 0; }
  JsonDocument rd; deserializeJson(rd, resp);
  long id = rd["payload"]["rhbId"] | rd["payload"]["id"] | (long)0;
  if (!id) {            // HTTP 200 with no id = the server declined it. Not created.
    L("[cloud] weight %d g REJECTED (200, no id): %s\n", grams, resp.substring(0, 120).c_str());
    CLOUD_STAT("rejected"); return 0;
  }
  L("[cloud] weight %d g created id=%ld\n", grams, id);
  snprintf(g_cloudLast, sizeof(g_cloudLast), "synced %d g", grams);
  return id;
}
static bool hatchWeightDelete(long id) {
  char path[64]; snprintf(path, sizeof(path), "/service/app/weight/v2/delete/%ld", id);
  String resp; int code = hatchReq(true, path, "", resp);
  L("[cloud] weight delete id=%ld http %d\n", id, code);
  return code == 200;
}

// ================= BLE dual-role (NimBLE 1.x) — verbatim from the proven relay ==============
static NimBLEUUID SVC ("02230000-5efd-47eb-9c1a-de53f7a2b232");
static NimBLEUUID U_ADC("02230001-5efd-47eb-9c1a-de53f7a2b232");
static NimBLEUUID U_CAL("02230002-5efd-47eb-9c1a-de53f7a2b232");
static NimBLEUUID U_003("02230003-5efd-47eb-9c1a-de53f7a2b232");
static NimBLEUUID U_004("02230004-5efd-47eb-9c1a-de53f7a2b232");
static NimBLEUUID U_RX ("02230005-5efd-47eb-9c1a-de53f7a2b232");
static NimBLEUUID U_006("02230006-5efd-47eb-9c1a-de53f7a2b232");
static NimBLEUUID U_007("02230007-5efd-47eb-9c1a-de53f7a2b232");
static NimBLEUUID DFU_SVC ("00001530-1212-efde-1523-785feabcd123");
static NimBLEUUID DFU_1531("00001531-1212-efde-1523-785feabcd123");
static NimBLEUUID DFU_1532("00001532-1212-efde-1523-785feabcd123");
// Counts -> grams. SLOPE_DEFAULT is the value this firmware always shipped with
// and has no provenance: nobody ever checked it against a known mass. It is now
// only the FALLBACK. The live value comes from NVS, written by
// tools/calibrate_scale.py, so the scale can be calibrated without a reflash.
//
// Why this matters more than the motion algorithm: DynWeigh gets the dynamic
// error down to ~3 g, but a 1% error in the slope is 39 g at 3900 g — an order
// of magnitude worse. Span accuracy was the real limit, not motion.
//
// grams = d*slope + d*d*quad,  where d = adc - tare.
// quad is 0 unless a calibration run finds real curvature, so an uncalibrated
// device behaves EXACTLY as before.
static const double SLOPE_DEFAULT = 0.009481;
static double g_calSlope = SLOPE_DEFAULT;
static double g_calQuad  = 0.0;
static bool   g_calFromNvs = false;

static NimBLEClient *cli = nullptr;
static NimBLERemoteCharacteristic *rc_adc, *rc_rx, *rc_006, *rc_007, *rc_003, *rc_004, *rc_dfu1;
static std::string cal_val, adv_val, model_v, serial_v, fw_v, hw_v, manu_v, batt_v;
static NimBLEServer *srv = nullptr;
static NimBLECharacteristic *pc_adc, *pc_rx, *pc_006, *pc_007, *pc_cal, *pc_batt, *pc_dfu1;
static NimBLECharacteristic *pc_model, *pc_serial, *pc_fw, *pc_hw, *pc_manu;
static volatile bool phoneConn = false, scaleConn = false, g_advertising = false;
static volatile int g_phoneCount = 0;
static volatile uint32_t s_adc = 0, s_lastMs = 0; static volatile bool s_new = false;
static uint32_t g_tare = 0; static bool g_tared = false;

// 'cal' on the log port: average RAW, UNTARED counts for a few seconds so the
// host tool can pair them with a known mass. Raw and untared on purpose — tare
// and the Kalman filter are display conveniences, and calibrating through
// either would fold their behaviour into the slope.
static volatile bool g_calRun = false;
static uint32_t g_calEnd = 0, g_calN = 0, g_calMin = 0, g_calMax = 0;
static double   g_calSum = 0, g_calSumSq = 0;
static const uint32_t CAL_MS = 6000;      // long enough to average out the ~10 g noise floor

// ---------- weight smoothing: 1-D Kalman filter on the raw ADC ----------
// The load-cell reading was jumpy/drifty. A constant-value Kalman filter smooths
// jitter, while an adaptive gain still lets a real load change (baby on/off) snap
// through quickly. Filter in ADC units (before tare/slope) so tare stays exact.
static volatile uint32_t s_adc_f = 0;        // Kalman-filtered ADC (what curGrams() uses)
static double  kf_x = 0, kf_P = 0; static bool kf_init = false;
static const double KF_Q    = 6.0;           // process noise: higher = tracks faster, less smooth
static const double KF_R    = 4000.0;        // measurement noise: higher = smoother, more lag
static const double KF_JUMP = 3200.0;        // ADC innovation (~30 g) = a real load change, snap to it
static uint32_t kalmanAdc(uint32_t raw) {
  double z = (double)raw;
  if (!kf_init) { kf_x = z; kf_P = KF_R; kf_init = true; return raw; }
  double innov = z - kf_x;
  if (fabs(innov) > KF_JUMP) kf_P += fabs(innov) * 4.0;   // inflate covariance -> snap to the new load
  kf_P += KF_Q;                                           // predict
  double K = kf_P / (kf_P + KF_R);                        // Kalman gain
  kf_x += K * innov;                                      // update
  kf_P *= (1.0 - K);
  return (uint32_t)llround(kf_x);
}

// ---------- motion-tolerant weight estimate ----------
// The Kalman output above is for the *eye* — a smooth number on the LCD. It is
// no good for recording a wriggling baby: smoothing a signal that swings +/-1 kg
// just gives you a smooth wrong number, and the old "held within 3 g for 1.2 s"
// test never fires at all. DynWeigh averages the RAW samples instead (see
// dynweigh.h for why that is the physically correct thing to do) and says how
// much it trusts the answer. Fed from the raw ADC, never the filtered one.
//
// Owned by the loop task: push()/result() are only ever called from loop(). The
// BLE task must not reset it directly (that would race a 16 KB buffer against a
// reader) — it raises g_dwResetReq and the loop does the reset.
static DynWeigh g_dw;
static volatile bool g_dwResetReq = false;

// ---------- Recorded-weight log: persisted across power cycles (NVS) ----------
// The on-screen Weights list is otherwise RAM-only, so a reboot/unplug wiped it.
// Persist the ring here (newest at index 0) and replay it into the UI at boot.
#define WREC_MAX 40
#include "wlog_compact.h"      // WRec + wlog_compact(): shared with the host test
#include "daykey.h"            // a weigh-in's date key back as a day number
#include "dayhist.h"           // the growth record: one weight a day, a year of them
static Preferences g_prefs;

// Called once from setup(), after g_prefs is open. Reads why we restarted and
// what the previous run was doing, and keeps a running count of the abnormal
// ones so a rare fault is still visible weeks later.
static void crashReport() {
  const esp_reset_reason_t r = esp_reset_reason();
  snprintf(g_resetWhy, sizeof(g_resetWhy), "%s", resetName(r));
  g_crashN = g_prefs.getUInt("crashN", 0);
  const bool abnormal = (r == ESP_RST_PANIC || r == ESP_RST_TASK_WDT ||
                         r == ESP_RST_INT_WDT || r == ESP_RST_WDT || r == ESP_RST_BROWNOUT);
  if (rtcMagic == CRASH_MAGIC) {
    g_prevUp = rtcUpSec;
    L("[boot] reset: %s | previous run %lus, heap was %lu, state%s%s%s%s%s\n",
      g_resetWhy, (unsigned long)rtcUpSec, (unsigned long)rtcHeap,
      (rtcFlags & CF_WIFI)  ? " wifi"  : "", (rtcFlags & CF_SCALE) ? " scale" : "",
      (rtcFlags & CF_OTA)   ? " OTA"   : "", (rtcFlags & CF_CLOUD) ? " cloud" : "",
      (rtcFlags & CF_LCD)   ? " lcd-on" : "");
  } else {
    L("[boot] reset: %s | no previous-run data (power cycle clears it)\n", g_resetWhy);
    rtcBoots = 0;
  }
  rtcBoots++;
  if (abnormal) {   // rare, so writing here costs no meaningful flash wear
    const uint32_t n = g_prefs.getUInt("crashN", 0) + 1;
    g_prefs.putUInt("crashN", n); g_crashN = n;
    g_prefs.putString("crashWhy", g_resetWhy);
    g_prefs.putUInt("crashUp", g_prevUp);
    L("[boot] ** ABNORMAL RESET #%lu ** %s\n", (unsigned long)n, g_resetWhy);
  }
  rtcMagic = CRASH_MAGIC; rtcUpSec = 0; rtcHeap = 0; rtcFlags = 0;
}

static void crashShow() {
  if (!logClient || !logClient.connected()) return;
  logClient.printf("[boot] this boot: %s\n", g_resetWhy);
  if (g_prevUp) logClient.printf("[boot] previous run lasted %lus\n", (unsigned long)g_prevUp);
  logClient.printf("[boot] boots since last power cycle: %lu\n", (unsigned long)rtcBoots);
  logClient.printf("[crash] abnormal resets ever: %lu, last: %s after %lus\n",
                   (unsigned long)g_crashN,
                   g_prefs.getString("crashWhy", "none").c_str(),
                   (unsigned long)g_prefs.getUInt("crashUp", 0));
  logClient.printf("[up] %lus, heap %u/%u\n", (unsigned long)(millis() / 1000),
                   (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
}

static void crashClear() {   // forget the history, e.g. after a 'hang' test
  g_prefs.remove("crashN"); g_prefs.remove("crashWhy"); g_prefs.remove("crashUp");
  g_crashN = 0;
  if (logClient && logClient.connected()) logClient.println("[crash] history cleared");
}

// Subscribe the Arduino loop task to the task watchdog. The core only watches
// CPU0's idle task by default and the loop runs on CPU1, so a wedged UI thread
// was never caught. Widen the timeout first: 5 s is shorter than things the loop
// legitimately does.
static void loopWdtArm() {
  esp_err_t e;
#if ESP_IDF_VERSION_MAJOR >= 5
  const esp_task_wdt_config_t cfg = { .timeout_ms = LOOP_WDT_MS,
                                      .idle_core_mask = (1 << 0),   // keep the stock CPU0 idle check
                                      .trigger_panic = true };
  e = esp_task_wdt_reconfigure(&cfg);                  // the core already init'd it
  if (e != ESP_OK) e = esp_task_wdt_init(&cfg);        // ...unless it did not
#else
  e = esp_task_wdt_init(LOOP_WDT_MS / 1000, true);     // IDF 4.x: re-init updates the timeout
#endif
  const esp_err_t a = esp_task_wdt_add(NULL);          // setup() runs on the loop task
  L("[wdt] loop watchdog %lums (reconfigure=%d add=%d)\n",
    (unsigned long)LOOP_WDT_MS, (int)e, (int)a);
}

static int tareSum();   // defined with the tare items, below the ui8.h include

// ---------- what the baby can plausibly weigh today ----------
// Motion can be averaged out; contamination cannot. A forearm resting on the pad
// is steady and self-consistent, so the estimator happily calls it "settled +/-1 g"
// — nothing in the signal says otherwise. Birth weight and age are the outside
// information that settles it, and the band has to GROW with the baby or it turns
// into a nuisance (too tight) or a no-op (too loose). The model lives in
// babyband.* so it can be regression-tested against WHO growth data on the host.
//
// Every trusted weigh-in becomes the anchor, which is what keeps the band tight
// and self-correcting: the baby's own recent weight beats any growth model.
static time_t babyBirthEpoch() {
  struct tm bt = {};
  bt.tm_year = g_cfg.babyBirthY - 1900; bt.tm_mon = g_cfg.babyBirthMon - 1; bt.tm_mday = g_cfg.babyBirthDay;
  bt.tm_hour = 12; bt.tm_isdst = -1;
  return mktime(&bt);
}
// Published to HA so the band is verifiable at a glance. Worth the two ints: the
// check is invisible from outside until it rejects something, and "is it actually
// armed?" is not a question you want to answer by reasoning about boot ordering.
static int g_bandLo = 0, g_bandHi = 0;
static bool updateBand() {                                  // false = no band set yet
  // Was `#if BABY_BIRTH_G > 0`. The birth weight is configuration now, not a
  // build-time constant, so the test has to happen at runtime -- and a device
  // with no baby configured must still run, just without a plausibility band.
  if (g_cfg.babyBirthG <= 0) { g_dw.setBand(0, 0); return true; }   // deliberately disabled
  const time_t now = time(nullptr);
  if (now < 1700000000) { g_dw.setBand(0, 0); g_bandLo = g_bandHi = 0; return false; }  // no clock -> no age, no check
  const time_t birth = babyBirthEpoch();
  double d = difftime(now, birth) / 86400.0;
  if (d < 0) d = 0;
  const int      aG = g_prefs.getInt("anchG", 0);           // last trusted weigh-in
  const uint32_t aT = g_prefs.getUInt("anchT", 0);
  const double   aD = aT ? difftime((time_t)aT, birth) / 86400.0 : -1.0;
  const BabyBand b = babyBand(g_cfg.babyBirthG, d, aG, aD);
  // The band describes the BABY, but DynWeigh only ever sees the gross pad load,
  // so shift it up by whatever the baby is wearing. Without this a swaddled baby
  // trips "too heavy" on its own blanket.
  const int tare = tareSum();
  g_dw.setBand(b.lo + tare, b.hi + tare);
  g_bandLo = b.lo; g_bandHi = b.hi;
  static int lastLo = -1, lastHi = -1;
  if (b.lo != lastLo || b.hi != lastHi) {
    lastLo = b.lo; lastHi = b.hi;
    L("[band] day %.1f  %d..%d g  (anchor %d g, %.1f d old)\n", d, b.lo, b.hi, aG,
      aD >= 0 ? d - aD : -1.0);
  }
  return true;
}

static WRec g_wrec[WREC_MAX];
static int  g_nwrec = 0;
// Bumped on every local change and published with the log. onMqttMsg used to
// adopt HA's copy whenever it held MORE rows, which was only ever a proxy for
// "our NVS was wiped". It meant any edit that SHORTENS the log -- a deletion, a
// compaction -- was undone a second later by the broker replaying our own
// previous retained publish. A revision says which copy is newer; the row count
// never did.
static uint32_t g_wrev = 0;
static void wlogSave(bool bump = true) {
  if (bump) g_wrev++;
  g_prefs.putBytes("wlog", g_wrec, (size_t)g_nwrec * sizeof(WRec));
  g_prefs.putInt("wlogn", g_nwrec);
  g_prefs.putUInt("wlogrev", g_wrev);
}
static void wlogLoad() {                          // restore from NVS at boot
  int n = g_prefs.getInt("wlogn", 0);
  if (n < 0) n = 0; if (n > WREC_MAX) n = WREC_MAX;
  size_t got = g_prefs.getBytes("wlog", g_wrec, (size_t)n * sizeof(WRec));
  g_nwrec = (got == (size_t)n * sizeof(WRec)) ? n : 0;   // drop a partial/corrupt blob
  g_wrev  = g_prefs.getUInt("wlogrev", 0);
}
// ---------- the pending-cloud queue, mirrored into NVS ----------
// The weigh-in log above survives a reboot; until now the CLOUD side of the same
// weigh-in did not, so an outage plus a restart lost it from Hatch for good.
static void cqSave() {
  g_prefs.putBytes("cloudq", g_cq, (size_t)g_ncq * sizeof(CQRec));
  g_prefs.putInt("cloudqn", g_ncq);
}
static void cqLoad() {                            // restore at boot
  int n = g_prefs.getInt("cloudqn", 0);
  if (n < 0 || n > CQ_MAX) n = 0;
  const size_t want = (size_t)n * sizeof(CQRec);
  g_ncq = (n && g_prefs.getBytes("cloudq", g_cq, want) == want) ? n : 0;
  const int bad = cq_sanitize(g_cq, &g_ncq, CQ_MAX);   // never replay a corrupt blob into the chart
  if (bad) { L("[cloudq] dropped %d unusable row(s) from NVS\n", bad); cqSave(); }
  if (g_ncq) { L("[cloudq] %d weigh-in(s) still owed to the cloud\n", g_ncq); g_cqKick = true; }
}
// Queue a weigh-in for Hatch; called from the loop thread.
static void cqEnqueue(int grams) {
  const time_t t = time(nullptr);
  const uint32_t ts = (t >= 1700000000) ? (uint32_t)t : 0u;
  const bool held = s_cqMux && xSemaphoreTake(s_cqMux, pdMS_TO_TICKS(200)) == pdTRUE;
  const int r = cq_push(g_cq, &g_ncq, CQ_MAX, ts, (int32_t)grams);
  if (r) cqSave();                                // 0 = duplicate, nothing changed
  const int depth = g_ncq;
  if (held) xSemaphoreGive(s_cqMux);
  if (r == -1)     L("[cloudq] full -- dropped the oldest to fit %d g\n", grams);
  else if (r == 0) L("[cloudq] %d g is already queued; not duplicating it\n", grams);
  if (!ts)         L("[cloudq] no clock yet, so %d g is queued without its own time\n", grams);
  L("[cloudq] queued %d g, depth=%d\n", grams, depth);
  g_cqToast = true;                               // the next result is the one the user is waiting on
  g_cqKick  = true;
  if (WiFi.status() != WL_CONNECTED) {            // nothing to try with: say so now, not never
    g_cqToast = false;
    g_cloudResult = CLOUD_QUEUED;
  }
}

static void cqShow() {
  logClient.printf("[cloudq] %d of %d weigh-in(s) owed to Hatch%s\n", g_ncq, CQ_MAX,
                   g_ncq ? ", oldest first:" : "");
  for (int i = 0; i < g_ncq; i++) {
    char ts[24]; char uk[24];
    if (g_cq[i].ts) tsStrLocal((time_t)g_cq[i].ts, ts, sizeof(ts));
    else            snprintf(ts, sizeof(ts), "(no clock at record)");
    cq_key(g_cq[i].ts, g_cq[i].grams, uk, sizeof(uk));
    logClient.printf("  %2d  %5d g  %-21s  %s\n", i, (int)g_cq[i].grams, ts, uk);
  }
}
// Throw away weigh-ins that never reached the cloud. Deliberately not wired to
// anything on the panel: the only reason to want this is a queue the server
// keeps rejecting, and that is a decision to make at the log port with the list
// in front of you, not a button to brush past with a baby in one arm.
static void cqClear() {
  const bool held = s_cqMux && xSemaphoreTake(s_cqMux, pdMS_TO_TICKS(500)) == pdTRUE;
  const int had = g_ncq;
  g_ncq = 0; cqSave();
  if (held) xSemaphoreGive(s_cqMux);
  logClient.printf("cloud queue cleared: %d weigh-in(s) discarded, never synced\n", had);
  L("[cloudq] CLEARED by command -- %d weigh-in(s) discarded\n", had);
}

static void wlogPush(int grams, const char *day, const char *tm) {  // prepend + persist
  if (g_nwrec < WREC_MAX) g_nwrec++;
  for (int i = g_nwrec - 1; i > 0; i--) g_wrec[i] = g_wrec[i - 1];  // shift down; oldest falls off
  g_wrec[0].grams = grams;
  snprintf(g_wrec[0].day, sizeof(g_wrec[0].day), "%s", day ? day : "");
  snprintf(g_wrec[0].tm,  sizeof(g_wrec[0].tm),  "%s", tm  ? tm  : "");
  wlogSave();
}
// Collapse every past day to one row: its median. A wriggling baby gets weighed
// two or three times in a sitting and only one of those numbers is the day's
// weight -- the rest are noise that makes the Weights tab a scroll instead of a
// growth record. TODAY is left alone, because today is the sitting you are in
// the middle of and you want to see what you just logged.
// It also buys back history: 40 raw rows covered 12 days, 40 daily medians
// cover 40, so the ring stops dropping October to make room for November.
// Returns the number of rows removed (0 = nothing to do, caller skips the save).
static int wlogCompact(const char *today) {
  if (time(nullptr) < 1700000000) return 0;   // no real date -> every row looks "past"
  return wlog_compact(g_wrec, &g_nwrec, WREC_MAX, today);
}

// ---------- The growth record: one weight a day, 400 days of them ----------
// A different store from the weigh-in log above, and dayhist.h argues the
// case in full. Short version: the log is 44 bytes a row because it carries
// the formatted date and time the Weights tab prints, and the whole of it is
// serialised into one MQTT payload on every change, so it is capped at 40
// rows -- 40 days once compaction has run. The Growth tab asks for twenty
// weeks and twelve months. Reading the log, it could only ever draw three
// weekly buckets and two monthly ones, which is what it was doing.
//
// This store is four bytes a day: 1.6 KB of NVS for thirteen months. It holds
// the DERIVED value -- the day's median, the same number the Weights tab
// settles on once that day has been compacted -- so the log stays the thing
// you scroll and delete, and this stays the thing the chart reads.
static DHRec g_dh[DH_DAYS];
static int   g_ndh = 0;

static void dhSave() {
  g_prefs.putBytes("dhist", g_dh, (size_t)g_ndh * sizeof(DHRec));
  g_prefs.putInt("dhistn", g_ndh);
}
static void dhLoad() {
  int n = g_prefs.getInt("dhistn", 0);
  if (n < 0) n = 0; if (n > DH_DAYS) n = DH_DAYS;
  const size_t got = g_prefs.getBytes("dhist", g_dh, (size_t)n * sizeof(DHRec));
  g_ndh = (got == (size_t)n * sizeof(DHRec)) ? n : 0;   // drop a partial/corrupt blob
}

// Re-derive every day the weigh-in log still covers and write it into the
// record. The log is newest-first with each day's rows contiguous, so one
// pass finds the runs. Days OLDER than the log are left exactly as they are:
// that is the entire point of the store. It also means a deletion can only
// correct a day the log still holds -- once a day has aged out of the log,
// the record's copy of it is the only one left and is taken as settled.
// Returns how many days moved, so the caller can skip the NVS write.
static int dhSyncFromLog() {
  int changed = 0;
  for (int i = 0; i < g_nwrec; ) {
    int j = i;
    while (j < g_nwrec && strcmp(g_wrec[j].day, g_wrec[i].day) == 0) j++;
    const long d = daykey_day(g_wrec[i].day);
    if (d >= 0) {
      // The day's median, the same statistic wlog_compact() will settle on
      // when this day stops being today. Computing it here too means the
      // curve does not jump the moment compaction runs.
      int v[16];
      const int c = (j - i) > 16 ? 16 : (j - i);
      for (int k = 0; k < c; k++) v[k] = g_wrec[i + k].grams;
      for (int a = 1; a < c; a++) {              // insertion sort; c is 1-3 in practice
        const int x = v[a]; int b = a - 1;
        while (b >= 0 && v[b] > x) { v[b + 1] = v[b]; b--; }
        v[b + 1] = x;
      }
      changed += dayhist_put(g_dh, &g_ndh, DH_DAYS, d,
                             (c & 1) ? v[c / 2] : (v[c / 2 - 1] + v[c / 2] + 1) / 2);
    }
    i = j;
  }
  return changed;
}
static void dhPushUI() {
  ui8_hist_clear();
  for (int i = 0; i < g_ndh; i++) ui8_hist_add(dayhist_day(g_dh, i), g_dh[i].grams);
  ui8_hist_done();                               // one repaint for the batch
}
// Sync, persist if anything moved, repaint. Every path that changes the log
// ends here, including the one that just added a row.
static void dhRefresh() {
  if (dhSyncFromLog()) dhSave();
  dhPushUI();
}

// ---- growth-record repair over the log port ----
// The record is derived from the weigh-in log and nothing else, which means it
// can only ever know what this scale has weighed. The Hatch cloud holds the
// weeks before this scale existed, and the log cannot carry them: 40 rows that
// daily compaction turns into 40 days, so anything older is dropped again the
// moment it arrives. So a day can also be written straight into the record.
//
// This is a repair tool, not a feature. It is deliberately not reachable from
// the panel, dhshow is the backup (its output is a valid dhput line), and there
// is no clear: a growth record is not something to offer to erase by accident.
static void dhShow() {
  logClient.printf("[dh] %d days, oldest first (paste back as 'dhput <date> <g> ...')\n", g_ndh);
  for (int i = 0; i < g_ndh; i++) {
    int y, m, d;
    daykey_civil(dayhist_day(g_dh, i), &y, &m, &d);
    logClient.printf("  %04d-%02d-%02d %d\n", y, m, d, g_dh[i].grams);
  }
}
// Pull the next space-delimited token. Returns 0 at the end of the string.
static int dhTok(const char *s, int *i, char *out, size_t cap) {
  while (s[*i] == ' ') (*i)++;
  if (!s[*i]) return 0;
  size_t k = 0;
  while (s[*i] && s[*i] != ' ') { if (k + 1 < cap) out[k++] = s[*i]; (*i)++; }
  out[k] = 0;
  return 1;
}
// "dhput 2026-09-14 3417 2026-09-15 3342 ..." -- as many date/gram pairs as fit
// on one line, so a seven-week backfill is one command instead of fifty. A pair
// that will not parse is counted and skipped; the rest still land.
static void dhPut_cmd(const String &arg) {
  int ok = 0, bad = 0, changed = 0, i = 0;
  const char *s = arg.c_str();
  char a[24], b[24];
  while (dhTok(s, &i, a, sizeof(a))) {
    if (!dhTok(s, &i, b, sizeof(b))) { bad++; break; }          // a date with no weight
    int y = 0, mo = 0, d = 0;
    const int g = atoi(b);
    if (sscanf(a, "%d-%d-%d", &y, &mo, &d) != 3 ||
        y < 2024 || y > 2099 || mo < 1 || mo > 12 || d < 1 || d > 31 ||
        g <= 0 || g > 65535) { bad++; continue; }
    changed += dayhist_put(g_dh, &g_ndh, DH_DAYS, daykey_civil_day(y, mo, d), g);
    ok++;
  }
  if (changed) { dhSave(); dhPushUI(); }                        // one write, one repaint
  logClient.printf("[dh] %d accepted, %d rejected, %d days changed, %d days stored\n",
                   ok, bad, changed, g_ndh);
}

// "dhdel 2026-05-01" -- the counterpart to wlogdel. Deleting a weigh-in only
// corrects the curve while the log still holds another row for that day; take
// the day's last row away and dhSyncFromLog() stops looking at the day
// entirely, leaving the bad number in the record. One day at a time, by date,
// and no way to clear the lot: this exists to remove a misreading, and a
// growth record is not something to offer to erase by accident.
static void dhDel_cmd(const String &arg) {
  int y = 0, mo = 0, d = 0;
  if (sscanf(arg.c_str(), "%d-%d-%d", &y, &mo, &d) != 3 ||
      y < 2024 || y > 2099 || mo < 1 || mo > 12 || d < 1 || d > 31) {
    logClient.println("[dh] usage: dhdel YYYY-MM-DD");
    return;
  }
  const long day = daykey_civil_day(y, mo, d);
  const int was = dayhist_get(g_dh, g_ndh, day);
  if (!dayhist_del(g_dh, &g_ndh, day)) {
    logClient.printf("[dh] %04d-%02d-%02d is not in the record (%d days)\n", y, mo, d, g_ndh);
    return;
  }
  dhSave();
  dhPushUI();
  logClient.printf("[dh] removed %04d-%02d-%02d (%d g), %d days left\n", y, mo, d, was, g_ndh);
}

// ---------- LCD backlight: persisted brightness + idle sleep / weight-wake ----------
#define BL_CH 7
static int  g_brightPct = 100;                  // 10..100 %, persisted in NVS
static int  g_idleMin   = 1;                     // 1..30 min screen/WiFi idle timeout, persisted in NVS
static int  g_units     = 0;                     // display unit (UI8_G..UI8_OZ == 0..4), persisted in NVS
static bool g_lcdOn = true;
static int  g_lcdOffRefG = 0;                   // weight when the screen slept (wake-on-delta baseline)
static const int      LCD_WAKE_DELTA_G = 500;   // a >=500 g change wakes the screen ("pressed hard")
static uint32_t idleMs() { return (uint32_t)g_idleMin * 60000UL; }  // screen-off delay from the slider
static uint8_t brightPwm(int pct) {             // 10..100 % -> ~25..255 PWM (never fully dark when on)
  if (pct < 10) pct = 10; if (pct > 100) pct = 100;
  return (uint8_t)((pct * 255 + 50) / 100);
}
static void applyBacklight() { ledcWrite(BL_CH, g_lcdOn ? brightPwm(g_brightPct) : 0); }

static void onScaleAdc(NimBLERemoteCharacteristic *, uint8_t *d, size_t n, bool) {
  if (phoneConn && pc_adc) { pc_adc->setValue(d, n); pc_adc->notify(); }
  if (n >= 3) { s_adc = (uint32_t)d[0] | ((uint32_t)d[1] << 8) | ((uint32_t)d[2] << 16); s_new = true; s_lastMs = millis(); }
}
static void fwd(NimBLECharacteristic *pc, uint8_t *d, size_t n) { if (phoneConn && pc) { pc->setValue(d, n); pc->notify(); } }
static void onScaleRx (NimBLERemoteCharacteristic *, uint8_t *d, size_t n, bool) { fwd(pc_rx, d, n); }
static void onScale006(NimBLERemoteCharacteristic *, uint8_t *d, size_t n, bool) { fwd(pc_006, d, n); }
static void onScale007(NimBLERemoteCharacteristic *, uint8_t *d, size_t n, bool) { fwd(pc_007, d, n); }
static void onScaleDfu(NimBLERemoteCharacteristic *, uint8_t *d, size_t n, bool) { fwd(pc_dfu1, d, n); }

class WriteRelay : public NimBLECharacteristicCallbacks {
  NimBLERemoteCharacteristic **t; const char *nm;
public:
  WriteRelay(NimBLERemoteCharacteristic **tt, const char *n) : t(tt), nm(n) {}
  void onWrite(NimBLECharacteristic *c) override {                       // 1.x signature
    std::string v = c->getValue();
    if (t && *t) (*t)->writeValue((uint8_t *)v.data(), v.length(), false);   // NON-BLOCKING
  }
  void onSubscribe(NimBLECharacteristic *, ble_gap_conn_desc *, uint16_t sub) override {
    L("phone SUB %s=%d\n", nm, sub);
  }
};
class SrvCB : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer *) override { phoneConn = true; g_phoneCount++; L("[phone connected]\n"); }
  void onDisconnect(NimBLEServer *) override { phoneConn = false; L("[phone disconnected]\n"); NimBLEDevice::startAdvertising(); }
};
class CliCB : public NimBLEClientCallbacks {
  void onDisconnect(NimBLEClient *) override { scaleConn = false; g_tared = false; g_dwResetReq = true; L("[scale lost]\n"); }
};

static std::string readC(NimBLERemoteService *s, uint16_t u) {
  if (!s) return std::string();
  auto c = s->getCharacteristic(NimBLEUUID(u));
  if (c && c->canRead()) { NimBLEAttValue v = c->readValue(); return std::string((const char *)v.data(), v.length()); }
  return std::string();
}
static bool connectScale() {
  if (!cli) { cli = NimBLEDevice::createClient(); cli->setClientCallbacks(new CliCB(), false); cli->setConnectTimeout(5); }
  if (!cli->connect(NimBLEAddress(std::string(g_cfg.scaleMac), 1))) return false;
  auto ss = cli->getService(SVC); if (!ss) return false;
  rc_adc = ss->getCharacteristic(U_ADC); rc_rx = ss->getCharacteristic(U_RX);
  rc_006 = ss->getCharacteristic(U_006); rc_007 = ss->getCharacteristic(U_007);
  rc_003 = ss->getCharacteristic(U_003); rc_004 = ss->getCharacteristic(U_004);
  auto cal = ss->getCharacteristic(U_CAL); if (cal) cal_val = cal->readValue();
  if (rc_007) adv_val = rc_007->readValue();
  auto di = cli->getService(NimBLEUUID((uint16_t)0x180a));
  model_v = readC(di, 0x2a24); serial_v = readC(di, 0x2a25); fw_v = readC(di, 0x2a26); hw_v = readC(di, 0x2a27); manu_v = readC(di, 0x2a29);
  batt_v = readC(cli->getService(NimBLEUUID((uint16_t)0x180f)), 0x2a19);
  if (rc_adc) rc_adc->subscribe(true, onScaleAdc);
  if (rc_rx)  rc_rx->subscribe(true, onScaleRx);
  if (rc_006) rc_006->subscribe(true, onScale006);
  if (rc_007) rc_007->subscribe(true, onScale007);
  auto dfu = cli->getService(DFU_SVC);
  if (dfu) { rc_dfu1 = dfu->getCharacteristic(DFU_1531); if (rc_dfu1 && rc_dfu1->canNotify()) rc_dfu1->subscribe(true, onScaleDfu); }
  scaleConn = true; s_lastMs = millis();
  L("[scale linked] model='%s' fw='%s'\n", model_v.c_str(), fw_v.c_str());
  return true;
}
static NimBLECharacteristic *mkRead(NimBLEService *s, uint16_t u) { return s->createCharacteristic(NimBLEUUID(u), NIMBLE_PROPERTY::READ); }
static void setV(NimBLECharacteristic *c, std::string &v) { if (c && v.size()) c->setValue((uint8_t *)v.data(), v.size()); }
static void buildServerStructure() {
  srv = NimBLEDevice::createServer();
  srv->setCallbacks(new SrvCB());
  auto svc = srv->createService(SVC);
  pc_adc = svc->createCharacteristic(U_ADC, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  pc_cal = svc->createCharacteristic(U_CAL, NIMBLE_PROPERTY::READ);
  auto pc_003 = svc->createCharacteristic(U_003, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR); pc_003->setCallbacks(new WriteRelay(&rc_003, "003"));
  auto pc_004 = svc->createCharacteristic(U_004, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR); pc_004->setCallbacks(new WriteRelay(&rc_004, "004"));
  pc_rx  = svc->createCharacteristic(U_RX, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR | NIMBLE_PROPERTY::NOTIFY); pc_rx->setCallbacks(new WriteRelay(&rc_rx, "RX"));
  pc_006 = svc->createCharacteristic(U_006, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  pc_006->setCallbacks(new WriteRelay(nullptr, "006"));
  pc_007 = svc->createCharacteristic(U_007, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  svc->start();
  auto di = srv->createService(NimBLEUUID((uint16_t)0x180a));
  pc_model = mkRead(di, 0x2a24); pc_serial = mkRead(di, 0x2a25); pc_fw = mkRead(di, 0x2a26); pc_hw = mkRead(di, 0x2a27); pc_manu = mkRead(di, 0x2a29);
  di->start();
  auto bsv = srv->createService(NimBLEUUID((uint16_t)0x180f));
  pc_batt = bsv->createCharacteristic(NimBLEUUID((uint16_t)0x2a19), NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  bsv->start();
  auto dfusvc = srv->createService(DFU_SVC);
  pc_dfu1 = dfusvc->createCharacteristic(DFU_1531, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::NOTIFY);
  pc_dfu1->setCallbacks(new WriteRelay(&rc_dfu1, "DFU"));
  dfusvc->createCharacteristic(DFU_1532, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  dfusvc->start();
  srv->start();
}
static void populateAndAdvertise() {
  setV(pc_cal, cal_val); setV(pc_007, adv_val);
  setV(pc_model, model_v); setV(pc_serial, serial_v); setV(pc_fw, fw_v); setV(pc_hw, hw_v); setV(pc_manu, manu_v);
  setV(pc_batt, batt_v);
  NimBLEAdvertising *adv = NimBLEDevice::getAdvertising();
  NimBLEAdvertisementData ad;
  ad.setFlags(0x06); ad.setName("Hatch Baby Grow");
  uint8_t mfg[] = {0x34, 0x04, 0x47, 0x63};
  ad.setManufacturerData(std::string((char *)mfg, 4));
  adv->setAdvertisementData(ad);
  NimBLEAdvertisementData sr; sr.setName("Hatch Baby Grow"); adv->setScanResponseData(sr);
  adv->start();
  g_advertising = true;
  L("[clone advertising]\n");
}
// ---------- scale picker: the scan ----------
// THREADING. This runs on bleTask, and LVGL is not thread-safe, so nothing here
// touches the UI. Results land in g_scanHit and loop() draws them -- the same
// split the ADC notifications already use. Getting this wrong does not fail
// loudly; it corrupts the display list under a baby.
struct ScanHit { char name[24]; char mac[18]; int rssi; };
static ScanHit g_scanHit[UI8_SCAN_MAX];
static volatile int  g_nScanHit = 0;
static volatile bool g_scanReq  = false;   // UI asked for a scan
static volatile bool g_scanDone = false;   // results ready for the UI thread
static char g_scanPickMac[18] = "";        // set by the UI callback, consumed by loop()

// Everything in range would be thirty phones and a fridge. Three ways to look
// like a Hatch scale, because a stranger's unit may advertise differently from
// the one this was written against and showing nothing is the worse failure.
static bool looksLikeScale(NimBLEAdvertisedDevice *d) {
  if (d->isAdvertisingService(SVC)) return true;
  if (d->haveManufacturerData()) {
    std::string m = d->getManufacturerData();
    if (m.size() >= 2 && (uint8_t)m[0] == 0x34 && (uint8_t)m[1] == 0x04) return true;
  }
  if (d->haveName()) {
    std::string n = d->getName();
    for (auto &c : n) c = (char)tolower((unsigned char)c);
    if (n.find("hatch") != std::string::npos || n.find("grow") != std::string::npos) return true;
  }
  return false;
}

static void doScan() {
  g_nScanHit = 0;
  NimBLEScan *sc = NimBLEDevice::getScan();
  sc->setActiveScan(true);                 // ask for the scan response, which carries the name
  sc->setInterval(100); sc->setWindow(99);
  NimBLEScanResults r = sc->start(5, false);
  // This device advertises AS a Hatch Grow -- that is the whole point of the
  // clone -- so without this it offers itself as the scale to pair with.
  const std::string self = NimBLEDevice::getAddress().toString();
  int n = 0;
  for (int i = 0; i < r.getCount() && n < UI8_SCAN_MAX; i++) {
    NimBLEAdvertisedDevice d = r.getDevice(i);
    const std::string addr = d.getAddress().toString();
    if (addr == self) continue;
    if (!looksLikeScale(&d)) continue;
    snprintf(g_scanHit[n].mac,  sizeof(g_scanHit[n].mac),  "%s", addr.c_str());
    snprintf(g_scanHit[n].name, sizeof(g_scanHit[n].name), "%s",
             d.haveName() ? d.getName().c_str() : "");
    g_scanHit[n].rssi = d.getRSSI();
    n++;
  }
  sc->clearResults();
  g_nScanHit = n;
  g_scanDone = true;
  L("[scan] %d candidate(s) of %d advertisers\n", n, (int)r.getCount());
}

static void bleTask(void *) {
  for (;;) {
    if (g_otaActive) { vTaskDelay(pdMS_TO_TICKS(500)); continue; }   // hold BLE work during an OTA flash
    // A scan and the reconnect retry cannot both own the controller. The retry
    // fires every 3 s, so without this the scan is started and torn down under
    // itself and returns nothing -- on a device with no scale paired, which is
    // exactly when the picker is the only screen that matters.
    if (g_scanReq) { g_scanReq = false; doScan(); continue; }
    if (!scaleConn) { if (connectScale()) populateAndAdvertise(); else vTaskDelay(pdMS_TO_TICKS(3000)); }
    else if (!phoneConn && millis() - s_lastMs > 6000) { if (cli) cli->disconnect(); scaleConn = false; g_tared = false; g_dwResetReq = true; }
    vTaskDelay(pdMS_TO_TICKS(400));
  }
}

// ================= LVGL 8 UI (layout lives in the shared, hardware-free ui8.c) ===

// What the user sees for the motion class. DynWeigh::motionWord() stays English
// so the serial log and the HA attributes remain machine-greppable.
static const char *motionWordTr(uint8_t m) {
  switch (m) {
    case DW_CALM:    return ui8_tr(UI8_S_MO_CALM);
    case DW_WRIGGLE: return ui8_tr(UI8_S_MO_WRIGGLE);
    case DW_ACTIVE:  return ui8_tr(UI8_S_MO_ACTIVE);
    default:         return ui8_tr(UI8_S_MO_KICKING);
  }
}

// ---------- tare items: diaper / clothes / swaddle ----------
// Measured on this scale the clothing swing is 77-240 g, against ~30 g/day of
// real newborn growth — so 3 to 8 days of growth. A trend line drawn through
// mixed dressed and undressed weigh-ins is mostly laundry, and no amount of
// motion-averaging touches that. Weigh each item once, tick what the baby has
// on, and every weigh-in reports the baby.
static int  g_tareG[UI8_NTARE]   = {-1, -1, -1, -1};  // -1 = never measured
static bool g_tareUse[UI8_NTARE] = {false, false, false, false};
static const char *TARE_KEY_G[UI8_NTARE] = {"tgDiaper", "tgClothes", "tgSwaddle", "tgGloves"};
static const char *TARE_KEY_U[UI8_NTARE] = {"tuDiaper", "tuClothes", "tuSwaddle", "tuGloves"};
static const char *TARE_NAME[UI8_NTARE]  = {"diaper", "clothes", "swaddle", "mittens"};
// What the household renamed each item to, "" for the built-in name. Stored as
// what was TYPED, never as the resolved default: storing "Diaper" would pin the
// item to English for a device that later switches language.
static const char *TARE_KEY_N[UI8_NTARE] = {"tnDiaper", "tnClothes", "tnSwaddle", "tnGloves"};
// TARE_NAME above is the NVS/log key and stays English. This is the same item
// for the screen. Kept as a switch rather than UI8_S_ITEM_DIAPER + i so that
// reordering either enum is a compile error, not a mislabelled garment.
// The item's name for a toast or the band's attributes: whatever the Tare tab
// is showing, which is the typed name when there is one. ui8_tare_name() is
// the single place that decides, so a toast can never disagree with the chip.
static const char *tareNameTr(int i) {
  const char *custom = ui8_tare_name(i);
  if (custom && *custom) return custom;
  switch (i) {
    case UI8_TARE_DIAPER:  return ui8_tr(UI8_S_ITEM_DIAPER);
    case UI8_TARE_CLOTHES: return ui8_tr(UI8_S_ITEM_CLOTHES);
    case UI8_TARE_SWADDLE: return ui8_tr(UI8_S_ITEM_SWADDLE);
    default:               return ui8_tr(UI8_S_ITEM_GLOVES);
  }
}
static int tareSum() {                                 // what comes off every weigh-in
  int s = 0;
  for (int i = 0; i < UI8_NTARE; i++) if (g_tareUse[i] && g_tareG[i] > 0) s += g_tareG[i];
  return s;
}


// ---- Weight-log <-> HA reconcile (retained MQTT topic = HA's copy of the full log) ----
static void wlogRebuildUI() {                    // repaint the Weights list from g_wrec[]
  ui8_wlog_clear();
  for (int i = g_nwrec - 1; i >= 0; i--) ui8_wlog_add(g_wrec[i].grams, g_wrec[i].day, g_wrec[i].tm);
  dhRefresh();                                   // ...and the growth curve the list feeds
}
static void wlogPublishHA() {                     // push the full log to HA as a retained JSON blob
  if (!mqtt.connected()) return;
  JsonDocument doc;
  doc["n"] = g_nwrec;
  doc["rev"] = g_wrev;
  JsonArray arr = doc["entries"].to<JsonArray>();
  for (int i = 0; i < g_nwrec; i++) {
    JsonObject o = arr.add<JsonObject>();
    o["g"] = g_wrec[i].grams; o["d"] = g_wrec[i].day; o["t"] = g_wrec[i].tm;
  }
  static uint8_t out[2800];
  size_t n = serializeJson(doc, out, sizeof(out));
  mqtt.publish(HB "/weightlog", out, n, true);    // retained -> survives ESP reboot
  L("[wlog] published %d records to HA\n", g_nwrec);
}
// ---- weigh-in log repair over the log port ----
// There was no way to remove a bad row. The scale recorded two negative weights
// before on_record() was fixed (a reading below the presence threshold minus the
// tare), and a weigh-in list is a growth record -- it has to be correctable
// without wiping the whole thing.
static void wlogShow() {
  logClient.printf("[wlog] %d records (index 0 = newest)\n", g_nwrec);
  for (int i = 0; i < g_nwrec; i++)
    logClient.printf("  [%2d] %7d g   %s %s\n", i, g_wrec[i].grams, g_wrec[i].day, g_wrec[i].tm);
}
static void wlogDel(const String &arg) {
  const int i = arg.toInt();
  if (i < 0 || i >= g_nwrec) {
    logClient.printf("[wlog] no record %d (have %d)\n", i, g_nwrec); return;
  }
  logClient.printf("[wlog] deleting [%d] %d g %s %s\n",
                   i, g_wrec[i].grams, g_wrec[i].day, g_wrec[i].tm);
  for (int k = i; k < g_nwrec - 1; k++) g_wrec[k] = g_wrec[k + 1];
  g_nwrec--;
  wlogSave();
  wlogRebuildUI();
  // HA's retained copy is now LONGER than ours, and onMqttMsg adopts whichever
  // is longer -- without this republish the row we just deleted comes straight
  // back the next time the broker replays the topic.
  wlogPublishHA();
  logClient.printf("[wlog] %d records left\n", g_nwrec);
}

static void wlogCompact_cmd() {
  char d[24]; localDayStr(d, sizeof(d));
  const int rm = wlogCompact(d);
  if (!rm) { logClient.printf("[wlog] nothing to compact (%d records)\n", g_nwrec); return; }
  wlogSave(); wlogRebuildUI(); wlogPublishHA();
  logClient.printf("[wlog] compacted %d rows into daily medians, %d left\n", rm, g_nwrec);
}

static void onMqttMsg(char *topic, byte *payload, unsigned int len) {
  if (strcmp(topic, HB "/weightlog") != 0) return;
  JsonDocument doc;
  if (deserializeJson(doc, payload, len)) { g_wlogSynced = true; return; }   // ignore malformed
  JsonArray arr = doc["entries"].as<JsonArray>();
  int rn = (int)arr.size();
  const uint32_t rrev = doc["rev"] | 0u;
  // Two ways HA's copy wins, and "it is longer" is neither of them: our NVS was
  // wiped and we have nothing, or it carries a higher revision than ours. The
  // echo of our own publish has rrev == g_wrev and is correctly ignored.
  const bool adopt = (g_nwrec == 0) ? (rn > 0) : (rrev > g_wrev);
  if (adopt) {
    int n = rn > WREC_MAX ? WREC_MAX : rn;
    for (int i = 0; i < n; i++) {
      JsonObject o = arr[i];
      g_wrec[i].grams = o["g"] | 0;
      snprintf(g_wrec[i].day, sizeof(g_wrec[i].day), "%s", (const char *)(o["d"] | ""));
      snprintf(g_wrec[i].tm,  sizeof(g_wrec[i].tm),  "%s", (const char *)(o["t"] | ""));
    }
    g_nwrec = n; g_wrev = rrev; wlogSave(false);   // keep THEIR revision, do not bump past it
    char d[24]; localDayStr(d, sizeof(d));
    const int rm = wlogCompact(d);                 // the adopted copy may predate compaction
    if (rm) wlogSave();
    wlogRebuildUI();
    L("[wlog] reconciled from HA: adopted %d records (rev %u), compacted %d\n",
      g_nwrec, (unsigned)g_wrev, rm);
  }
  g_wlogSynced = true;                            // local >= HA -> keep local, republish to refresh HA
}

static lv_disp_draw_buf_t draw_buf;
static uint32_t g_lvUs = 0, g_lvN = 0, g_lvMax = 0;   // lv_timer_handler cost, per second
static void flush_cb(lv_disp_drv_t *disp, const lv_area_t *area, lv_color_t *px) {
  uint32_t w = area->x2 - area->x1 + 1, h = area->y2 - area->y1 + 1;
  gfx->draw16bitRGBBitmap(area->x1, area->y1, (uint16_t *)px, w, h);
  if (lv_disp_flush_is_last(disp)) gfx->flush();
  lv_disp_flush_ready(disp);
}
// ---------- hardware-in-the-loop: synthetic touch ----------
// The panel is the only way to reach the setup sheets, and until now the only
// way to test one was to be standing in front of it. These two primitives --
// inject a gesture, read the framebuffer back -- make the real hardware
// scriptable from a laptop, so a change can be exercised on the thing that
// actually ships instead of only in the simulator.
//
// SAFETY: with nothing queued, touch_read() below runs exactly the code it
// always ran. The injection is a guarded early return, not a rewrite of the
// real path -- the touchscreen on a production machine does not get rebuilt
// for a test feature. HIL_KEY empty disables the endpoints outright.
#ifndef HIL_KEY
#define HIL_KEY ""
#endif
// -DHIL_OFF is the production image: every endpoint below is compiled out and
// the key never reaches the binary, so the panel has no remote-control surface
// at all -- not a guarded one. The test harness is a development tool and this
// is the machine the family weighs a baby on; the two do not ship together.
// Only the HTTP side goes: touch_read() keeps the same shape in both builds,
// because nothing scripted can queue a gesture once there is no way in.
#ifdef HIL_OFF
#undef  HIL_KEY
#define HIL_KEY ""
#endif
#define HIL_MAX_PTS 32
struct HilPt { int16_t x, y; uint16_t ms; };
static HilPt   g_hilPt[HIL_MAX_PTS];
static uint8_t g_hilN = 0, g_hilI = 0;
static uint32_t g_hilUntil = 0;
// /hil/trace?on=1 turns on a line per indev state change. Off by default: this
// runs inside the LVGL read callback at 30 ms and the log port is TCP.
static bool g_hilTrace = false;
// Queued and consumed on the same task (both run under loop()), so no locking.
// Counters, so the host can tell "the panel never played my gesture" apart
// from "it played it and the UI did not react". Without them a lost tap and a
// broken button are the same screenshot, and the first is a test bug while
// the second is a product bug.
static uint32_t g_hilGest = 0, g_hilPlayed = 0;
static uint32_t g_realTouchAt = 0, g_realTouchN = 0;
#ifndef HIL_OFF
static void hilQueue(const HilPt *pts, uint8_t n) {
  if (n > HIL_MAX_PTS) n = HIL_MAX_PTS;
  memcpy(g_hilPt, pts, n * sizeof(HilPt));
  g_hilN = n; g_hilI = 0;
  g_hilUntil = millis() + (n ? g_hilPt[0].ms : 0);
  g_hilGest++;
}
#endif

static void touch_read(lv_indev_drv_t *, lv_indev_data_t *data) {
  if (g_hilI < g_hilN) {                    // a scripted gesture is running
    data->point.x = g_hilPt[g_hilI].x;
    data->point.y = g_hilPt[g_hilI].y;
    data->state   = LV_INDEV_STATE_PR;
    { static uint8_t seen = 0xFF;
      if (seen != g_hilI) { seen = g_hilI; g_hilPlayed++; } }
    if (g_hilTrace) { static int last = -1;
      if (last != g_hilI) { last = g_hilI;
        L("[t] PR %d,%d (point %u/%u)\n", data->point.x, data->point.y,
          (unsigned)g_hilI, (unsigned)g_hilN); } }
    if ((int32_t)(millis() - g_hilUntil) >= 0) {
      g_hilI++;
      if (g_hilI < g_hilN) g_hilUntil = millis() + g_hilPt[g_hilI].ms;
    }
    return;
  }
  // Falling through on the frame after the last point is what releases the
  // press: nobody is touching the glass, so axs_read() reports REL by itself.
  if (g_hilTrace && g_hilN) L("[t] injected gesture ended\n");
  g_hilN = g_hilI = 0;
  uint16_t rx, ry;
  if (axs_read(rx, ry)) {
    // A real finger. Remembered because this is a production machine: the
    // HIL endpoints must refuse to drive a panel somebody is already using,
    // and this is the only place that knows the difference.
    g_realTouchAt = millis(); g_realTouchN++;
    int16_t x = ry, y = SCR_H - 1 - (int16_t)rx;
    if (x < 0) x = 0; if (x >= SCR_W) x = SCR_W - 1; if (y < 0) y = 0; if (y >= SCR_H) y = SCR_H - 1;
    data->point.x = x; data->point.y = y; data->state = LV_INDEV_STATE_PR;
  } else {
    data->state = LV_INDEV_STATE_REL;
    if (g_hilTrace) { static uint32_t n = 0;
      if (++n % 33 == 1) L("[t] REL (idle)\n"); }
  }
}
// ---- activity state (Today counts, sleep timer, weigh-feed-weigh) ----
static int cntFeed = 0, cntDiaper = 0, cntSleep = 0;
static bool sleepRunning = false; static uint32_t sleepStart = 0;
static int  wfwStartG = 0, wfwStartConf = 0; static bool wfwActive = false;
static bool stableNow = false;

static inline int countsToG(double d) { return (int)lround(d * g_calSlope + d * d * g_calQuad); }
static int  curGrams() { return countsToG(double(s_adc_f) - g_tare); }

// The HIL interlock. This panel is not a test rig; it is the scale a baby is
// weighed on, and an injected tap does not know what is under it. On 2026-10-27
// a reproduction loop pressed Record at 7:38 PM because the script believed it
// was on the Settings tab tapping "change Wi-Fi" while somebody was weighing
// the baby on the Scale tab. It wrote a real record. Nothing in the harness
// could have known -- so the panel now says no.
//
// Two conditions, both meaning "a person is using this":
//   weight    anything substantial on the pad. 200 g is well above the items
//             (a nappy is 24 g) and far below a baby.
//   touch     a real finger in the last few seconds, from touch_read()'s
//             axs_read() path, which an injected gesture never reaches.
// Returns a one-word reason, or NULL when it is safe to drive the panel. One
// word because it travels in /hil/stat's space-separated key=value line and
// in the 409 body, and both are parsed by splitting on whitespace.
#ifndef HIL_OFF
#define HIL_BUSY_G       200
#define HIL_BUSY_TOUCH_MS 5000
static const char *hilBusy(void) {
  const int g = curGrams();
  if (g > HIL_BUSY_G || g < -HIL_BUSY_G) return "weight";
  if (g_realTouchN && millis() - g_realTouchAt < HIL_BUSY_TOUCH_MS) return "touch";
  return NULL;
}
#endif
static int  rawGrams() { return countsToG(double(s_adc)   - g_tare); }   // unsmoothed -> DynWeigh

// ---------- calibration, driven entirely from the log port ----------
// Deliberately NOT a UI page: this is production hardware, the screen is the
// one thing that must not break, and a calibration run needs you typing known
// masses anyway. tools/calibrate_scale.py drives these.
static void calShow() {
  if (!logClient || !logClient.connected()) return;
  logClient.printf("[cal] slope=%.9f quad=%.6g source=%s default=%.9f\n",
                   g_calSlope, g_calQuad, g_calFromNvs ? "nvs" : "built-in", SLOPE_DEFAULT);
}
static void calStart() {
  if (!logClient || !logClient.connected()) return;
  if (g_calRun) { logClient.println("[cal] already sampling"); return; }
  g_calN = 0; g_calSum = 0; g_calSumSq = 0; g_calMin = 0; g_calMax = 0;
  g_calEnd = millis() + CAL_MS; g_calRun = true;
  logClient.printf("[cal] sampling %u ms, hold still\n", (unsigned)CAL_MS);
}
static void calFinish() {
  g_calRun = false;
  if (!logClient || !logClient.connected()) return;
  if (g_calN < 10) { logClient.printf("[cal] FAILED only %u samples - is the scale linked?\n",
                                      (unsigned)g_calN); return; }
  const double mean = g_calSum / g_calN;
  // Population sd; the host uses it to judge whether the pad was actually still.
  double var = g_calSumSq / g_calN - mean * mean; if (var < 0) var = 0;
  logClient.printf("[cal] n=%u mean=%.2f sd=%.2f min=%u max=%u\n",
                   (unsigned)g_calN, mean, sqrt(var), (unsigned)g_calMin, (unsigned)g_calMax);
}
static void calApply(double slope, double quad, bool persist) {
  g_calSlope = slope; g_calQuad = quad;
  if (persist) {
    g_prefs.putDouble("calSlope", slope);
    g_prefs.putDouble("calQuad", quad);
    g_calFromNvs = true;
  }
  g_dw.reset();            // the estimator's history is in the OLD grams scale
  g_tared = false;         // and so is the tare
}
static void calSet(String arg) {
  arg.trim();
  const int sp = arg.indexOf(' ');
  const double slope = atof((sp < 0 ? arg : arg.substring(0, sp)).c_str());
  const double quad  = sp < 0 ? 0.0 : atof(arg.substring(sp + 1).c_str());
  // A load cell that is off by more than 2x is not a calibration, it is a typo
  // or a unit mix-up, and this value scales every weight that reaches HA and
  // the Hatch cloud. Refuse rather than silently corrupt the record.
  if (!(slope > SLOPE_DEFAULT * 0.5 && slope < SLOPE_DEFAULT * 2.0)) {
    logClient.printf("[cal] REFUSED slope=%.9f - outside 0.5x..2x of %.9f\n", slope, SLOPE_DEFAULT);
    return;
  }
  calApply(slope, quad, true);
  logClient.printf("[cal] stored slope=%.9f quad=%.6g (was %.9f) - tare reset\n",
                   slope, quad, SLOPE_DEFAULT);
  if (fabs(slope / SLOPE_DEFAULT - 1.0) > 0.10)
    logClient.println("[cal] NOTE >10% from the built-in default; check the reference masses");
}
static void calClear() {
  g_prefs.remove("calSlope"); g_prefs.remove("calQuad");
  g_calFromNvs = false;
  calApply(SLOPE_DEFAULT, 0.0, false);
  logClient.printf("[cal] cleared, back to built-in %.9f\n", SLOPE_DEFAULT);
}

static void haPub(const char *topic, const char *payload, bool retain = false) {
  if (mqtt.connected()) mqtt.publish(topic, payload, retain);
}
static void pubCounts() {
  char b[8];
  snprintf(b, sizeof(b), "%d", cntFeed);   haPub(HB "/count/feed", b, true);
  snprintf(b, sizeof(b), "%d", cntDiaper); haPub(HB "/count/diaper", b, true);
  snprintf(b, sizeof(b), "%d", cntSleep);  haPub(HB "/count/sleep", b, true);
  ui8_set_counts(cntFeed, cntDiaper, cntSleep);
}
// One event, two audiences, and they must not share a string. The MQTT payload
// is an API: Home Assistant stores it, history charts group on it, automations
// match it — so its English words are frozen. The screen is a UI and follows
// the language picker. They WERE the same string, which is why the Log tab
// answered every button press in English; translating it where it stood would
// instead have renamed every HA sensor value halfway through its own history.
// So logEvent takes both: (type, detail) for the wire, (trT, trD, trN) for the
// glass. trN is a number the detail formats in, or EV_NO_NUM for a plain word.
#define EV_NO_NUM INT32_MIN
static int g_lastEvT = -1, g_lastEvD = -1, g_lastEvN = EV_NO_NUM;
static void evText(char *out, size_t n) {   // "<type> <detail>" in the current language
  char d[32] = "";
  if (g_lastEvD >= 0) {
    if (g_lastEvN == EV_NO_NUM) snprintf(d, sizeof(d), "%s", ui8_tr(g_lastEvD));
    else                        snprintf(d, sizeof(d), ui8_tr(g_lastEvD), g_lastEvN);
  }
  snprintf(out, n, "%s %s", ui8_tr(g_lastEvT), d);
}
// Re-render "last activity" from the stored IDs. The rebuild after a language
// switch needs this: the label is new and blank, and the next event may be
// hours away.
static void uiPushLast(void) {
  if (g_lastEvT < 0) return;
  char st[64]; evText(st, sizeof(st)); ui8_set_last(st);
}
static void logEvent(const char *type, const char *detail,      // -> HA, English forever
                     int trT, int trD, int trN = EV_NO_NUM) {   // -> screen, translated
  char iso[28]; bool haveT = nowISO(iso, sizeof(iso));
  char st[48]; snprintf(st, sizeof(st), "%s %s", type, detail);
  // overall "Last activity" rollup
  char at[144]; snprintf(at, sizeof(at), "{\"type\":\"%s\",\"detail\":\"%s\",\"ts\":\"%s\"}", type, detail, haveT ? iso : "");
  haPub(HB "/log", st, true); haPub(HB "/log/attr", at, true);
  // per-type timestamped stream: sensor.hatch_grow_scale_last_<type> = event time, attrs = detail
  char topic[48]; snprintf(topic, sizeof(topic), HB "/activity/%s", type);
  if (haveT) haPub(topic, iso, true);
  char topicA[56]; snprintf(topicA, sizeof(topicA), HB "/activity/%s/attr", type);
  char attr[80]; snprintf(attr, sizeof(attr), "{\"detail\":\"%s\"}", detail);
  haPub(topicA, attr, true);
  g_lastEvT = trT; g_lastEvD = trD; g_lastEvN = trN;
  char str[64]; evText(str, sizeof(str));
  ui8_set_last(str);
  char to[96]; snprintf(to, sizeof(to), ui8_tr(UI8_S_ST_LOGGED), str); ui8_toast(to);
  L("[log] %s\n", st);                     // the dev log follows the wire, not the glass
}

// Tare is never taken at the moment of touch: pressing the glass pushes on the
// load cell. A tap only ARMS it and the settle gate in loop() latches the zero
// once the pad is quiet again. These four handlers are the UI's four states.
#define TARE_BLOCK_G  1500      // above this the only thing on the pad is the baby
#define TARE_UNDO_MS 10000      // how long "Undo zero" stays offered
static volatile bool g_tarePending = false; static uint32_t g_tarePendMs = 0;
static uint32_t g_tarePrev = 0; static bool g_tarePrevValid = false;  // for undo
static uint32_t g_tareUndoMs = 0;        // 0 = no undo window open
static int g_shownG = 0;                 // last NET weight pushed to the UI

// Every UI push below is change-guarded, because lv_label_set_text reallocates
// on every call and these run several times a second. But ui8_rebuild() throws
// away every label and builds new ones at their BUILD-TIME defaults, so after a
// rebuild the guards happily report "unchanged" and nothing is ever re-pushed:
// the status line stays on "connecting to scale...", the big number on "-- g",
// the stable tick on a dash. They must live at file scope so the rebuild
// handler can reset them. (Latent since the language picker; the Scale-layout
// picker is what made it easy to hit.)
static int  g_lastG    = INT32_MIN;      // live weight
static int  g_lastRec  = INT32_MIN;      // settled estimate
static int  g_lastGood = -1;             // stable indicator, -1 = unknown
static char g_lastSt[72] = "";           // status line
static int  g_lastTareSt = -1, g_lastTarePct = -1;   // Tare control state
static bool g_connDirty = true;          // force the More-tab connectivity line to repaint
static void uiGuardsReset(void) {
  g_lastG = INT32_MIN; g_lastRec = INT32_MIN; g_lastGood = -1; g_lastSt[0] = 0;
  g_lastTareSt = -1; g_lastTarePct = -1;
}

static void on_tare() {                        // ARM the zero; loop() takes it when settled
  if (!scaleConn) { ui8_toast(ui8_tr(UI8_S_ST_NO_SCALE)); return; }
  // The UI blocks this in BLOCKED state, but never trust one side of a two-sided
  // guard: a stale UI state must not be able to zero the scale under a baby.
  if (g_shownG > TARE_BLOCK_G) {
    char t[56]; snprintf(t, sizeof(t), ui8_tr(UI8_S_ST_TARE_BUSY), g_shownG);
    ui8_toast(t); return;
  }
  if (g_tarePending) return;                   // already armed
  g_tarePending = true; g_tarePendMs = millis();
}
static void on_tare_cancel() {                 // tapped again while settling
  if (!g_tarePending) return;
  g_tarePending = false;
  ui8_toast(ui8_tr(UI8_S_ST_TARE_ABORT));
}
static void on_tare_blocked() {                // tapped with something heavy on the pad
  char t[56]; snprintf(t, sizeof(t), ui8_tr(UI8_S_ST_TARE_BUSY), g_shownG);
  ui8_toast(t);
}
static void on_tare_undo() {                   // put the previous zero back
  if (!g_tarePrevValid) return;
  g_tare = g_tarePrev; g_tared = true;
  g_dw.reset();                                // the zero moved -> buffered samples are stale
  g_tareUndoMs = 0; g_tarePrevValid = false;
  ui8_toast(ui8_tr(UI8_S_ST_TARE_UNDONE));
  L("[tare] undo -> adc_f=%lu\n", (unsigned long)g_tare);
}
static volatile bool g_brightDirty = false; static uint32_t g_brightDirtyMs = 0;
static void on_brightness(int pct) {          // LCD brightness slider -> apply live, persist debounced
  g_brightPct = pct;
  if (g_lcdOn) applyBacklight();
  g_brightDirty = true; g_brightDirtyMs = millis();   // write to NVS once it settles (spare the flash)
}
static volatile bool g_idleDirty = false; static uint32_t g_idleDirtyMs = 0;
static void on_idle(int min) {                // screen timeout slider -> apply live, persist debounced (31 = Never)
  if (min < 1) min = 1; if (min > 31) min = 31;
  g_idleMin = min;
  lv_disp_trig_activity(NULL);               // reset the idle clock so a change doesn't instantly sleep
  g_idleDirty = true; g_idleDirtyMs = millis();
}
// Rebuilding the screen deletes every LVGL object, including the button whose
// click we are handling — so flag it and let loop() do it.
static volatile bool g_langRebuild = false;
static void on_tabs(unsigned mask) {
  g_prefs.putUInt("tabs", mask);
  g_langRebuild = true;          // same deferred rebuild: it deletes the checkbox we are in
}
static void on_layout(int layout) {           // Scale-tab arrangement picker on More
  if (layout == ui8_layout()) return;
  ui8_set_layout(layout);
  g_prefs.putInt("layout", layout);
  g_langRebuild = true;        // same deferred rebuild: it deletes the pill we are in
}
// Growth range picker. Tapped rarely and one key wide, so it goes straight to
// NVS -- no debounce, and no rebuild: the chart repaints itself in place.
static int g_grRangeNvs = UI8_GR_LIVE;        // what is actually in NVS right now
static void on_growth_range(int range) {
  if (range == g_grRangeNvs) return;          // re-tapping the selected pill writes nothing
  g_grRangeNvs = range;
  g_prefs.putInt("grrange", range);
}
static void on_lang(int lang) {
  if (lang == ui8_lang()) return;
  ui8_set_lang(lang);
  g_prefs.putInt("lang", lang);
  g_langRebuild = true;
}
// ---- Tare tab handlers ----
static void tarePush(int i) {            // reflect one item + the running total into the UI
  ui8_set_tare_item(i, g_tareG[i], g_tareUse[i]);
  ui8_set_tare_total(tareSum());
}
static void on_tare_item(int item) {     // store what is on the pad NOW as this item
  if (item < 0 || item >= UI8_NTARE) return;
  // Gate on the classic quiet-pad detector (+/-3 g held for 1.2 s), NOT on
  // DynWeigh's `ready`. A diaper is inert, so this fires almost at once — whereas
  // `ready` is about BABY weights and can never be true here: a 40 g item is below
  // DW_PRESENCE_G, so the plausibility check calls the pad "empty", `plausible`
  // stays false and `ready` with it. Gating on it made every item unweighable.
  if (!stableNow) { ui8_toast(ui8_tr(UI8_S_ST_HOLD_STILL)); return; }
  // Gross, never net — the pad holds the item alone, and subtracting the tare
  // from the thing being tared would be circular. curGrams() is the smoothed raw
  // load, which is what you want for something that is not moving.
  const int g = curGrams();
  if (g < 2 || g > 2000) {               // a baby, or nothing: refuse rather than store nonsense
    char t[80]; snprintf(t, sizeof(t), ui8_tr(UI8_S_ST_NOT_ITEM), g, tareNameTr(item));
    ui8_toast(t); return;
  }
  g_tareG[item] = g; g_tareUse[item] = true;
  g_prefs.putInt(TARE_KEY_G[item], g); g_prefs.putBool(TARE_KEY_U[item], true);
  tarePush(item); updateBand();
  char t[56]; snprintf(t, sizeof(t), ui8_tr(UI8_S_ST_ITEM_SET), tareNameTr(item), g); ui8_toast(t);
  L("[tare] %s = %d g (total %d g)\n", TARE_NAME[item], g, tareSum());
}
static void on_tare_use(int item, bool on) {
  if (item < 0 || item >= UI8_NTARE) return;
  if (on && g_tareG[item] <= 0) {        // nothing stored -> nothing to subtract
    ui8_toast(ui8_tr(UI8_S_ST_WEIGH_1ST)); ui8_set_tare_item(item, g_tareG[item], false); return;
  }
  g_tareUse[item] = on; g_prefs.putBool(TARE_KEY_U[item], on);
  tarePush(item); updateBand();
}
static void on_tare_clear(int item) {
  if (item < 0 || item >= UI8_NTARE) return;
  g_tareG[item] = -1; g_tareUse[item] = false;
  g_prefs.putInt(TARE_KEY_G[item], -1); g_prefs.putBool(TARE_KEY_U[item], false);
  tarePush(item); updateBand();
}
// Renamed on the device. The UI has already applied it; this only makes it
// survive the next boot. An empty name REMOVES the key rather than storing "",
// so an item that goes back to its built-in name costs nothing in NVS.
static void on_tare_rename(int item, const char *name) {
  if (item < 0 || item >= UI8_NTARE) return;
  if (name && *name) g_prefs.putString(TARE_KEY_N[item], name);
  else               g_prefs.remove(TARE_KEY_N[item]);
  L("[tare] item %d renamed to \"%s\"\n", item, name && *name ? name : "(default)");
}

// The number the Scale tab shows and the number Record saves MUST come out of
// the same arithmetic. They did not: the display guarded on a valid, non-empty
// estimate and clamped at zero, while on_record() subtracted the tare from
// whatever was on the pad with no guard at all. With nothing on the pad and
// diaper+clothes enabled that recorded a NEGATIVE weight -- a reading of 32 g
// minus 160 g of tare logged -128 g to the weigh-in list, Home Assistant and
// the Hatch cloud, while the screen showed "-- g". Returns net grams, or -1
// when there is nothing worth recording.
static int netRecordG(const DwResult &dw) {
  if (!dw.valid || dw.reason == DW_EMPTY) return -1;   // empty pad: no weigh-in exists
  int g = dw.grams - tareSum();                        // log the baby, not the laundry
  return g < 0 ? 0 : g;
}

// The actual save. on_record() is the button; this is what happens once the
// reading is either unremarkable or confirmed.
static void recordNow(const DwResult &dw, int grams);

static void on_record() {                 // save the settled weight to HA + Hatch cloud
  // Record what the estimator settled on, not the instantaneous reading — on an
  // active baby those differ by hundreds of grams. If it has not converged yet
  // the estimate is still far better than a snapshot, so take it and say so.
  const DwResult dw = g_dw.result();
  const int grams = netRecordG(dw);
  if (grams < 0) {                        // nothing on the pad -> nothing to save
    ui8_toast(ui8_tr(UI8_S_ST_NOTHING));
    return;
  }
  if (dw.valid && !dw.plausible && dw.reason != DW_EMPTY) {
    // ASK, do not save and apologise. This used to record the reading and
    // explain afterwards in a toast, and once that is exactly what
    // happened: 3162 g went into the log against a 5237-5872 g band, and the
    // toast was gone long before anyone looked at the Growth tab. The check
    // was already right -- it just did not stop anything. Confirming is still
    // the user's call, because sometimes the odd number is the true one.
    ui8_record_confirm(grams, g_bandLo, g_bandHi,
                       ui8_tr(dw.reason == DW_TOO_HEAVY ? UI8_S_ST_NOT_BABY : UI8_S_ST_NOT_ON));
    L("[record] %d g outside %d..%d g - asking\n", grams, g_bandLo, g_bandHi);
    return;
  }
  recordNow(dw, grams);
}

// "Record anyway" on that sheet. The reading is re-taken rather than
// remembered: the pad has had a few seconds of someone reaching for a button,
// and saving a number the scale no longer agrees with is its own bug.
static void on_record_confirmed() {
  const DwResult dw = g_dw.result();
  const int grams = netRecordG(dw);
  if (grams < 0) { ui8_toast(ui8_tr(UI8_S_ST_NOTHING)); return; }
  // Only say "anyway" if it is STILL odd. Reaching for the button takes a few
  // seconds, and a baby who has settled in the meantime now reads plausibly --
  // telling that person the baby is not fully on would be the scale arguing
  // with a measurement it has just agreed with.
  if (dw.valid && !dw.plausible && dw.reason != DW_EMPTY) {
    char t[80]; snprintf(t, sizeof(t), ui8_tr(UI8_S_ST_REC_ANYWAY),
                         ui8_tr(dw.reason == DW_TOO_HEAVY ? UI8_S_ST_NOT_BABY : UI8_S_ST_NOT_ON), grams);
    ui8_toast(t);
  }
  recordNow(dw, grams);
}

static void recordNow(const DwResult &dw, int grams) {
  if (dw.valid && !dw.ready) {
    // motionWordTr, not DynWeigh::motionWord: the latter is the wire/log word.
    char t[72]; snprintf(t, sizeof(t), ui8_tr(UI8_S_ST_REC_CONF), dw.conf_g, motionWordTr(dw.motion));
    ui8_toast(t);
  }
  char b[12]; snprintf(b, sizeof(b), "%d", grams);
  haPub(HB "/recorded", b, true);         // retained -> HA weigh-in log
  cqEnqueue(grams);                       // -> Hatch cloud, kept on flash until it lands
  // A weigh-in we trusted becomes the anchor for the plausibility band, so the
  // band follows the baby's own growth instead of a generic curve. Only settled,
  // plausible readings qualify — anchoring on a contaminated one would widen the
  // band around the very error it exists to catch.
  if (dw.valid && dw.ready && dw.plausible) {
    const time_t nowT = time(nullptr);
    if (nowT > 1700000000) {
      g_prefs.putInt("anchG", grams);          // anchor on the NET weight, so mixing
                                               // dressed and undressed weigh-ins
                                               // cannot shift the band
      g_prefs.putUInt("anchT", (uint32_t)nowT);
      updateBand();                         // re-tighten around it straight away
      L("[band] anchored on %d g\n", grams);
    }
  }
  char day[24], tm[16]; nowLocalDayTime(day, sizeof(day), tm, sizeof(tm));
  ui8_set_today(day);                     // the record is today -> resolve its header to "Today"
  wlogPush(grams, day, tm);               // persist to NVS (survives unplug/reboot)
  ui8_wlog_add(grams, day, tm);           // -> on-screen scrollable weight log (Weights tab)
  dhRefresh();                            // -> the growth record, which is what the chart reads
  wlogPublishHA();                        // -> HA retained full log (broker keeps it for reconcile)
  ui8_toast(ui8_tr(UI8_S_ST_RECORDING));
  L("[record] %d g -> HA + cloud\n", grams);
}
static void on_units(int u) {             // ui8.c formats the weight; persist the choice in NVS
  if (u < 0 || u >= UI8_NUNITS) return;
  g_units = u; g_prefs.putInt("units", u);   // infrequent -> write immediately (no debounce)
}
static void on_log(int type, int arg) {
  switch (type) {
    case UI8_FEED: {
      const char *m = arg == UI8_LEFT ? "left" : arg == UI8_RIGHT ? "right" : arg == UI8_BOTHSIDE ? "both" : "bottle";
      const int   d = arg == UI8_LEFT ? UI8_S_OPT_LEFT : arg == UI8_RIGHT ? UI8_S_OPT_RIGHT
                    : arg == UI8_BOTHSIDE ? UI8_S_OPT_BOTH : UI8_S_OPT_BOTTLE;
      cntFeed++; logEvent("feed", m, UI8_S_EV_FEED, d); pubCounts(); break;
    }
    case UI8_DIAPER: {
      const char *k = arg == UI8_WET ? "wet" : arg == UI8_DIRTY ? "dirty" : "both";
      // "both" on a diaper is wet AND dirty, not left AND right -- it needs its
      // own word, or the Chinese reads "both sides".
      const int   d = arg == UI8_WET ? UI8_S_OPT_WET : arg == UI8_DIRTY ? UI8_S_OPT_DIRTY
                                                                       : UI8_S_OPT_WET_DIRTY;
      cntDiaper++; logEvent("diaper", k, UI8_S_EV_DIAPER, d); pubCounts(); break;
    }
    case UI8_PUMP: {
      const char *s = arg == UI8_LEFT ? "left" : arg == UI8_RIGHT ? "right" : "both";
      const int   d = arg == UI8_LEFT ? UI8_S_OPT_LEFT : arg == UI8_RIGHT ? UI8_S_OPT_RIGHT
                                                                         : UI8_S_OPT_BOTH;
      logEvent("pump", s, UI8_S_EV_PUMP, d); break;
    }
    case UI8_NOTE: {
      const char *n = arg == UI8_NOTE_FUSSY ? "fussy" : arg == UI8_NOTE_HAPPY ? "happy" : arg == UI8_NOTE_MEDS ? "meds" : "temp";
      const int   d = arg == UI8_NOTE_FUSSY ? UI8_S_OPT_FUSSY : arg == UI8_NOTE_HAPPY ? UI8_S_OPT_HAPPY
                    : arg == UI8_NOTE_MEDS  ? UI8_S_OPT_MEDS  : UI8_S_OPT_TEMP;
      logEvent("note", n, UI8_S_EV_NOTE, d); break;
    }
  }
}
static void on_sleep_toggle(bool start) {
  if (start) { sleepRunning = true; sleepStart = millis(); ui8_toast(ui8_tr(UI8_S_ST_SLEEP_ON)); }
  else {
    sleepRunning = false;
    unsigned long mins = (millis() - sleepStart) / 60000UL;
    char d[24]; snprintf(d, sizeof(d), "%lu min", mins);
    cntSleep++; logEvent("sleep", d, UI8_S_EV_SLEEP, UI8_S_EV_MINUTES, (int)mins); pubCounts(); ui8_set_timer("");
  }
}
static void on_wfw(int step) {            // weigh-feed-weigh intake
  // An intake is a DIFFERENCE of two weights, so the motion error enters twice
  // and a typical feed (30-100 g) is smaller than a single kick. Both ends take
  // the settled estimate, and the two confidences add in quadrature so the log
  // carries an honest error bar instead of an authoritative-looking number.
  const DwResult dw = g_dw.result();
  const int g = dw.valid ? dw.grams : curGrams();
  const int conf = dw.valid ? dw.conf_g : 0;
  if (step == UI8_WFW_STARTED) {
    wfwStartG = g; wfwStartConf = conf; wfwActive = true;
    ui8_wfw_state(UI8_WFW_STARTED, wfwStartG);
    if (dw.valid && !dw.ready) {
      char t[72]; snprintf(t, sizeof(t), ui8_tr(UI8_S_ST_WFW_SETTLE), conf); ui8_toast(t);
    }
  } else if (step == UI8_WFW_IDLE) {          // abandoned — log nothing, keep no state
    if (wfwActive) {
      wfwActive = false; wfwStartG = 0; wfwStartConf = 0;
      ui8_wfw_state(UI8_WFW_IDLE, 0);
      ui8_toast(ui8_tr(UI8_S_ST_WFW_CANCEL));
      L("[wfw] cancelled\n");
    }
  } else if (step == UI8_WFW_DONE) {
    int intake = g - wfwStartG; if (intake < 0) intake = 0;
    int err = (int)lround(sqrt((double)wfwStartConf * wfwStartConf + (double)conf * conf));
    wfwActive = false; ui8_wfw_state(UI8_WFW_DONE, intake);
    char b[12]; snprintf(b, sizeof(b), "%d", intake); haPub(HB "/intake", b, true);
    char at[32]; snprintf(at, sizeof(at), "{\"err_g\":%d}", err); haPub(HB "/intake/attr", at, true);
    char d[32]; snprintf(d, sizeof(d), "wfw %d g", intake);
    cntFeed++; logEvent("feed", d, UI8_S_EV_FEED, UI8_S_EV_WFW, intake); pubCounts();
  }
}
static ui8_cbs_t s_cbs;

// Cloud sync, off the UI thread. It must never touch LVGL — it reports back
// through g_cloudResult and the loop raises the toast.
static void cloudTask(void *) {
  uint32_t backoff = CQ_RETRY_MIN_MS;
  for (;;) {
    // The synctest command keeps its own direct, unqueued path: it is a probe
    // that creates and deletes a fake 1234 g record, and persisting or
    // replaying that would put a number in the chart that no baby produced.
    if (g_cloudPending) {
      g_cloudPending = false;
      const int  gr  = g_cloudGrams;
      const bool del = g_cloudTestDel;
      const long id  = hatchWeightCreate(gr, 0);
      if (id && del) hatchWeightDelete(id);          // synctest: clean up after itself
      g_cloudResult = id ? (del ? CLOUD_OK_TEST : CLOUD_OK) : CLOUD_FAIL;
      continue;
    }
    const bool due = g_cqKick || (int32_t)(millis() - g_cqNextMs) >= 0;
    if (!g_ncq || !due || WiFi.status() != WL_CONNECTED) {
      vTaskDelay(pdMS_TO_TICKS(250));
      continue;
    }
    g_cqKick = false;
    // Copy the front out under the lock. The POST takes seconds and must NOT
    // hold it: the loop thread records weigh-ins through the same mutex, and
    // blocking that is a frozen screen with a baby on the pad.
    CQRec r; bool have = false;
    if (xSemaphoreTake(s_cqMux, pdMS_TO_TICKS(500)) == pdTRUE) {
      if (g_ncq) { r = g_cq[0]; have = true; }
      xSemaphoreGive(s_cqMux);
    }
    if (!have) { vTaskDelay(pdMS_TO_TICKS(250)); continue; }

    const long id = hatchWeightCreate(r.grams, r.ts);
    if (id) {
      if (xSemaphoreTake(s_cqMux, pdMS_TO_TICKS(500)) == pdTRUE) {
        // Drop by identity, not blindly by position: a weigh-in taken while
        // this POST was in flight was appended at the BACK, so the front
        // should still be the record just synced -- but verify rather than
        // assume, because the cost of being wrong is dropping a weigh-in that
        // was never sent.
        if (g_ncq && g_cq[0].ts == r.ts && g_cq[0].grams == r.grams) {
          cq_drop_front(g_cq, &g_ncq);
          cqSave();
        }
        xSemaphoreGive(s_cqMux);
      }
      backoff    = CQ_RETRY_MIN_MS;
      g_cqNextMs = millis();                         // straight on to the next one
      L("[cloudq] %d g synced; %d still owed\n", (int)r.grams, g_ncq);
      if (g_cqToast) { g_cqToast = false; g_cloudResult = CLOUD_OK; }
    } else {
      g_cqNextMs = millis() + backoff;
      L("[cloudq] %d g still owed (%s); %d in the queue, retry in %lus\n",
        (int)r.grams, g_cloudLast, g_ncq, (unsigned long)(backoff / 1000));
      backoff = backoff < CQ_RETRY_MAX_MS / 2 ? backoff * 2 : CQ_RETRY_MAX_MS;
      // Not CLOUD_FAIL: nothing was lost. It is on flash and it will go.
      if (g_cqToast) { g_cqToast = false; g_cloudResult = CLOUD_QUEUED; }
    }
  }
}

// ---------- live weight over WiFi (phone opens http://<esp-ip>/) ----------
static const char LIVE_HTML[] = R"HTML(<!doctype html><html><head><meta charset=utf-8><meta name=viewport content="width=device-width,initial-scale=1"><title>Hatch Grow - live</title><link rel=icon href="data:image/svg+xml;base64,PHN2ZyB4bWxucz0iaHR0cDovL3d3dy53My5vcmcvMjAwMC9zdmciIHZpZXdCb3g9IjAgMCAzMiAzMiI+PHBhdGggZD0iTTE2IDEuOGMtMy42IDAtNS4yIDQuMi01IDguOC4yIDIuNi01LjIgNS4yLTUuMiAxMC40IDAgNS42IDQuNiA5LjYgMTAuMiA5LjZzMTAuMi00IDEwLjItOS42YzAtNS4yLTUuNC03LjgtNS4yLTEwLjQuMi00LjYtMS40LTguOC01LTguOHoiIGZpbGw9IiMzMTYxMWYiLz48cGF0aCBkPSJNMTYgNS4xYy0yIDAtMi45IDIuOS0yLjggNiAuMTUgMy4yLTQuNiA1LjMtNC42IDkuNCAwIDQuMiAzLjQgNy4xIDcuNCA3LjFzNy40LTIuOSA3LjQtNy4xYzAtNC4xLTQuNzUtNi4yLTQuNi05LjQuMS0zLjEtLjgtNi0yLjgtNnoiIGZpbGw9IiNkM2U1N2MiLz48ZWxsaXBzZSBjeD0iMTYiIGN5PSIyMC43IiByeD0iNC4xIiByeT0iNC40IiBmaWxsPSIjOGQ1YTJiIi8+PGVsbGlwc2UgY3g9IjE0LjciIGN5PSIxOS4zIiByeD0iMS4zIiByeT0iMS41IiBmaWxsPSIjYTg3MDNjIi8+PC9zdmc+"><style>html,body{margin:0;height:100%}body{background:#0f1b1a;color:#fff;font-family:system-ui,-apple-system,sans-serif;display:flex;flex-direction:column;align-items:center;justify-content:center}#w{font-size:28vw;font-weight:800;line-height:1;color:#00c8b4}#u{font-size:7vw;color:#8fe;opacity:.6;margin-top:1vh}#s{margin-top:3vh;font-size:3.5vw;color:#6b7c78;letter-spacing:.15em;text-transform:uppercase}</style></head><body><div id=w>--</div><div id=u>grams</div><div id=s>connecting</div><script>const W=document.getElementById('w'),S=document.getElementById('s');async function t(){try{const r=await fetch('/w',{cache:'no-store'});W.textContent=await r.text();S.textContent='live';}catch(e){S.textContent='no link';}}setInterval(t,150);t();</script></body></html>)HTML";
#ifndef HIL_OFF
// ---- HIL endpoints: one query-string parser, one constant-ish key check ----
static long qparam(const String &line, const char *key, long dflt) {
  int i = line.indexOf(String("?") + key + "=");
  int skip = (int)strlen(key) + 2;
  if (i < 0) { i = line.indexOf(String("&") + key + "="); }
  if (i < 0) return dflt;
  return line.substring(i + skip).toInt();
}
static bool hilAuth(const String &line) {
  if (!HIL_KEY[0]) return false;              // no key configured -> feature off
  const int i = line.indexOf("k=" HIL_KEY);
  if (i < 0) return false;
  const char after = line.charAt(i + 2 + (int)strlen(HIL_KEY));
  return after == '&' || after == ' ' || after == '\0';
}
// A gesture is not idempotent and this link is not reliable. Modem sleep is
// on permanently for BLE coexistence, so a LAN round trip here is 170 ms and
// a reply can go missing after the request has already been acted on. The
// host retries -- and the retry used to play the gesture a second time: one
// Close that shut the keyboard and then the form underneath it, and the test
// above it reported "no sheet" as if the UI had failed. Every gesture now
// carries a sequence number, and a repeat of the one just played is
// acknowledged without being played again. seq=0 keeps the old behaviour for
// a caller that wants a raw replay (curl by hand, mostly).
static uint32_t g_hilSeq = 0;
static bool hilDup(const String &line) {
  const long s = qparam(line, "seq", 0);
  if (s <= 0) return false;
  if ((uint32_t)s == g_hilSeq) return true;
  g_hilSeq = (uint32_t)s;
  return false;
}
static void httpText(WiFiClient &c, int code, const char *msg) {
  c.printf("HTTP/1.1 %d %s\r\nContent-Type: text/plain\r\nContent-Length: %u\r\n"
           "Connection: close\r\n\r\n%s", code, code == 200 ? "OK" : "Error",
           (unsigned)strlen(msg), msg);
}
#endif

static void serviceHttp() {
  WiFiClient c = httpServer.available();
  if (!c) return;
  String line; uint32_t t0 = millis();
  while (c.connected() && millis() - t0 < 100) {          // read just the request line
    if (!c.available()) continue;
    char ch = c.read();
    if (ch == '\n') break;
    // 200, not 96: a HIL swipe is "GET /hil/swipe?ms=400&x1=120&y1=240&x2=120
    // &y2=150&k=<key> HTTP/1.1", which is already ~85 characters before the
    // key gets long. Truncating the line silently drops k= and the request
    // comes back 403 for no visible reason.
    if (ch != '\r' && line.length() < 200) line += ch;
  }
#ifndef HIL_OFF
  if (line.startsWith("GET /hil/")) {
    if (!hilAuth(line)) { httpText(c, 403, "no"); }
    else if (line.startsWith("GET /hil/shot")) {
      // The canvas framebuffer verbatim: 320x480 native, rotation 1, so the
      // logical pixel (x, y) of the 480x320 screen is at fb[x * 320 + 319 - y].
      // Un-rotating is the host's job -- this is a test path and it must not
      // spend the panel's time reformatting pixels.
      const size_t n = 320u * 480u * 2u;
      const uint8_t *fb = (const uint8_t *)gfx->getFramebuffer();
      // Copy first, send second. 307 KB over WiFi takes seconds -- tens of
      // them when the radio is in power save -- and sending straight out of
      // the live framebuffer meant loop() could not run for all of it: the
      // panel froze solid for the length of every capture, on a device whose
      // whole job is to be looked at. A memcpy out of PSRAM costs about ten
      // milliseconds and buys both a coherent frame AND a panel that keeps
      // drawing while the bytes go out. The buffer is kept: 307 KB of 8 MB,
      // against malloc churn on every shot.
      static uint8_t *snap = NULL;
      if (!snap) snap = (uint8_t *)ps_malloc(n);
      if (snap && fb) memcpy(snap, fb, n);
      const uint8_t *src = snap ? snap : fb;
      size_t len_out = n;
      bool rle = false;

      // Run-length code it unless ?raw=1. This UI is flat colour, and even in
      // the framebuffer's own column order -- which runs DOWN the screen, so
      // every run crosses the horizontal bands rather than following them --
      // it comes out 5 to 8 times smaller. That is the difference between a
      // capture that works on a marginal link and one that times out: on a
      // bad afternoon this panel's 307 KB raw frame took over a minute.
      // Format: a stream of 4-byte records, uint16 count then uint16 pixel,
      // both little-endian.
      static uint8_t *comp = NULL;
      if (!qparam(line, "raw", 0) && snap) {
        if (!comp) comp = (uint8_t *)ps_malloc(n);
        if (comp) {
          const uint16_t *px = (const uint16_t *)snap;
          const size_t npx = n / 2;
          size_t o = 0, i = 0;
          while (i < npx && o + 4 <= n) {
            const uint16_t v = px[i];
            size_t run = 1;
            while (i + run < npx && px[i + run] == v && run < 65535) run++;
            comp[o++] = (uint8_t)(run & 0xFF); comp[o++] = (uint8_t)(run >> 8);
            comp[o++] = (uint8_t)(v & 0xFF);   comp[o++] = (uint8_t)(v >> 8);
            i += run;
          }
          if (i >= npx) { src = comp; len_out = o; rle = true; }   // else: fall back to raw
        }
      }

      c.setNoDelay(true);     // 75 chunks, each waiting on a delayed ACK, is minutes
      c.printf("HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n"
               "X-Hil-Fb: 320x480 rot1 rgb565le%s\r\nContent-Length: %u\r\n"
               "Connection: close\r\n\r\n", rle ? " rle" : "", (unsigned)len_out);
      // write() returns short when the send window fills, so this pushes until
      // the chunk is gone rather than treating a partial write as an error --
      // the first version bailed on the sixth chunk and handed the host a
      // truncated frame.
      const uint32_t deadline = millis() + 20000;
      for (size_t off = 0; src && off < len_out; ) {
        const size_t len = (len_out - off) < 4096 ? (len_out - off) : 4096;
        const size_t w = c.write(src + off, len);
        if (w) off += w;
        if (!c.connected() || (int32_t)(millis() - deadline) > 0) {
          L("[hil] shot gave up at %u/%u\n", (unsigned)off, (unsigned)len_out);
          break;
        }
        if (snap) lv_timer_handler();   // safe: serviceHttp() runs from loop(),
        else      delay(1);             // not from inside the handler
        esp_task_wdt_reset();
      }
      L("[hil] shot %u bytes%s\n", (unsigned)len_out, rle ? " (rle)" : " (raw)");
    } else if (line.startsWith("GET /hil/tap")) {
      const long x = qparam(line, "x", -1), y = qparam(line, "y", -1);
      long ms = qparam(line, "ms", 140);
      if (x < 0 || x >= SCR_W || y < 0 || y >= SCR_H) { httpText(c, 400, "xy"); }
      else {
        if (ms < 60) ms = 60; if (ms > 3000) ms = 3000;   // 60 = two indev reads
        const char *busy = qparam(line, "force", 0) ? NULL : hilBusy();
        if (busy) { char rb[32]; snprintf(rb, sizeof(rb), "busy=%s", busy);
                    httpText(c, 409, rb); L("[hil] tap %ld,%ld refused (%s)\n", x, y, busy); }
        else if (hilDup(line)) { httpText(c, 200, "dup"); L("[hil] tap %ld,%ld dup\n", x, y); }
        else {
          HilPt p = {(int16_t)x, (int16_t)y, (uint16_t)ms};
          hilQueue(&p, 1);
          httpText(c, 200, "ok");
          L("[hil] tap %ld,%ld %ldms\n", x, y, ms);
        }
      }
    } else if (line.startsWith("GET /hil/swipe")) {
      const long x1 = qparam(line, "x1", -1), y1 = qparam(line, "y1", -1);
      const long x2 = qparam(line, "x2", -1), y2 = qparam(line, "y2", -1);
      long ms = qparam(line, "ms", 400);
      if (x1 < 0 || x1 >= SCR_W || y1 < 0 || y1 >= SCR_H ||
          x2 < 0 || x2 >= SCR_W || y2 < 0 || y2 >= SCR_H) { httpText(c, 400, "xy"); }
      else {
        if (ms < 120) ms = 120; if (ms > 5000) ms = 5000;
        const char *busy = qparam(line, "force", 0) ? NULL : hilBusy();
        if (busy) { char rb[32]; snprintf(rb, sizeof(rb), "busy=%s", busy);
                    httpText(c, 409, rb); L("[hil] swipe refused (%s)\n", busy); }
        else if (hilDup(line)) { httpText(c, 200, "dup"); L("[hil] swipe dup\n"); }
        else {
          const int N = 16;
          HilPt pts[16];
          // The first point is held longer than the rest: LVGL has to see the
          // press land before the movement starts, or the gesture reads as a
          // teleport and the scroll never begins.
          const uint16_t step = (uint16_t)(ms / N);
          for (int i = 0; i < N; i++) {
            pts[i].x  = (int16_t)(x1 + (x2 - x1) * i / (N - 1));
            pts[i].y  = (int16_t)(y1 + (y2 - y1) * i / (N - 1));
            pts[i].ms = (i == 0 || i == N - 1) ? (uint16_t)(step + 60) : step;
          }
          hilQueue(pts, N);
          httpText(c, 200, "ok");
          L("[hil] swipe %ld,%ld -> %ld,%ld %ldms\n", x1, y1, x2, y2, ms);
        }
      }
    } else if (line.startsWith("GET /hil/stat")) {
      char b[192];
      const char *busy = hilBusy();
      snprintf(b, sizeof(b),
               "seq=%lu gest=%lu played=%lu g=%d touch=%lu touchage=%lu "
               "idle=%lu lcd=%d heap=%lu busy=%s",
               (unsigned long)g_hilSeq, (unsigned long)g_hilGest,
               (unsigned long)g_hilPlayed, curGrams(), (unsigned long)g_realTouchN,
               (unsigned long)(g_realTouchN ? millis() - g_realTouchAt : 0),
               (unsigned long)lv_disp_get_inactive_time(NULL),
               (int)g_lcdOn, (unsigned long)ESP.getFreeHeap(), busy ? busy : "no");
      httpText(c, 200, b);
    } else if (line.startsWith("GET /hil/trace")) {
      g_hilTrace = qparam(line, "on", 0) != 0;
      httpText(c, 200, g_hilTrace ? "trace on" : "trace off");
      L("[t] trace %s\n", g_hilTrace ? "on" : "off");
    } else {
      httpText(c, 404, "?");
    }
  } else
#endif
  if (line.startsWith("GET /w")) {                          // live weight value
    int g = curGrams(); if (g < 0) g = 0;
    char b[16]; int n = snprintf(b, sizeof(b), "%d", g);
    c.printf("HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nCache-Control: no-store\r\n"
             "Access-Control-Allow-Origin: *\r\nContent-Length: %d\r\nConnection: close\r\n\r\n%s", n, b);
  } else {                                                  // the page
    c.printf("HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
             "Content-Length: %u\r\nConnection: close\r\n\r\n", (unsigned)(sizeof(LIVE_HTML) - 1));
    c.print(LIVE_HTML);
  }
  c.flush(); c.stop();
}

// How long the boot mark stays up once it is lit. Measured from the moment the
// backlight comes on, and almost always already elapsed by the end of setup().
#define SPLASH_MIN_MS 1200
// ...and how long the READY state (ring closed, every row ticked, the pulse
// running) is held before the hand-over. WiFi alone usually eats the whole
// SPLASH_MIN_MS, and without this the splash would vanish on the very frame
// it finished. Bounded, like every other wait on this path.
#define SPLASH_READY_MS 700
// LVGL time after each milestone. The refresh timer runs every 30 ms, so this
// is two or three frames: enough for the ticked row to reach the panel and
// the ring to ease most of the way before the next blocking step (WiFi, BLE)
// freezes LVGL again. Nothing else runs LVGL between here and the final wait.
#define SPLASH_STEP_MS 90
static uint32_t g_splashMs = 0;
static void splashPump() {   // bounded, like every other wait on this path
  for (uint32_t t0 = millis(); millis() - t0 < SPLASH_STEP_MS; ) { lv_timer_handler(); delay(5); }
}
static void splashStep(int step) { ui8_splash_step(step); splashPump(); }

// ---------- scale picker: the UI side (LVGL thread) ----------
static void on_scan_open(void) {
  // "Scan again" lands here too, and the sheet already being up is what tells
  // the two apart: a deliberate rescan always scans, because the whole point
  // of that button is to go looking for a DIFFERENT scale.
  const bool again = ui8_scan_is_open();
  ui8_scan_open(g_cfg.scaleMac);
  ui8_scan_clear();
  // A connected peripheral stops advertising, so scanning for the scale we are
  // already talking to finds nothing -- and the sheet then said "no scales
  // found - is it awake?" about the very scale whose weight is on the screen
  // behind it. Correct, and unreadable. Say what is true and let the button do
  // the scan for whoever actually wants to swap units.
  if (!again && scaleConn) { ui8_scan_status(ui8_tr(UI8_S_SC_LINKED)); return; }
  ui8_scan_status(ui8_tr(UI8_S_SC_SCANNING));
  g_scanReq = true;                       // bleTask picks this up within 400 ms
}
static void on_scan_close(void) { g_scanReq = false; }
static void on_scan_pick(const char *mac) {
  if (!mac || !mac[0]) return;
  snprintf(g_scanPickMac, sizeof(g_scanPickMac), "%s", mac);   // loop() stores and restarts
}

// ---------- Wi-Fi, broker and baby: the UI side (LVGL thread) ----------
// These run on the loop task -- ui8's callbacks are dispatched from inside
// lv_timer_handler() -- but none of them does the work here. An AP scan takes
// seconds, an mDNS query blocks for three, and a commit ends in ESP.restart().
// None of that belongs inside an LVGL event dispatch, so each sets a flag and
// loop() acts on it, exactly as the scale picker already does.
static volatile bool    g_wscanOn   = false;   // an async AP scan is in flight
static uint32_t         g_wscanAt   = 0;       // ...since when, so it cannot stick
// The last scan's results, kept after the sheet closes. An AP scan takes a
// couple of seconds and the panel used to spend them showing an empty list
// with "scanning..." on it -- every time, including when you had just looked.
// Opening the picker now paints this immediately and refreshes underneath, so
// the common case (your own network, which was in the list last time too) is
// one tap with no wait. Filled even when no sheet is open, which is what makes
// the NEXT open instant.
struct ApRow { char ssid[33]; int16_t rssi; bool sec; };
static ApRow  g_apc[UI8_WIFI_MAX];
static uint8_t g_apcN = 0;
static volatile bool    g_mdnsReq   = false;   // UI asked to browse _mqtt._tcp
static volatile uint8_t g_cfgCommit = 0;       // 1 = Wi-Fi, 2 = broker
static char g_newSsid[33] = "", g_newWpa[64] = "";
static char g_newHost[64] = "", g_newMqUser[33] = "", g_newMqPass[65] = "";
static int  g_newPort = 1883;

// A rescan that failed or never landed. Whatever is on screen stays on screen;
// only the caption has to stop claiming a scan is still running.
static void wifiScanGaveUp(void) {
  if (!ui8_wifi_is_open()) return;
  char b[48];
  if (g_apcN) snprintf(b, sizeof(b), ui8_tr(UI8_S_SC_FOUND), (int)g_apcN);
  else        snprintf(b, sizeof(b), "%s", ui8_tr(UI8_S_WF_NONE));
  ui8_wifi_status(b);
}
static void wifiPaintCache(void) {
  ui8_wifi_clear();
  for (uint8_t i = 0; i < g_apcN; i++)
    ui8_wifi_add(g_apc[i].ssid, g_apc[i].rssi, g_apc[i].sec);
  char b[64];
  if (g_apcN) snprintf(b, sizeof(b), ui8_tr(UI8_S_WF_AGAIN), (int)g_apcN);
  else        snprintf(b, sizeof(b), "%s", ui8_tr(UI8_S_SC_SCANNING));
  ui8_wifi_status(b);
}
static void on_wifi_open(void) {
  // Show what we already know, then refresh under it. A stale row is worth
  // more than an empty list: it is almost always still there, and if it is
  // not, the scan landing in a second or two replaces it.
  wifiPaintCache();
  // "Scan again" sits next to Close. A mistap used to stack a second scan on
  // top of a running one, which the driver answers by returning nothing. The
  // repaint above still happened, so a reopen mid-scan is not a blank sheet.
  if (g_wscanOn) return;
  WiFi.scanDelete();
  // Async. A blocking scan is 2-4 s with LVGL frozen -- the sheet would not
  // even have painted "scanning..." before it started.
  // show_hidden off: the collector below drops hidden networks anyway -- you
  // cannot pick one from a list -- so asking for them was time off-channel
  // spent on rows that get thrown away.
  WiFi.scanNetworks(true, false);
  g_wscanOn = true;
  g_wscanAt = millis();
}
// No on_wifi_close: there is nothing to cancel. An async scan cannot be
// stopped, so loop() checks whether the sheet is still up and drops the
// results if it is not.
static void on_wifi_save(const char *ssid, const char *pass) {
  if (!ssid || !ssid[0]) return;
  snprintf(g_newSsid, sizeof(g_newSsid), "%s", ssid);
  snprintf(g_newWpa,  sizeof(g_newWpa),  "%s", pass ? pass : "");
  g_cfgCommit = 1;
}
static void on_mqtt_find(void) { g_mdnsReq = true; }
static void on_mqtt_save(const char *host, int port, const char *user, const char *pass) {
  if (!host || !host[0]) return;
  snprintf(g_newHost,   sizeof(g_newHost),   "%s", host);
  snprintf(g_newMqUser, sizeof(g_newMqUser), "%s", user ? user : "");
  snprintf(g_newMqPass, sizeof(g_newMqPass), "%s", pass ? pass : "");
  g_newPort = (port > 0 && port < 65536) ? port : 1883;
  g_cfgCommit = 2;
}
// The only setting on these sheets that does NOT need a restart: the
// plausibility band is recomputed from g_cfg on the next pass, and nothing
// else reads the birth weight or date.
static void on_baby_save(int grams, int y, int m, int d) {
  if (grams < 0) grams = 0;
  cfgSetInt(g_prefs, "babyBirthG",   grams);
  cfgSetInt(g_prefs, "babyBirthY",   y);
  cfgSetInt(g_prefs, "babyBirthMon", m);
  cfgSetInt(g_prefs, "babyBirthDay", d);
  g_cfg.babyBirthG   = grams; g_cfg.babyBirthY   = y;
  g_cfg.babyBirthMon = m;     g_cfg.babyBirthDay = d;
  updateBand();
  L("[cfg] baby %d g, born %04d-%02d-%02d\n", grams, y, m, d);
  ui8_toast(ui8_tr(UI8_S_SET_SAVED));
}

void setup() {
  Serial.begin(115200); delay(200);
  Serial.println("\n=== Hatch Grow app v8 (LVGL8 + NimBLE 1.x) ===");
  g_prefs.begin("hatch", false);                       // NVS: restore persisted settings
  cfgLoad(g_prefs);                                    // household config; absent keys -> the built-in defaults
  // The NVS partition is 20 KB and now holds three different things: the UI
  // preferences, the weigh-in log blob, and the household config. Print the
  // budget at boot rather than discovering it is full the day a write of the
  // baby's weight silently fails.
  { nvs_stats_t st;
    if (nvs_get_stats(nullptr, &st) == ESP_OK)
      L("[nvs] %u/%u entries used, %u free\n",
        (unsigned)st.used_entries, (unsigned)st.total_entries, (unsigned)st.free_entries); }
  g_brightPct = g_prefs.getInt("bright", 100);
  g_idleMin   = g_prefs.getInt("idlemin", 1);
  if (g_idleMin < 1) g_idleMin = 1; if (g_idleMin > 31) g_idleMin = 31;
  // Calibration before anything reads a weight. Absent keys -> the built-in
  // default, i.e. an uncalibrated device is bit-for-bit unchanged.
  g_calSlope = g_prefs.getDouble("calSlope", SLOPE_DEFAULT);
  g_calQuad  = g_prefs.getDouble("calQuad", 0.0);
  g_calFromNvs = (g_calSlope != SLOPE_DEFAULT) || (g_calQuad != 0.0);
  if (!(g_calSlope > SLOPE_DEFAULT * 0.5 && g_calSlope < SLOPE_DEFAULT * 2.0)) {
    g_calSlope = SLOPE_DEFAULT; g_calQuad = 0.0; g_calFromNvs = false;   // corrupt NVS
  }
  L("[cal] slope=%.9f quad=%.6g (%s)\n", g_calSlope, g_calQuad,
    g_calFromNvs ? "calibrated" : "built-in default, NOT calibrated");
  crashReport();                                       // why did we restart, and what died
  ui8_set_tabs(g_prefs.getUInt("tabs", UI8_TABS_ALL));  // before ui8_build: tabs are built once
  // Rail is the default: picked after using both on the real panel, one-handed,
  // with a baby on the pad. Checklist stays selectable on More.
  ui8_set_layout(g_prefs.getInt("layout", UI8_LAYOUT_RAIL));  // likewise: the Scale tab
                                                       // is laid out once, at build time
  // Restore the Growth range before ui8_build: build_growth() renders itself
  // once at the end, so setting it here opens the tab on the range last
  // looked at instead of flashing Live first.
  g_grRangeNvs = g_prefs.getInt("grrange", UI8_GR_LIVE);
  if (g_grRangeNvs < 0 || g_grRangeNvs >= UI8_NGROWTH) g_grRangeNvs = UI8_GR_LIVE;
  ui8_growth_range(g_grRangeNvs);
  ui8_set_lang(g_prefs.getInt("lang", UI8_LANG_EN));   // before ui8_build: strings and
                                                       // fonts are chosen at build time
  g_units     = g_prefs.getInt("units", UI8_G);
  if (g_units < 0 || g_units >= UI8_NUNITS) g_units = UI8_G;
  // Backlight DARK until there is a frame worth lighting. The panel powers up
  // with garbage in its GRAM and this used to switch the lamp on BEFORE
  // gfx->begin(), so every boot opened on a screenful of noise. Only the
  // timing of the lamp changes here -- nothing in the Arduino_GFX graph.
  ledcSetup(BL_CH, 5000, 8); ledcAttachPin(BL_PIN, BL_CH);
  g_lcdOn = false; applyBacklight();
  gfx->begin(); gfx->setRotation(1); gfx->fillScreen(BLACK);
  Wire.begin(TP_SDA, TP_SCL, 400000);

  s_logMux = xSemaphoreCreateMutex();   // before any task that logs is started
  s_cqMux  = xSemaphoreCreateMutex();   // before cloudTask or any record can touch the queue
  lv_init();
  // Draw buffer: 80 rows in PSRAM, exactly as it has always shipped. Moving it
  // to internal RAM was tried while chasing UI lag and measured NO improvement
  // (the cost was Arduino_Canvas pushing the whole frame, not this buffer's
  // location), while costing 30 KB of the internal RAM that the TLS handshake
  // needs contiguously — largest free block at handshake time fell 126,964 ->
  // 47,092. Unjustified risk on production hardware; left where it was.
  static const uint32_t BUFPX = SCR_W * 80;
  static lv_color_t *buf = (lv_color_t *)heap_caps_malloc(BUFPX * sizeof(lv_color_t), MALLOC_CAP_SPIRAM);
  lv_disp_draw_buf_init(&draw_buf, buf, NULL, BUFPX);
  static lv_disp_drv_t ddrv; lv_disp_drv_init(&ddrv);
  ddrv.hor_res = SCR_W; ddrv.ver_res = SCR_H; ddrv.flush_cb = flush_cb; ddrv.draw_buf = &draw_buf;
  lv_disp_drv_register(&ddrv);
  static lv_indev_drv_t idrv; lv_indev_drv_init(&idrv);
  idrv.type = LV_INDEV_TYPE_POINTER; idrv.read_cb = touch_read;
  lv_indev_drv_register(&idrv);

  // Splash first, lamp second: the first thing the panel ever shows is the
  // mark. The pump is BOUNDED and the backlight call is unconditional -- if
  // LVGL somehow drew nothing, the light still comes up and the screen is
  // never left dark. A dark screen reads as a dead device.
  ui8_splash("build " __DATE__);
  for (uint32_t t0 = millis(); millis() - t0 < 250; ) { lv_timer_handler(); delay(5); }
  g_splashMs = millis();
  g_lcdOn = true; applyBacklight();

  s_cbs.on_scan_open = on_scan_open; s_cbs.on_scan_pick = on_scan_pick;
  s_cbs.on_scan_close = on_scan_close;
  s_cbs.on_wifi_open = on_wifi_open; s_cbs.on_wifi_save = on_wifi_save;
  s_cbs.on_mqtt_find = on_mqtt_find; s_cbs.on_mqtt_save = on_mqtt_save;
  s_cbs.on_baby_save = on_baby_save;
  s_cbs.on_tare = on_tare; s_cbs.on_record = on_record; s_cbs.on_units = on_units;
  s_cbs.on_record_confirmed = on_record_confirmed;
  s_cbs.on_wfw = on_wfw; s_cbs.on_log = on_log; s_cbs.on_sleep_toggle = on_sleep_toggle;
  s_cbs.on_brightness = on_brightness; s_cbs.on_idle = on_idle;
  s_cbs.on_tare_item = on_tare_item; s_cbs.on_tare_use = on_tare_use; s_cbs.on_tare_clear = on_tare_clear;
  s_cbs.on_tare_rename = on_tare_rename;
  s_cbs.on_lang = on_lang; s_cbs.on_tabs = on_tabs; s_cbs.on_layout = on_layout;
  s_cbs.on_growth_range = on_growth_range;
  s_cbs.on_tare_cancel = on_tare_cancel; s_cbs.on_tare_undo = on_tare_undo;
  s_cbs.on_tare_blocked = on_tare_blocked;
  ui8_build(&s_cbs);
  splashStep(UI8_BOOT_SETTINGS);
  ui8_set_scale_mac(g_cfg.scaleMac);                   // the paired address, shown on More
  ui8_set_wifi_ssid(g_cfg.wifiSsid);                   // ...and the rest of the setup rows
  ui8_set_mqtt(g_cfg.mqttHost, g_cfg.mqttPort, g_cfg.mqttUser, g_cfg.mqttPass);
  ui8_set_baby(g_cfg.babyBirthG, g_cfg.babyBirthY, g_cfg.babyBirthMon, g_cfg.babyBirthDay);
  ui8_set_brightness(g_brightPct);                     // show the persisted brightness on the slider
  ui8_set_idle(g_idleMin);                             // show the persisted screen timeout on the slider (31=Never)
  ui8_set_units(g_units);                              // restore the persisted display unit
  for (int i = 0; i < UI8_NTARE; i++) {                // restore the tare items from NVS
    g_tareG[i]   = g_prefs.getInt(TARE_KEY_G[i], -1);
    g_tareUse[i] = g_prefs.getBool(TARE_KEY_U[i], false) && g_tareG[i] > 0;
    // The name BEFORE the weight: ui8_set_tare_name() repaints the item, and
    // doing it the other way round shows the built-in name for a frame.
    char nm[UI8_NAME_MAX + 1] = "";   // getString leaves it untouched when the key is absent
    g_prefs.getString(TARE_KEY_N[i], nm, sizeof(nm));
    ui8_set_tare_name(i, nm);
    ui8_set_tare_item(i, g_tareG[i], g_tareUse[i]);
  }
  ui8_set_tare_total(tareSum());
  splashStep(UI8_BOOT_LOG);
  wlogLoad();                                          // restore the recorded-weight log from NVS
  cqLoad();                                            // ...and the weigh-ins the cloud is still owed
  for (int i = g_nwrec - 1; i >= 0; i--)               // replay oldest->newest (ui8_wlog_add prepends)
    ui8_wlog_add(g_wrec[i].grams, g_wrec[i].day, g_wrec[i].tm);
  dhLoad();                                            // ...and the growth record behind it
  dhRefresh();                                         // self-heals and seeds from the log
  splashStep(UI8_BOOT_WIFI);

  // OTA reliability: during a flash, quiet BLE (free the scale link + stop advertising) so the
  // WiFi/BLE-coexistence radio isn't fighting the transfer, and pin the screen/WiFi up so the
  // idle power-saver can't drop the connection mid-flash. A failed flash reboots to a clean state.
  ArduinoOTA.onStart([]() {
    g_otaActive = true;
    // Unsubscribe the loop from the watchdog for the duration. A flash blocks
    // the loop in chunks and the finalise/verify step has no progress callback
    // to feed it, so the watchdog fired at the end of an upload — which both
    // looked like a crash and, worse, incremented the crash counter on every
    // single OTA, making the counter useless. A stall here is safe anyway: the
    // half-written image is on the inactive partition and the old one boots.
    esp_task_wdt_delete(NULL);
    if (cli && scaleConn) cli->disconnect();
    NimBLEDevice::stopAdvertising();
    g_lcdOn = true; applyBacklight(); lv_disp_trig_activity(NULL);
    L("[ota] start -> BLE quiet, screen+WiFi pinned\n");
  });
  ArduinoOTA.onProgress([](unsigned p, unsigned total) {
    esp_task_wdt_reset();            // flashing blocks the loop; a stalled OTA still reboots
    static int last = -1; int pc = total ? (int)((uint64_t)p * 100 / total) : 0;
    if (pc / 10 != last / 10) { last = pc; L("[ota] %d%%\n", pc); }
  });
  ArduinoOTA.onEnd([]() { L("[ota] done -> rebooting\n"); });
  ArduinoOTA.onError([](ota_error_t e) {
    esp_task_wdt_add(NULL);                    // back under the watchdog if we survive
    L("[ota] error %u -> restart\n", (unsigned)e); delay(300); ESP.restart();
  });

  wifiOtaSetup();
  splashStep(UI8_BOOT_BLE);
  // setServer KEEPS the pointer rather than copying it, so the hostname must
  // outlive this call -- g_cfg is static, which is the point of the struct.
  mqtt.setServer(g_cfg.mqttHost, (uint16_t)g_cfg.mqttPort); mqtt.setBufferSize(3072);
  mqtt.setSocketTimeout(2);     // seconds; the default 15 is 15 s of frozen UI per attempt  // -> Home Assistant (fits the retained weight-log blob)
  mqtt.setCallback(onMqttMsg);                                     // receive the retained weight-log for reconcile
  NimBLEDevice::init("Hatch Baby Grow");
  NimBLEDevice::setPower(ESP_PWR_LVL_P9);
  NimBLEDevice::setMTU(247);
  buildServerStructure();
  xTaskCreatePinnedToCore(bleTask, "ble", 8192, nullptr, 1, nullptr, 0);
  // Cloud sync gets its own task for the same reason BLE does: a TLS handshake
  // is seconds of blocking, and on the loop thread those are seconds in which
  // LVGL does not run, touch is not read, and OTA does not answer. A weigh-in
  // on a weak link froze the screen for up to three handshakes in a row.
  // 10 KB of stack: mbedTLS is the deepest thing it calls.
  xTaskCreatePinnedToCore(cloudTask, "cloud", 10240, nullptr, 1, nullptr, 0);
  // Ready: close the ring, then hold the mark for a beat and uncover a UI that
  // is already populated rather than one visibly assembling itself.
  // Everything above ran behind it, so the first clause usually waits for
  // nothing at all; the second gives the pulse its moment.
  ui8_splash_step(UI8_BOOT_READY);
  // ...but do not tick a row that has not happened. Boot no longer blocks on
  // the join, so at this point WiFi is almost always still associating -- it
  // stays live-but-unfinished while the ring closes and the mark pulses,
  // because setup IS done and the scale is usable without it.
  if (WiFi.status() != WL_CONNECTED) ui8_splash_pending(UI8_BOOT_WIFI);
  splashPump();
  const uint32_t readyMs = millis();
  while (millis() - g_splashMs < SPLASH_MIN_MS || millis() - readyMs < SPLASH_READY_MS) {
    lv_timer_handler(); delay(5);
  }
  ui8_splash_hide();
  // A device nobody has configured opens the Wi-Fi picker on its own. Without
  // this the first boot of a fresh build is a Scale tab reading "connecting to
  // scale..." for ever, with the one screen that fixes it four taps deep on a
  // tab called "More". "your-ssid" is secrets.h.example's placeholder, which is
  // what an unconfigured build actually ships with.
  if (!g_cfg.wifiSsid[0] || strcmp(g_cfg.wifiSsid, "your-ssid") == 0) {
    L("[cfg] no wifi configured -> opening the picker\n");
    ui8_wifi_open(g_cfg.wifiSsid);   // the sheet first: on_wifi_open() paints into it
    on_wifi_open();
  }
  L("[appv8] up. logging on %d (splash %lu ms)\n",
    LOG_PORT, (unsigned long)(millis() - g_splashMs));
}

void loop() {
  {                               // network services (the radio is up for as long as we are)
    ArduinoOTA.handle();
    serviceLog();
    serviceHttp();
    mqttEnsure(); if (mqtt.connected()) mqtt.loop();
    if (mqtt.connected()) {                        // reconcile then (re)publish the full log to HA, once per connect
      if (!g_wlogSynced && millis() - g_wlogSubMs > 2500) g_wlogSynced = true;   // grace: no retained copy came
      if (g_wlogSynced && !g_wlogPubDone) { wlogPublishHA(); g_wlogPubDone = true; }
    }
  }
  { const uint32_t t0 = micros();
    lv_timer_handler();
    const uint32_t dt = micros() - t0;
    g_lvUs += dt; g_lvN++; if (dt > g_lvMax) g_lvMax = dt; }

  // Top-bar wall clock. Checked every 2 s but only pushed when the minute string
  // actually changes, so the label is repainted ~once a minute; before NTP lands
  // the top bar just stays blank rather than showing a wrong time.
  { static char lastClk[16] = ""; static uint32_t lastClkChk = 0;
    if (millis() - lastClkChk > 2000) { lastClkChk = millis();
      char c[16];
      // Blank, not stale. If the time stops being valid the bar used to keep
      // displaying whatever it last showed, which reads as a clock that has
      // silently gone wrong rather than one that admits it does not know.
      if (!localTimeStr(c, sizeof(c))) c[0] = 0;
      if (strcmp(c, lastClk) != 0) { snprintf(lastClk, sizeof(lastClk), "%s", c); ui8_set_clock(c); }
    }
  }
  // Drift meter: the wall clock against the monotonic one. Answers "is the time
  // drifting or did something step it" with a measurement instead of a guess.
  { static uint32_t t0ms = 0; static time_t t0wall = 0; static uint32_t last = 0;
    const time_t now = time(nullptr);
    if (now >= 1700000000) {
      if (!t0wall) { t0wall = now; t0ms = millis(); last = millis(); }
      else if (millis() - last > 60000) {
        last = millis();
        const long wall = (long)(now - t0wall), mono = (long)((millis() - t0ms) / 1000);
        const long skew = wall - mono;
        if (labs(skew) >= 2) {
          L("[clock] skew %+lds over %ldm (wall %lds vs monotonic %lds)\n", skew, mono / 60, wall, mono);
          t0wall = now; t0ms = millis();     // re-baseline so the next report is a fresh interval
        }
      }
    }
  }

  // Refresh the weight-log "Today" header once NTP time is valid and on date rollover.
  { static char lastToday[24] = ""; static uint32_t lastChk = 0;
    if (millis() - lastChk > 30000) { lastChk = millis();
      char d[24]; localDayStr(d, sizeof(d));
      if (strcmp(d, "Today") != 0 && strcmp(d, lastToday) != 0) {
        snprintf(lastToday, sizeof(lastToday), "%s", d); ui8_set_today(d);
        // Fires once the clock first comes up, and again at every midnight --
        // exactly the two moments a day stops being today.
        const int rm = wlogCompact(d);
        if (rm) {
          wlogSave(); wlogRebuildUI(); wlogPublishHA();
          L("[wlog] compacted %d rows into daily medians, %d left\n", rm, g_nwrec);
        }
      }
    }
  }

  // LCD idle-sleep + wake. After 1 min with no touch the backlight turns off to save the
  // panel, but BLE/MQTT weight streaming to HA keeps running. A touch (resets LVGL's
  // activity timer) or a >=500 g weight change ("pressed hard enough") turns it back on.
  {
    uint32_t idle = lv_disp_get_inactive_time(NULL);
    uint32_t idleLim = idleMs();
    int gnow = curGrams();
    if (g_lcdOn) {
      if (idle > idleLim && !g_otaActive && g_idleMin < 31) { g_lcdOn = false; applyBacklight(); g_lcdOffRefG = gnow;   // 31 = Never sleep
                                L("[lcd] idle %us -> screen off (ref=%dg), still streaming\n", idle / 1000, g_lcdOffRefG); }
    } else if (idle < idleLim || abs(gnow - g_lcdOffRefG) > LCD_WAKE_DELTA_G) {
      bool byTouch = idle < idleLim;
      g_lcdOn = true; applyBacklight(); lv_disp_trig_activity(NULL);   // reset idle so it stays on
      L("[lcd] wake by %s (%dg)\n", byTouch ? "touch" : "weight", gnow);
    }
  }
  if (g_brightDirty && millis() - g_brightDirtyMs > 1000) {   // persist brightness after the drag settles
    g_brightDirty = false; g_prefs.putInt("bright", g_brightPct);
  }
  if (g_idleDirty && millis() - g_idleDirtyMs > 1000) {       // persist the screen timeout after the drag settles
    g_idleDirty = false; g_prefs.putInt("idlemin", g_idleMin);
  }
  // ---- scale picker: carry bleTask's results across to LVGL ----
  if (g_scanDone) {
    g_scanDone = false;
    if (ui8_scan_is_open()) {
      ui8_scan_clear();
      const int n = g_nScanHit;
      for (int i = 0; i < n; i++)
        ui8_scan_add(g_scanHit[i].name, g_scanHit[i].mac, g_scanHit[i].rssi);
      char b[48];
      if (n) snprintf(b, sizeof(b), ui8_tr(UI8_S_SC_FOUND), n);
      // Same reason as on_scan_open(): with a live link, an empty result says
      // nothing about the scale on the pad -- only that no OTHER one answered.
      else if (scaleConn) snprintf(b, sizeof(b), "%s", ui8_tr(UI8_S_SC_NOOTHER));
      else   snprintf(b, sizeof(b), "%s", ui8_tr(UI8_S_SC_NONE));
      ui8_scan_status(b);
    }
  }
  // A pick rewrites the one value that decides what this device even talks to.
  // Restart rather than re-point the live link: the clone advertisement serves
  // the OLD scale's model, serial and firmware strings, read once at connect,
  // and a scale swap without a reboot would leave the phone app talking to a
  // Hatch that reports another unit's identity.
  if (g_scanPickMac[0]) {
    char mac[18]; snprintf(mac, sizeof(mac), "%s", g_scanPickMac);
    g_scanPickMac[0] = '\0';
    cfgSetStr(g_prefs, "scaleMac", mac);
    L("[scan] paired with %s, restarting\n", mac);
    ui8_scan_close();
    ui8_toast(ui8_tr(UI8_S_SC_SAVED));
    for (uint32_t t0 = millis(); millis() - t0 < 1200; ) { lv_timer_handler(); delay(5); }
    ESP.restart();
  }

  // ---- Wi-Fi picker: collect the async AP scan ----
  if (g_wscanOn) {
    const int n = WiFi.scanComplete();
    if (n >= 0) {
      g_wscanOn = false;
      {
        g_apcN = 0;                             // rebuild the cache, sheet or no sheet
        const int cap = n > 32 ? 32 : n;
        bool used[32] = {false};
        char seen[UI8_WIFI_MAX][33]; int nseen = 0;
        // Strongest first, one row per NAME. The scan reports an entry per
        // RADIO, so a mesh or a dual-band AP lists the same SSID two or three
        // times with nothing to tell the rows apart -- and tapping the wrong
        // copy of your own network is a reboot wasted.
        for (int k = 0; k < cap && nseen < UI8_WIFI_MAX; k++) {
          int best = -1;
          for (int i = 0; i < cap; i++) {
            if (used[i]) continue;
            if (best < 0 || WiFi.RSSI(i) > WiFi.RSSI(best)) best = i;
          }
          if (best < 0) break;
          used[best] = true;
          const String ss = WiFi.SSID(best);
          if (ss.length() == 0) continue;                       // hidden network
          bool dup = false;
          for (int j = 0; j < nseen; j++) if (ss == seen[j]) { dup = true; break; }
          if (dup) continue;
          snprintf(seen[nseen], sizeof(seen[nseen]), "%s", ss.c_str());
          snprintf(g_apc[nseen].ssid, sizeof(g_apc[nseen].ssid), "%s", ss.c_str());
          g_apc[nseen].rssi = WiFi.RSSI(best);
          g_apc[nseen].sec  = WiFi.encryptionType(best) != WIFI_AUTH_OPEN;
          nseen++;
        }
        g_apcN = (uint8_t)nseen;
        if (ui8_wifi_is_open()) {               // dropped if the sheet went away
          ui8_wifi_clear();
          for (int i = 0; i < nseen; i++)
            ui8_wifi_add(g_apc[i].ssid, g_apc[i].rssi, g_apc[i].sec);
          char b[48];
          if (nseen) snprintf(b, sizeof(b), ui8_tr(UI8_S_SC_FOUND), nseen);
          else       snprintf(b, sizeof(b), "%s", ui8_tr(UI8_S_WF_NONE));
          ui8_wifi_status(b);
        }
      }
      WiFi.scanDelete();
      L("[wifi] scan done: %d AP(s)\n", n);
    } else if (n == WIFI_SCAN_FAILED) {
      g_wscanOn = false;
      // Leave the cached rows alone: a driver that refused to scan has told us
      // nothing about whether those networks are still there. Only the
      // "scanning again" caption has to go, or it says that forever.
      wifiScanGaveUp();
      L("[wifi] scan failed\n");
    } else if (millis() - g_wscanAt > 20000) {
      // Neither done nor failed after 20 s. Give the button back rather than
      // leave the sheet saying "scanning..." with no way to retry.
      g_wscanOn = false;
      wifiScanGaveUp();
      L("[wifi] scan timed out\n");
    }
  }

  // ---- broker discovery ----
  if (g_mdnsReq) {
    g_mdnsReq = false;
    // Paint "looking for a broker..." first: the query below blocks for ~3 s
    // with LVGL frozen. It waits on a semaphore rather than spinning, so the
    // idle tasks still run and no watchdog fires -- but the frame has to be on
    // the glass before it starts, or the button looks dead.
    for (uint32_t t0 = millis(); millis() - t0 < 150; ) { lv_timer_handler(); delay(5); }
    const int n = (WiFi.status() == WL_CONNECTED)
                    ? MDNS.queryService("mqtt", "tcp") : 0;
    if (n > 0) {
      const IPAddress ip = MDNS.IP(0);
      const uint16_t  pt = MDNS.port(0);
      // The address, not the .local name. PubSubClient re-resolves the broker
      // on every reconnect, and a scale that drops off Home Assistant because
      // an mDNS responder hiccuped is worse than one pinned to a number the
      // owner can see and edit.
      char host[24];
      snprintf(host, sizeof(host), "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
      ui8_mqtt_suggest(host, pt);
      char b[64]; snprintf(b, sizeof(b), ui8_tr(UI8_S_MQ_GOT), host);
      ui8_mqtt_status(b);
      L("[mdns] _mqtt._tcp: %s:%u (%s), %d advertiser(s)\n", host, (unsigned)pt,
        MDNS.hostname(0).c_str(), n);
    } else {
      ui8_mqtt_status(ui8_tr(UI8_S_MQ_NOTFOUND));
      L("[mdns] nothing advertising _mqtt._tcp\n");
    }
  }

  // ---- Wi-Fi / broker commit ----
  // Both change what the device is on the network, and every consumer of them
  // -- WiFi.begin(), PubSubClient::setServer, the discovery payloads -- is
  // wired up once in setup(). Restarting is the honest way to apply them.
  if (g_cfgCommit) {
    const uint8_t what = g_cfgCommit;
    g_cfgCommit = 0;
    if (what == 1) {
      cfgSetStr(g_prefs, "wifiSsid", g_newSsid);
      cfgSetStr(g_prefs, "wifiPass", g_newWpa);
      L("[cfg] wifi -> '%s' (%u-char key), restarting\n", g_newSsid,
        (unsigned)strlen(g_newWpa));
    } else {
      cfgSetStr(g_prefs, "mqttHost", g_newHost);
      cfgSetInt(g_prefs, "mqttPort", g_newPort);
      cfgSetStr(g_prefs, "mqttUser", g_newMqUser);
      cfgSetStr(g_prefs, "mqttPass", g_newMqPass);
      L("[cfg] broker -> %s:%d user '%s', restarting\n", g_newHost, g_newPort, g_newMqUser);
    }
    ui8_toast(ui8_tr(UI8_S_SC_SAVED));
    for (uint32_t t0 = millis(); millis() - t0 < 1200; ) { lv_timer_handler(); delay(5); }
    ESP.restart();
  }

  { static bool wasConn = false;                    // connect edge -> (re)arm servers/OTA/NTP/MQTT
    bool nowConn = WiFi.status() == WL_CONNECTED;
    if (nowConn && !wasConn) onWifiConnected();
    wasConn = nowConn;
  }
  // Link watchdog: the radio is meant to be up, so if the association is gone,
  // get it back. Without this the device sat off the network until a power cycle.
  if (!g_otaActive) {
    if (WiFi.status() == WL_CONNECTED) {
      if (g_wifiLostAt) L("[wifi] link restored after %lus, %u tries\n",
                          (unsigned long)((millis() - g_wifiLostAt) / 1000), (unsigned)g_wifiTries);
      g_wifiLostAt = 0; g_wifiTries = 0;
    } else {
      if (!g_wifiLostAt) { g_wifiLostAt = millis(); g_wifiTries = 0;
                           L("[wifi] link LOST, waiting for auto-reconnect\n"); }
      static uint32_t nextTry = 0;
      const uint32_t down = millis() - g_wifiLostAt;
      if (down > (g_wifiTries ? WIFI_RETRY_MS : WIFI_GRACE_LOST_MS) && millis() - nextTry > WIFI_RETRY_MS) {
        nextTry = millis();
        wifiReconnect();
      }
      // Last resort. Ten minutes with no link means the driver is wedged in a
      // way re-association cannot clear — the state that used to need someone
      // to walk over and unplug it. Only while the screen is asleep: nobody is
      // mid-weigh-in, and a reboot would throw away the estimator's window.
      if (down > WIFI_DEAD_MS && !g_lcdOn && !g_cloudPending) {
        L("[wifi] no link for %lus and screen asleep -> restarting\n", (unsigned long)(down / 1000));
        delay(80); ESP.restart();
      }
    }
  }

  static int lastSc = -1, lastWf = -1, lastBl = -1, lastPh = -1;
  static uint32_t lst = 0;
  if (millis() - lst > 300) {
    lst = millis();
    int sc = scaleConn, wf = (WiFi.status() == WL_CONNECTED), bl = g_advertising, ph = phoneConn;
    bool scChg = sc != lastSc, phChg = ph != lastPh;
    if (g_connDirty) { g_connDirty = false; scChg = true; }   // rebuilt: the label is new and blank
    if (scChg)         { lastSc = sc; ui8_set_icon(0, sc);
      if (sc) {   // scale just linked: push device info + battery to the More tab and HA
        ui8_set_devinfo(model_v.c_str(), fw_v.c_str());
        int pct = batt_v.size() ? (int)(uint8_t)batt_v[0] : -1;
        ui8_set_battery(pct);
        if (pct >= 0) { char b[8]; snprintf(b, sizeof(b), "%d", pct); haPub(HB "/battery", b, true); }
      }
    }
    if (wf != lastWf)  { lastWf = wf; ui8_set_icon(1, wf); }
    if (bl != lastBl)  { lastBl = bl; ui8_set_icon(2, bl); }
    if (phChg) { lastPh = ph; ui8_set_icon(3, ph);
                 if (mqtt.connected()) mqtt.publish(HB "/phone", ph ? "ON" : "OFF", true); }
    if (scChg || phChg) {
      // These three were hardcoded English while ST_CONNECTING / ST_LIVE_PH /
      // ST_LIVE sat in the table unused, so a scale reconnect knocked the status
      // line back into English until the next weight sample repainted it.
      ui8_set_status(ui8_tr(!scaleConn ? UI8_S_ST_CONNECTING
                                       : (phoneConn ? UI8_S_ST_LIVE_PH : UI8_S_ST_LIVE)));
      char c[112];
      snprintf(c, sizeof(c), ui8_tr(UI8_S_CN_FMT),
               ui8_tr(wf ? UI8_S_CN_CONNECTED : UI8_S_CN_OFF),
               ui8_tr(mqtt.connected() ? UI8_S_CN_ONLINE : UI8_S_CN_OFF),
               ui8_tr(ph ? UI8_S_CN_YES : UI8_S_CN_NONE));
      ui8_set_conn(c);
    }
    if (sleepRunning) {   // live sleep timer on the Today tab
      unsigned long s = (millis() - sleepStart) / 1000UL;
      char b[40]; snprintf(b, sizeof(b), ui8_tr(UI8_S_ST_SLEEPING), s / 60, s % 60);
      ui8_set_timer(b);
    }
  }
  // feed the Growth chart one point every 2 s (only once we have a tare baseline)
  static uint32_t lc = 0;
  if (g_tared && millis() - lc > 2000) {
    lc = millis();
    int grams = curGrams(); if (grams < 0) grams = 0;
    ui8_chart_push_g(grams, lc);
  }
  if (g_langRebuild) {                       // language or tab set changed -> rebuild + re-push state
    g_langRebuild = false;
    ui8_rebuild();
    for (int i = 0; i < UI8_NTARE; i++) ui8_set_tare_item(i, g_tareG[i], g_tareUse[i]);
    ui8_set_tare_total(tareSum());
    ui8_set_units(g_units);
    ui8_set_brightness(g_brightPct); ui8_set_idle(g_idleMin);
    ui8_set_counts(cntFeed, cntDiaper, cntSleep);
    ui8_set_weight_g(0);                     // repaints on the next sample anyway
    // Neither of these is re-pushed by anything on a timer: "last activity"
    // waits for the next button press, and the connectivity line is guarded on
    // a scale/phone CHANGE. After a language switch both would sit blank -- in
    // the old language at best -- until something happened to move them.
    uiPushLast();
    g_connDirty = true;
    // The new labels are blank/default and every push above is change-guarded,
    // so without this the Scale tab keeps its build-time placeholders until the
    // underlying value happens to change — which, on a settled pad, is never.
    uiGuardsReset();
    // Everything that triggers a rebuild — the language picker, the tab
    // checkboxes, the Scale-layout picker — lives on More, and a fresh tabview
    // starts on Scale. Go back, so toggling three tabs off is three taps rather
    // than three round trips.
    ui8_show_tab(UI8_TAB_MORE);
    L("[ui] rebuilt: lang=%s tabs=0x%02x\n",
      ui8_lang() == UI8_LANG_ZH_TW ? "zh-TW" : "en", (unsigned)ui8_tabs());
  }
  if (g_dwResetReq) { g_dwResetReq = false; g_dw.reset(); }   // scale link dropped (BLE task asked)
  // Age only moves daily, so hourly is plenty — but NTP is not up at boot, and
  // until it is there is no band at all, so poll briskly until the first success.
  { static uint32_t bandAt = 0; static bool bandOk = false;
    if (!bandAt || millis() - bandAt > (bandOk ? 3600000UL : 20000UL)) {
      bandAt = millis(); bandOk = updateBand();
    } }
  if (s_new) {
    s_new = false;
    if (g_calRun) {                                // calibration burst: raw counts only
      const double v = (double)s_adc;
      if (!g_calN || s_adc < g_calMin) g_calMin = s_adc;
      if (!g_calN || s_adc > g_calMax) g_calMax = s_adc;
      g_calSum += v; g_calSumSq += v * v; g_calN++;
    }
    s_adc_f = kalmanAdc(s_adc);                    // Kalman-smooth the raw ADC before anything reads it
    if (!g_tared) { g_tare = s_adc_f; g_tared = true; }
    int grams = curGrams();
    g_dw.push(millis(), rawGrams());               // RAW samples -> motion-tolerant estimator
    const DwResult &dw = g_dw.result();
    // stable-weight detection: reading holds within +/-3 g for 1.2 s. Still the
    // right test for an EMPTY pad (it gates the tare below), useless on a baby.
    static int stableRef = INT32_MIN; static uint32_t stableSince = 0;
    if (abs(grams - stableRef) > 3) { stableRef = grams; stableSince = millis(); stableNow = false; }
    else if (!stableNow && millis() - stableSince > 1200) { stableNow = true; }
    // The on-screen indicator means "the number Record would save is trustworthy":
    // either a quiet pad, or an average that has converged over a moving baby.
    const bool good = stableNow || dw.ready;
    if ((int)good != g_lastGood) { g_lastGood = good; ui8_set_stable(good); }
    // Deferred tare: only latch the zero once the reading has SETTLED, so it truly
    // reads 0 afterwards instead of capturing a mid-transient value (fixes "tare
    // doesn't go back to 0"). Falls back after 4 s if it never fully settles.
    if (g_tarePending && (stableNow || millis() - g_tarePendMs > 4000)) {
      bool settled = stableNow;
      // Keep the zero we are replacing. A tare taken by accident on a towel or a
      // change mat is then one tap from being put back, with the baby left where
      // it is — which is the whole point of the undo window.
      g_tarePrev = g_tare; g_tarePrevValid = g_tared;
      g_tare = s_adc_f; g_tared = true; g_tarePending = false;
      g_tareUndoMs = millis();
      g_dw.reset();                             // the zero moved -> every buffered sample is stale
      grams = curGrams();                       // reflect the new zero immediately (UI + HA)
      stableRef = grams; stableSince = millis(); // re-baseline stability at ~0
      ui8_toast(ui8_tr(settled ? UI8_S_ST_TARED : UI8_S_ST_TARED_UNS));
      L("[tare] zero adc_f=%lu settled=%d\n", (unsigned long)s_adc_f, (int)settled);
    }
    static uint32_t lp = 0;
    if (grams != g_lastG && millis() - lp > 120) {
      lp = millis(); g_lastG = grams;
      // Big number = the baby, so take the laundry off. Two guards, because
      // "gross minus tare" on an empty pad is just the tare as a negative:
      //   - only subtract once something is actually ON the pad, so an empty pad
      //     (and weighing a tare item itself) still reads its true small value;
      //   - never render a negative net, which is physically meaningless.
      // Untared readings are left alone, including negatives — those are the
      // drift signal that tells you to press Tare.
      int shown = grams;
      const int tareNow = tareSum();
      if (tareNow > 0 && grams > DW_PRESENCE_G) { shown = grams - tareNow; if (shown < 0) shown = 0; }
      g_shownG = shown;
      ui8_set_weight_g(shown);
      ui8_set_tare_live(grams);            // Tare tab always shows the raw pad load
      if (mqtt.connected()) { char g[12]; snprintf(g, sizeof(g), "%d", grams); mqtt.publish(HB "/weight", g); }  // -> HA
    }
    // The Tare control's state. Driven here rather than from the click handler
    // because three of the four states are things the SCALE decides, not the
    // user: whether the pad is loaded, whether it has settled yet, and how much
    // of the undo window is left.
    { static uint32_t lt = 0;
      if (millis() - lt > 200) {
        lt = millis();
        int st = UI8_TARE_ST_READY, pct = 0;
        if (g_tarePending) {
          st = UI8_TARE_ST_WAIT;
          uint32_t el = millis() - g_tarePendMs;      // bar is scaled to the 4 s fallback
          pct = el >= 4000 ? 100 : (int)(el * 100 / 4000);
        } else if (g_tareUndoMs && millis() - g_tareUndoMs < TARE_UNDO_MS) {
          st = UI8_TARE_ST_UNDO;
          pct = (int)((TARE_UNDO_MS - (millis() - g_tareUndoMs)) * 100 / TARE_UNDO_MS);
        } else {
          if (g_tareUndoMs) { g_tareUndoMs = 0; g_tarePrevValid = false; }
          st = g_shownG > TARE_BLOCK_G ? UI8_TARE_ST_BLOCKED : UI8_TARE_ST_READY;
        }
        // Only touch LVGL when something actually changed: lv_bar_set_value
        // invalidates its area every call, and this runs five times a second.
        if (st != g_lastTareSt || pct != g_lastTarePct) {
          g_lastTareSt = st; g_lastTarePct = pct; ui8_tare_state(st, pct);
        }
      } }

    // Settled estimate -> status line + HA. Moves slowly, so 500 ms is plenty, and
    // showing the running "+/- x g" is what tells you whether to wait a few seconds.
    static uint32_t le = 0; static int lastEst = INT32_MIN; static bool lastRdy = false;
    if (millis() - le > 500) {
      le = millis();
      // The big number on the Scale tab. This is on_record()'s arithmetic, down
      // to the fallback, so what is on screen is exactly what Record will save —
      // any divergence here would be a lie the user cannot check.
      { const int rec = netRecordG(dw);    // identical to what Record will save
        if (rec != g_lastRec) { g_lastRec = rec; ui8_set_record_g(rec); }
      }
      char st[72];
      const char *mw = motionWordTr(dw.motion);
      if (g_tarePending)                       // outranks everything: it is an instruction
        snprintf(st, sizeof(st), "%s", ui8_tr(UI8_S_ST_TARING));
      else if (!dw.valid || dw.reason == DW_EMPTY)
        snprintf(st, sizeof(st), "%s", ui8_tr(phoneConn ? UI8_S_ST_LIVE_PH : UI8_S_ST_LIVE));
      else if (dw.reason == DW_TOO_HEAVY)
        snprintf(st, sizeof(st), ui8_tr(UI8_S_ST_TOO_HEAVY), dw.grams);
      else if (dw.reason == DW_TOO_LIGHT)
        snprintf(st, sizeof(st), ui8_tr(UI8_S_ST_TOO_LIGHT), dw.grams);
      else if (dw.ready)
        snprintf(st, sizeof(st), ui8_tr(UI8_S_ST_SETTLED), dw.grams, mw);
      else
        snprintf(st, sizeof(st), ui8_tr(UI8_S_ST_AVERAGING),
                 (unsigned)(dw.window_ms / 1000), dw.grams, dw.conf_g, mw);
      // Only touch the label when the text actually changes. lv_label_set_text
      // reallocates every call, and doing that twice a second against an LVGL
      // heap that is already nearly full is what turns "tight" into "the screen
      // stopped responding".
      if (strcmp(st, g_lastSt) != 0) { snprintf(g_lastSt, sizeof(g_lastSt), "%s", st); ui8_set_status(st); }
      if (dw.valid && (dw.grams != lastEst || dw.ready != lastRdy) && mqtt.connected()) {
        lastEst = dw.grams; lastRdy = dw.ready;
        char b[12]; snprintf(b, sizeof(b), "%d", dw.grams);
        mqtt.publish(HB "/weight_settled", b, true);
        char a[224];
        snprintf(a, sizeof(a),
                 "{\"conf_g\":%d,\"motion_g\":%d,\"motion\":\"%s\",\"window_s\":%u,\"windows\":%u,"
                 "\"ready\":%s,\"plausible\":%s,\"verdict\":\"%s\","
                 "\"band_lo\":%d,\"band_hi\":%d}",
                 dw.conf_g, dw.motion_g, DynWeigh::motionWord(dw.motion),
                 (unsigned)(dw.window_ms / 1000), (unsigned)dw.subs, dw.ready ? "true" : "false",
                 dw.plausible ? "true" : "false",
                 dw.reason == DW_TOO_HEAVY ? "too_heavy" : dw.reason == DW_TOO_LIGHT ? "too_light"
                   : dw.reason == DW_EMPTY ? "empty" : "ok",
                 g_bandLo, g_bandHi);
        mqtt.publish(HB "/weight_settled/attr", a, true);
      }
    }
  }
  // Hatch cloud sync runs on cloudTask now; the loop only queues the work and
  // raises the toast, because LVGL belongs to this thread.
  if (g_syncTestReq) { g_syncTestReq = false;
    // A fixed, obviously-synthetic weight: the live pad reading is 0 or negative
    // on an empty pad, and the API answers that with 200 and no id — so the
    // record is never made and the delete that cleans up never fires.
    g_cloudGrams = 1234; g_cloudTestDel = true; g_cloudPending = true; }
  // Heap floor. A slow leak used to end as a wedge that needed unplugging; the
  // watchdog would now catch that, but rebooting cleanly while nobody is using
  // the scale is better than panicking mid-weigh-in. Only acts when the screen
  // is asleep and the fault has persisted, so a brief dip does nothing.
  { static uint32_t lowSince = 0;
    const uint32_t big = ESP.getMaxAllocHeap();
    if (big > 25000) lowSince = 0;
    else {
      if (!lowSince) { lowSince = millis(); L("[heap] largest block %lu - watching\n", (unsigned long)big); }
      else if (millis() - lowSince > 60000 && !g_lcdOn && !g_cloudPending && !g_otaActive) {
        L("[heap] largest block %lu for 60s and idle -> restarting\n", (unsigned long)big);
        delay(80); ESP.restart();
      }
    }
  }
  if (g_calRun && (int32_t)(millis() - g_calEnd) >= 0) calFinish();
  if (g_cloudResult) {
    const int8_t r = g_cloudResult; g_cloudResult = CLOUD_IDLE;
    ui8_toast(ui8_tr(r == CLOUD_OK_TEST ? UI8_S_ST_CLOUD_TEST
                   : r == CLOUD_OK      ? UI8_S_ST_CLOUD_OK
                   : r == CLOUD_QUEUED  ? UI8_S_ST_CLOUD_QUEUED
                                        : UI8_S_ST_CLOUD_FAIL));
  }
  // Feed the watchdog, and shout about anything that blocked for seconds. The
  // watchdog only says "it stopped"; this says what was slow before it did.
  { static bool armed = false;
    if (!armed && millis() > WDT_ARM_AFTER_MS) { armed = true; loopWdtArm(); }
  }
  { static uint32_t lastFeed = 0;
    const uint32_t now = millis();
    if (lastFeed && now - lastFeed > SLOW_LOOP_MS)
      L("[slow] loop blocked %lums (wifi=%d mqtt=%d ota=%d cloud=%d)\n",
        (unsigned long)(now - lastFeed), (int)(WiFi.status() == WL_CONNECTED),
        (int)mqtt.connected(), (int)g_otaActive, (int)g_cloudPending);
    lastFeed = now;
    esp_task_wdt_reset();          // no-op until loopWdtArm() has subscribed us
  }
  static uint32_t hb = 0;
  if (millis() - hb > 1000) { hb = millis();
    // Breadcrumbs for the next boot, in RTC RAM so a panic cannot lose them.
    rtcUpSec = millis() / 1000;
    rtcHeap  = ESP.getFreeHeap();
    rtcFlags = (WiFi.status() == WL_CONNECTED ? CF_WIFI : 0) | (scaleConn ? CF_SCALE : 0)
             | (g_otaActive ? CF_OTA : 0) | (g_cloudPending ? CF_CLOUD : 0) | (g_lcdOn ? CF_LCD : 0);
    // lv= mean/max microseconds inside lv_timer_handler, and how many times it
    // ran in the last second. That is the UI's frame budget: when the screen
    // feels slow this says whether rendering is the cost or something else is
    // stealing the loop.
    // The radio's own numbers ride along. A failing OTA or a laggy HA feed is
    // nearly always the link, and with this line silent that has to be inferred
    // from outside: five OTAs died at 4-19% and the only evidence available was
    // ping RTT from a laptop. rssi says how hard the link is working, ap+ch say
    // WHICH mesh node it picked -- the reconnect path pins the cached BSSID, so
    // a scale glued to a far node looks identical to a scale with a bad antenna.
    const uint8_t *bs = (WiFi.status() == WL_CONNECTED) ? WiFi.BSSID() : nullptr;
    L("[hb] scale=%d phone=%d(#%d) adc=%lu heap=%u/%u lv=%u/%uus n=%u rssi=%d ch=%d ap=%02x:%02x:%02x cq=%d\n",
      (int)scaleConn, (int)phoneConn, g_phoneCount, (unsigned long)s_adc,
      (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap(),
      (unsigned)(g_lvN ? g_lvUs / g_lvN : 0), (unsigned)g_lvMax, (unsigned)g_lvN,
      (int)WiFi.RSSI(), (int)WiFi.channel(),
      bs ? bs[3] : 0, bs ? bs[4] : 0, bs ? bs[5] : 0, g_ncq);
    g_lvUs = 0; g_lvN = 0; g_lvMax = 0; }
  { static bool once = false;                  // confirm PSRAM actually came up
    if (!once) { once = true; L("[psram] size=%u free=%u  (LVGL heap lives here)\n",
                               (unsigned)ESP.getPsramSize(), (unsigned)ESP.getFreePsram()); } }
  delay(5);
}
