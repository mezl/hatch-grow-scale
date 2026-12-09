// Hardware-free LVGL 8 UI for the Hatch Grow app. Compiled into the firmware
// (esp-appv8) AND into the headless PC simulator (firmware/sim) so the on-device
// screen and the preview render from the exact same code. No Arduino/BLE/WiFi deps.
#pragma once
#include "lvgl.h"
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef void (*ui8_cb_t)(void);

// Activity kinds (mirror the APK EntryType subset that makes sense on-device).
enum { UI8_FEED = 0, UI8_DIAPER, UI8_SLEEP, UI8_PUMP, UI8_NOTE };
// Diaper kinds (APK DiaperType).
enum { UI8_WET = 0, UI8_DIRTY, UI8_BOTH };
// Feed method / pump side (APK FeedingType).
enum { UI8_LEFT = 0, UI8_RIGHT, UI8_BOTHSIDE, UI8_BOTTLE };
// Note presets.
enum { UI8_NOTE_FUSSY = 0, UI8_NOTE_HAPPY, UI8_NOTE_MEDS, UI8_NOTE_TEMP };
// Display units (APK UnitOfMeasure + grams). LBOZ = "5 lb 4.2 oz", OZ = total ounces.
enum { UI8_G = 0, UI8_KG, UI8_LB, UI8_LBOZ, UI8_OZ, UI8_NUNITS };
// Weigh-feed-weigh steps.
enum { UI8_WFW_IDLE = 0, UI8_WFW_STARTED, UI8_WFW_DONE };
// Tare items: things that ride along with the baby and have to come back off.
// Their combined weight (77-240 g measured) is 3-8 days of newborn growth, so a
// growth chart drawn through mixed dressed/undressed weigh-ins is mostly laundry.
// Appended, never inserted: the index is the NVS key and the wire format, so
// slotting a new item in the middle would silently re-label every stored weight.
enum { UI8_TARE_DIAPER = 0, UI8_TARE_CLOTHES, UI8_TARE_SWADDLE, UI8_TARE_GLOVES,
       UI8_NTARE };
// What a tare item may be renamed to, in BYTES, not characters: six Chinese
// characters or twenty Latin ones. The Scale tab's Checklist chip is 73 px
// wide, so anything longer is clipped there whatever the limit says.
#define UI8_NAME_MAX 20
// Scale-tab arrangements, switchable on the More tab. Checklist: measurement
// card + wardrobe as a vertical checklist. Rail: measurement card + a vertical
// action rail down the right edge.
enum { UI8_LAYOUT_CHECKLIST = 0, UI8_LAYOUT_RAIL, UI8_NLAYOUT };
// What the Growth chart is plotting. LIVE is the pad right now, one point
// every two seconds; the other three read the recorded weigh-in log back at
// three zoom levels, one point per day, per 7 days, or per calendar month.
// Only LIVE comes from the scale -- the rest is the growth record, and on a
// device that keeps 40 rows MONTHS is a couple of points until the log is
// older than that.
enum { UI8_GR_LIVE = 0, UI8_GR_DAYS, UI8_GR_WEEKS, UI8_GR_MONTHS, UI8_NGROWTH };
// Tare control states. The zero is never taken on touch — a tap only ARMS it,
// and the app latches it once the pad has settled, because pressing the glass
// pushes on the load cell. BLOCKED is the mis-tap guard; UNDO is the backstop.
enum { UI8_TARE_ST_READY = 0, UI8_TARE_ST_WAIT, UI8_TARE_ST_BLOCKED, UI8_TARE_ST_UNDO };

// Callbacks the UI invokes on user interaction. The app supplies these once.
typedef struct {
  ui8_cb_t on_tare;                     // Tare: ARMS the zero; the app takes it once settled
  ui8_cb_t on_tare_cancel;              // tapped again while settling -> abandon it
  ui8_cb_t on_tare_undo;                // tapped inside the undo window -> restore the old zero
  ui8_cb_t on_tare_blocked;             // tapped while the pad is loaded -> explain, change nothing
  ui8_cb_t on_record;                   // Record button (log current weight)
  ui8_cb_t on_record_confirmed;         // "Record anyway" on the unusual-reading sheet
  void (*on_units)(int units);          // units segmented control -> UI8_G/KG/LB
  void (*on_wfw)(int step);             // weigh-feed-weigh: UI8_WFW_STARTED / _DONE / _IDLE(cancel)
  void (*on_log)(int type, int arg);    // log an activity: type=UI8_FEED.., arg=kind/side/preset
  void (*on_sleep_toggle)(bool start);  // sleep timer: true=start, false=stop
  void (*on_brightness)(int pct);       // LCD brightness slider moved -> 10..100 %
  void (*on_idle)(int min);             // screen timeout slider moved -> 1..30 min, 31 = Never
  void (*on_lang)(int lang);            // language picker: UI8_LANG_EN / UI8_LANG_ZH_TW
  void (*on_tabs)(unsigned mask);       // tab-visibility checkbox changed on More
  void (*on_layout)(int layout);        // Scale-layout picker on More -> UI8_LAYOUT_*
  void (*on_growth_range)(int range);   // Growth range picker -> UI8_GR_* (app persists it)
  void (*on_tare_item)(int item);       // Tare tab: store what is on the pad NOW as this item
  void (*on_tare_use)(int item, bool on);   // Tare tab: include/exclude this item from the subtraction
  void (*on_tare_clear)(int item);      // Tare tab: forget this item's stored weight
  // Renamed on the device. name is UTF-8 and may be ""; empty means "go back
  // to the built-in name", which is what the app must then store (NOT the
  // built-in text itself, or the name stops following the language picker).
  void (*on_tare_rename)(int item, const char *name);
  // Scale picker. The BLE address of the scale used to be a string literal in
  // the firmware, so only whoever built the image could own one of these.
  void (*on_scan_open)(void);           // More -> "Scan for scales": start a scan
  void (*on_scan_pick)(const char *mac);// a row was tapped; the app stores it and restarts
  void (*on_scan_close)(void);          // dismissed without choosing
  // Wi-Fi provisioning. The picker and the passphrase keyboard both live in
  // ui8.c; the app only ever sees the finished pair, and only when the user
  // has committed to it.
  void (*on_wifi_open)(void);           // More -> "Change Wi-Fi": start an AP scan
  void (*on_wifi_close)(void);          // dismissed without choosing
  void (*on_wifi_save)(const char *ssid, const char *pass);  // app stores both and restarts
  // Broker. on_mqtt_find asks the app to browse _mqtt._tcp and push what it
  // finds back through ui8_set_mqtt(); on_mqtt_save commits the whole form.
  void (*on_mqtt_find)(void);
  void (*on_mqtt_save)(const char *host, int port, const char *user, const char *pass);
  // Birth weight and date -- the plausibility band's only inputs. Unlike the
  // two above this needs no restart: the band is recomputed from g_cfg.
  void (*on_baby_save)(int grams, int year, int mon, int day);
} ui8_cbs_t;

void ui8_build(const ui8_cbs_t *cbs);

// ---- live setters (app -> UI) ----
void ui8_set_weight_g(int grams);       // canonical grams; formatted in the current unit
void ui8_set_status(const char *txt);   // status line under the weight
void ui8_set_stable(bool stable);       // stable-weight indicator on the Scale tab
void ui8_set_icon(int idx, bool on);    // top-bar status icons: 0=scale 1=wifi 2=ble 3=phone
// One live sample for the Growth LIVE window, with the time it was taken.
// The caller owns the clock: the app passes millis(), and the simulator
// passes a synthetic one so it can seed twenty hours without dragging
// LVGL's animation clock twenty hours forward with it.
void ui8_chart_push_g(int grams, uint32_t now_ms);
void ui8_growth_range(int range);       // select UI8_GR_*; survives a rebuild, not a reboot
int  ui8_growth_get_range(void);
// Growth-tab recorded-weight log (scrollable history, newest entry on top).
void ui8_wlog_clear(void);              // wipe the recorded-weight list
void ui8_wlog_add(int grams, const char *day, const char *tm); // prepend a weigh-in (day="Fri, Jul 10 26", tm="7:09 AM")

// The growth record: one weight a day, and the only thing the Growth tab's
// Days/Weeks/Months read. It is NOT the weigh-in list above -- that one is
// forty rows of formatted date and time, which is forty days, and the windows
// ask for twenty weeks and twelve months. See dayhist.h for why they are two
// stores. `day` is daykey_day()'s continuous day number; the order you add
// them in does not matter. Add the batch, then call done() once to repaint.
void ui8_hist_clear(void);
void ui8_hist_add(long day, int grams);
void ui8_hist_done(void);
void ui8_set_today(const char *day);    // current date key; rows whose day matches show a "Today" header
void ui8_set_units(int units);          // set display unit (re-renders the weight)
int  ui8_units(void);
void ui8_wfw_state(int step, int grams);// reflect WFW: IDLE / STARTED(start g) / DONE(intake g)
void ui8_toast(const char *msg);        // transient confirmation shown over any tab
void ui8_set_battery(int pct);          // scale battery %, -1 = unknown
void ui8_set_devinfo(const char *model, const char *fw);
void ui8_set_conn(const char *txt);     // connectivity summary line on More
void ui8_set_brightness(int pct);       // reflect the persisted brightness into the slider (boot)
void ui8_set_idle(int min);             // reflect the persisted screen timeout into the slider (boot); 31 = Never
void ui8_set_counts(int feeds, int diapers, int sleeps);  // Today tab daily counts
void ui8_set_last(const char *txt);     // Today tab: last activity summary
void ui8_set_timer(const char *txt);    // Today tab: running sleep/feed timer ("" = hidden)
// Tare tab: reflect a stored item (grams < 0 = not measured yet) and the running total.
void ui8_set_tare_item(int item, int grams, bool use);
// The item's name. Pass NULL or "" for the built-in, translated one; anything
// else is shown verbatim, on the Tare tab, on the Scale tab's chips and in
// every toast that names the item.
void ui8_set_tare_name(int item, const char *name);
const char *ui8_tare_name(int item);        // what it is called right now
// Put the rename sheet up. NOTHING in the firmware calls this -- the sheet
// opens from the Tare tab and from More. It exists so the simulator can render
// the sheet for a golden and the HIL harness can drive it; compose, when
// given, is the 注音 already typed, which is the only way to capture the
// candidate strip without a finger.
void ui8_rename_open(int item, const char *compose);
void ui8_set_tare_total(int grams);     // sum of the enabled items, subtracted from every weigh-in
void ui8_set_tare_live(int grams);      // gross pad reading shown on the Tare tab while measuring
// The Scale tab shows two numbers. ui8_set_weight_g() is the LIVE reading, which
// moves constantly under a baby; ui8_set_record_g() is the settled estimate that
// Record would save. Both net of the tare. Pass grams < 0 when there is no
// estimate yet.
void ui8_set_record_g(int grams);
// Put up the unusual-reading confirmation instead of recording. app8 decides
// WHEN (it owns the clock and the growth record; see dayhist_rate()), ui8 only
// draws it. It does not refuse the reading -- "Record anyway" calls
// on_record_confirmed, Cancel just closes -- because the number is sometimes
// right and the scale is not entitled to overrule the person holding the baby.
// lo/hi are the plausible band babyband.* computed for the baby's age, and
// `why` is the verdict in words ("baby not fully on").
void ui8_record_confirm(int grams, int lo, int hi, const char *why);
// Wall clock for the top bar / status line. 12-hour to match the weigh-in log
// ("11:28 AM"); pass "" before NTP has a time.
void ui8_set_clock(const char *hhmm);
void ui8_more_page(int page);   // 0 = Setup, 1 = General
void ui8_more_scroll(int y);    // scroll the page showing now (tests)
void ui8_set_lang_sel(int lang);        // highlight the picked language on More
// Tare control: st = UI8_TARE_ST_*, pct = 0..100 of the settle wait (WAIT) or of
// the undo window still remaining (UNDO). Ignored in the other two states.
void ui8_tare_state(int st, int pct);
void ui8_set_layout(int layout);        // UI8_LAYOUT_*; rebuild to apply
int  ui8_layout(void);
void ui8_set_layout_sel(int layout);    // highlight the picked layout on More
// Boot splash, on the top layer so ui8_build() can populate the UI behind it.
// Call before the backlight comes up; hide once setup is done. sub = a short
// ASCII line under the name (the build stamp), or NULL.
void ui8_splash(const char *sub);
void ui8_splash_hide(void);
// The boot milestones, in the order setup() reaches them. ui8_splash_step(k)
// means "k is what we are waiting on now": everything before it is ticked off,
// k gets the live dot, the ring fills to just past the previous step. Call it
// BEFORE the work, not after -- WiFi can block for seconds with LVGL frozen,
// and a frame that says "WiFi" while it does is honest where a stalled bar is
// not. UI8_BOOT_READY ticks the last row, closes the ring and starts the
// ready pulse that runs until ui8_splash_hide(). Pump LVGL briefly after each
// call or the frame never reaches the panel.
enum { UI8_BOOT_DISPLAY = 0, UI8_BOOT_SETTINGS, UI8_BOOT_LOG, UI8_BOOT_WIFI,
       UI8_BOOT_BLE, UI8_NBOOT, UI8_BOOT_READY = UI8_NBOOT };
void ui8_splash_step(int step);
// Put ONE row back to in-progress after UI8_BOOT_READY. Boot no longer waits
// for WiFi, so at hand-over the radio is usually started but not associated --
// and a ticked WiFi row would be a lie the top bar contradicts a few seconds
// later. The ring still closes: setup IS done, that row just is not.
void ui8_splash_pending(int step);
// ---- scale picker ----
// A full-screen sheet over everything, like the splash: it lives on
// lv_layer_top(), so it survives a tab switch and cannot be scrolled off.
// The app owns the scanning; this only draws what it is handed.
#define UI8_SCAN_MAX 8
void ui8_scan_open(const char *curMac);  // curMac may be "" for "not set"
void ui8_scan_close(void);
bool ui8_scan_is_open(void);
void ui8_scan_clear(void);                                    // drop the rows, keep the sheet
void ui8_scan_add(const char *name, const char *mac, int rssi);
void ui8_scan_status(const char *txt);   // "scanning...", "3 found", "none found"
void ui8_set_scale_mac(const char *mac);  // the address shown on More ("" = not set)

// ---- Wi-Fi picker ----
// Same contract as the scale picker: a sheet on lv_layer_top(), the app owns
// the scanning and only hands over rows. Tapping a secured network raises the
// passphrase keyboard (inside ui8.c); tapping an open one saves immediately.
#define UI8_WIFI_MAX 12
void ui8_wifi_open(const char *curSsid);  // curSsid may be "" for "not set"
void ui8_wifi_close(void);
bool ui8_wifi_is_open(void);
void ui8_wifi_clear(void);
void ui8_wifi_add(const char *ssid, int rssi, bool secure);
void ui8_wifi_status(const char *txt);
void ui8_set_wifi_ssid(const char *ssid);  // the network name shown on More
// As if row `row` were tapped: raises the passphrase keyboard, or saves
// straight away for an open network. Lets the simulator reach the keyboard,
// which is the one screen where a mistyped character costs a reboot.
void ui8_wifi_pick(int row);

// ---- broker form ----
// The app seeds this at boot and again after an mDNS hit. Passing NULL for a
// string leaves that field alone, which is what discovery wants: it learns the
// host and the port and must not wipe credentials the owner already typed.
void ui8_set_mqtt(const char *host, int port, const char *user, const char *pass);
// What discovery found. Fills the form's host field only -- it is a proposal,
// not a change, so the More row keeps reporting the broker actually in use
// until the owner presses Save.
void ui8_mqtt_suggest(const char *host, int port);
void ui8_mqtt_status(const char *txt);   // "looking for a broker...", "found x"
bool ui8_mqtt_is_open(void);
void ui8_mqtt_open(void);
void ui8_mqtt_close(void);

// ---- baby form ----
// grams <= 0 means "not configured", which switches the plausibility band off
// rather than rejecting every weigh-in.
void ui8_set_baby(int grams, int year, int mon, int day);
void ui8_baby_open(void);
void ui8_baby_close(void);

void ui8_rebuild(void);                 // rebuild the screen in the current language
lv_obj_t *ui8_tabview(void);           // the tabview itself (simulator scrolling)
void ui8_show_tab(unsigned idx);        // a UI8_TAB_* id, not a tabview index (sim/testing)

// ---- which tabs exist ----
// Logical ids, stable regardless of what is hidden. The tabview index of a given
// tab shifts as others are hidden, so never use a raw index for these.
enum { UI8_TAB_SCALE = 0, UI8_TAB_LOG, UI8_TAB_GROWTH, UI8_TAB_WEIGHTS,
       UI8_TAB_TODAY, UI8_TAB_TARE, UI8_TAB_MORE, UI8_NTAB };
#define UI8_TAB_BIT(t)   (1u << (t))
// Scale and More are not hideable: Scale is the device's purpose, and hiding
// More would remove the only way to turn anything back on.
#define UI8_TABS_FIXED   (UI8_TAB_BIT(UI8_TAB_SCALE) | UI8_TAB_BIT(UI8_TAB_MORE))
#define UI8_TABS_ALL     ((1u << UI8_NTAB) - 1u)
void     ui8_set_tabs(unsigned mask);   // bitmask of UI8_TAB_BIT(); rebuild to apply
unsigned ui8_tabs(void);

#ifdef __cplusplus
}
#endif
