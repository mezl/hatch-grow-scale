// Hardware-free LVGL 8 UI implementation. See ui8.h. The firmware (esp-appv8) and
// the PC simulator (firmware/sim) both compile this, so they render the same pixels.
//
// Tabs: Scale (weighing + stable + weigh-feed-weigh) · Log (feed/diaper/sleep/pump/
// note) · Growth (trend chart) · Today (counts/timer/last) · More (units/battery/
// device/connectivity). Every action calls back into the app, which logs to HA.
#include "ui8.h"
#include "ui8_i18n.h"
#include "daykey.h"     // reads a weigh-in's stored date key back as a date
#include "dayhist.h"    // the growth record: one weight a day, a year of them
#ifndef UI8_NO_CJK
#include "zhuyin.h"     // 注音 input: what the rename keypad types with
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { CLR_TEAL = 0x00A899, CLR_TEAL_D = 0x0A746A, CLR_INK = 0x0F1B1A,
       CLR_MUTED = 0x53635F, CLR_CARD = 0xFFFFFF, CLR_BG = 0xE6EDEB, CLR_LINE = 0xC4D2CF,
       CLR_AMBER = 0xE8A33D, CLR_OK = 0x1EA672,
       ICON_ON = 0xFFFFFF, ICON_OFF = 0x2E8C86 };
static const int SCR_W = 480, SCR_H = 320, TOPBAR_H = 36;

// Montserrat carries no CJK glyphs, so every label that can hold a translated
// string has to switch face with the language. Digits-only labels (the big
// weight) stay on Montserrat — it is the nicer numeral face and costs nothing.
// UI8_NO_CJK drops the Chinese faces from the image entirely. Shipping them cost
// the device its network: 132 WiFi drop-outs in the 8 h after that flash against
// 0 in the 28 h before, ~30/hour. Cause not yet found, and a scale that keeps
// vanishing from Home Assistant is worse than an English UI — so the translations
// and the font generator stay in the tree, unbuilt, until this is understood.
#ifndef UI8_NO_CJK
LV_FONT_DECLARE(lv_font_cjk_16);
LV_FONT_DECLARE(lv_font_cjk_20);
#endif
#define T(id) ui8_tr(UI8_S_##id)
#ifdef UI8_NO_CJK
static bool zh(void) { return false; }
static const lv_font_t *f16(void) { return &lv_font_montserrat_16; }
static const lv_font_t *f20(void) { return &lv_font_montserrat_20; }
#else
static bool zh(void) { return ui8_lang() == UI8_LANG_ZH_TW; }
static const lv_font_t *f16(void) { return zh() ? &lv_font_cjk_16 : &lv_font_montserrat_16; }
static const lv_font_t *f20(void) { return zh() ? &lv_font_cjk_20 : &lv_font_montserrat_20; }
#endif

// MINIMUM TOUCH TARGET -- a standing design requirement, not a preference.
// Every tappable control is at least 44 px in BOTH width and height, counting
// its ext_click_area halo.
// The panel is 480x320 across 74x49 mm, i.e. 6.5 px/mm, so 44 px is 6.8 mm:
// the smallest control a fingertip lands on first try, and where Apple (44 pt)
// and Material (48 dp) both sit. Three corollaries, all learned on this screen:
//   - When n controls at this size do not fit, change the ARRANGEMENT, not the
//     size. That is why the Tare tab and the Scale tab's Checklist wardrobe are
//     2x2 grids: a fourth tare item did not fit one column.
//   - Never buy height by shrinking the gutter between neighbours. The miss
//     just lands on the next control, which on the Tare tab means subtracting
//     the wrong garment from the baby.
//   - A shorter control with a generous ext_click_area passes the rule, but
//     only where nothing else tappable sits inside that halo.
#define TOUCH_MIN 44

static ui8_cbs_t s_cb;
static int s_units = UI8_G;
static int s_lastG = 0;
static int s_lastRecG = -1;
static bool s_lastStable = false;

static lv_obj_t *g_tabview;
static char s_clock[12] = "";
static lv_obj_t *g_weight, *g_recWeight, *g_status, *g_topWeight, *g_stable, *g_clock;
static lv_obj_t *g_icScale, *g_icWifi, *g_icBle, *g_icPhone;
static lv_obj_t *g_chart;
static lv_chart_series_t *g_chartSer;
static lv_obj_t *g_grSeg, *g_grCap;   // Growth tab: range picker + the line under the chart
static lv_obj_t *g_weightsTab, *g_wlog;   // Weights tab page + recorded-weight list container
static lv_obj_t *g_tareVal[UI8_NTARE], *g_tareChk[UI8_NTARE], *g_tareTotal, *g_tareLive;
// Same three items, mirrored onto the Scale tab as toggles — what the baby has on
// changes every weigh-in, so it should not need a trip to another tab.
static lv_obj_t *g_tareTog[UI8_NTARE], *g_tareTogLbl[UI8_NTARE];
static lv_obj_t *g_wfwBtnLbl, *g_wfwInfo, *g_wfwCancel;
// Scale tab, shared by both layouts: the Tare control (ghost button, its state
// bar and its label), the WFW button itself (its width changes when Cancel
// appears), the "live now" caption, and the checklist tick marks.
static lv_obj_t *g_tareBtn, *g_tareLbl, *g_tareBar, *g_wfwBtn, *g_liveCap;
static lv_obj_t *g_chipTick[UI8_NTARE];   // Checklist only; NULL in Rail
static lv_obj_t *g_layoutSeg;
static int s_layout = UI8_LAYOUT_RAIL;       // the device's default too (app8.cpp)
// The two layouts give Weigh-Feed-Weigh different widths, and Cancel takes its
// space out of that button, so the numbers cannot be compile-time constants.
static int s_wfwW = 160, s_wfwWRun = 104;
static int s_wfwStep = UI8_WFW_IDLE;   // shared by the WFW button and its Cancel
static lv_obj_t *g_battery, *g_devinfo, *g_conn, *g_unitSeg, *g_langSeg;
// The More tab is two pages behind a segmented control: the four things a new
// device has to be told, and the knobs you actually turn. Before the split it
// was one column you had to scroll past Wi-Fi/scale/broker/baby to reach the
// brightness slider. The choice is a file static so it survives ui8_rebuild(),
// which is what a language switch does.
static lv_obj_t *g_moreSeg, *g_morePg[2];
static int s_morePage = 0;
static lv_obj_t *g_bright, *g_brightVal;
static lv_obj_t *g_idle, *g_idleVal;
static lv_obj_t *g_cFeed, *g_cDiaper, *g_cSleep, *g_last, *g_timer, *g_sleepBtnLbl;
static lv_obj_t *g_toast; static lv_timer_t *g_toastTimer;
static lv_obj_t *g_scanSheet, *g_scanList, *g_scanStatus, *g_scanCur;
static lv_obj_t *g_scaleMacLbl;            // the current address, shown on More
static char g_scanMac[UI8_SCAN_MAX][18];   // one stable copy per row for the tap callback
// ---- setup sheets (Wi-Fi, keyboard, broker, baby) ----
// Only ONE sheet is ever up: a sheet that opens another closes itself first and
// is rebuilt from these statics when the second one is dismissed. A stack would
// buy nothing -- the flows are two deep at most -- and would have to survive a
// language switch, which deletes the whole top layer.
static lv_obj_t *g_wfSheet, *g_wfList, *g_wfStatus, *g_wfCur;
static char g_wfSsid[UI8_WIFI_MAX][33];    // stable per-row copy, like g_scanMac
static bool g_wfSec[UI8_WIFI_MAX];         // needs a passphrase
// The four values the More rows show. Held here, not just in their labels: a
// rebuild (language / tab / layout picker) deletes every label, and the app
// pushes these once at boot. The scale's address went blank on every language
// switch for exactly that reason.
static char s_scaleMac[18] = "", s_wifiSsid[33] = "";
static char s_wfPick[33] = "";             // the network whose password is being typed
static lv_obj_t *g_wifiSsidLbl;            // the network name shown on More
static lv_obj_t *g_kbSheet, *g_kbTa;
// ---- the four tare items' names, and the sheet that edits them ----
// "" means "use the built-in, translated name": storing the resolved text
// instead would freeze the item in whatever language it was renamed under.
static char s_tareName[UI8_NTARE][UI8_NAME_MAX + 1];
// The last weight and tick state the app pushed for each item. Held here
// because a rename has to redraw the Tare card AND the Scale chip, and neither
// of those labels is only a name -- the chip reads "Diaper 42".
static int  s_tareG[UI8_NTARE] = { -1, -1, -1, -1 };
static bool s_tareUse[UI8_NTARE];
static lv_obj_t *g_tareNameLbl[UI8_NTARE];
static lv_obj_t *g_rnSheet, *g_rnTa, *g_rnStrip, *g_rnKb, *g_rnCompLbl, *g_rnItemBtn[UI8_NTARE];
static int s_rnItem = -1;
// What the keyboard is collecting, and which sheet to put back when it closes.
enum { KBP_NONE = 0, KBP_WIFI_PASS, KBP_MQ_ADDR, KBP_MQ_USER, KBP_MQ_PASS, KBP_BB_WEIGHT };
enum { KBB_NONE = 0, KBB_WIFI, KBB_MQTT, KBB_BABY };
static int s_kbPurpose = KBP_NONE, s_kbBack = KBB_NONE;
static lv_obj_t *g_mqSheet, *g_mqStatus, *g_mqVal[3];
// host:port as one field. A broker is quoted, written down and typed as one
// string, and folding them halves the rows -- which is what lets the form, its
// status line and its Save button all fit on 320 px without scrolling.
static char s_mqAddr[80] = "", s_mqUser[33] = "", s_mqPass[65] = "";
// ...and what the device is ACTUALLY using. The More rows report the live
// configuration, never the half-finished edit: discovery fills the host field
// the moment it finds a broker, and a user who then closes the form without
// saving must not be told on More that the scale moved to it.
static char s_mqLive[80] = "";
static lv_obj_t *g_mqttLbl;                // the broker shown on More
static lv_obj_t *g_bbSheet, *g_bbWeightVal, *g_bbRoll[3];
static int s_bbG = 0, s_bbY = 1970, s_bbM = 1, s_bbD = 1;          // the form
static int s_bbLiveG = 0, s_bbLiveY = 1970, s_bbLiveM = 1, s_bbLiveD = 1;  // in force
static lv_obj_t *g_babyLbl;                // the birth weight/date shown on More
static lv_obj_t *g_tabChk[UI8_NTAB];        // the More-tab visibility checkboxes
static unsigned s_tabMask = UI8_TABS_ALL;   // which tabs are built
static int8_t   s_tabIdx[UI8_NTAB];         // logical tab id -> tabview index, -1 = hidden

// lv_obj_clean() in ui8_rebuild() deletes every widget on the screen, so EVERY
// pointer below becomes dangling. They used to be reassigned simply because all
// seven tabs were always rebuilt; now that a tab can be hidden, the ones it owns
// would keep pointing at freed objects and the NULL guards in the setters would
// not catch it. Null the lot before rebuilding — one place, so a new widget
// cannot be forgotten.
static void widgets_forget(void) {
  g_weight = g_recWeight = g_status = g_topWeight = g_stable = g_clock = NULL;
  g_icScale = g_icWifi = g_icBle = g_icPhone = NULL;
  g_chart = NULL; g_chartSer = NULL; g_grSeg = g_grCap = NULL;
  g_weightsTab = g_wlog = NULL;
  g_tareTotal = g_tareLive = NULL;
  for (int i = 0; i < UI8_NTARE; i++) {
    g_tareVal[i] = g_tareChk[i] = g_tareTog[i] = g_tareTogLbl[i] = NULL;
    g_tareNameLbl[i] = g_rnItemBtn[i] = NULL;
  }
  g_wfwBtnLbl = g_wfwInfo = g_wfwCancel = NULL;
  g_tareBtn = g_tareLbl = g_tareBar = g_wfwBtn = g_liveCap = g_layoutSeg = NULL;
  for (int i = 0; i < UI8_NTARE; i++) g_chipTick[i] = NULL;
  g_battery = g_devinfo = g_conn = g_unitSeg = g_langSeg = NULL;
  g_moreSeg = g_morePg[0] = g_morePg[1] = NULL;
  g_bright = g_brightVal = g_idle = g_idleVal = NULL;
  g_cFeed = g_cDiaper = g_cSleep = g_last = g_timer = g_sleepBtnLbl = NULL;
  g_toast = NULL; g_toastTimer = NULL;
  g_scaleMacLbl = g_wifiSsidLbl = g_mqttLbl = g_babyLbl = NULL;
  g_tabview = NULL;
  for (int i = 0; i < UI8_NTAB; i++) g_tabChk[i] = NULL;
}
unsigned ui8_tabs(void) { return s_tabMask; }
int  ui8_layout(void) { return s_layout; }
void ui8_set_layout(int l) { s_layout = (l == UI8_LAYOUT_RAIL) ? UI8_LAYOUT_RAIL
                                                              : UI8_LAYOUT_CHECKLIST; }
void ui8_set_tabs(unsigned mask) { s_tabMask = (mask | UI8_TABS_FIXED) & UI8_TABS_ALL; }

// ---------- helpers ----------
static void fmt_weight(int g, char *b, size_t n) {
  switch (s_units) {
    case UI8_KG: snprintf(b, n, "%.2f kg", g / 1000.0); break;
    case UI8_LB: snprintf(b, n, "%.2f lb", g / 453.59237); break;
    case UI8_OZ: snprintf(b, n, "%.1f oz", g / 28.349523125); break;
    case UI8_LBOZ: {
      double oz = g / 28.349523125;
      int lb = (int)(oz / 16.0);
      double rem = oz - lb * 16.0;
      snprintf(b, n, "%d lb %.1f oz", lb, rem);
      break;
    }
    default:     snprintf(b, n, "%d g", g); break;
  }
}
// The same number with no unit on it, for the Growth chart's Y axis. The unit
// is spelled out once in the caption underneath; "11 lb 7.2 oz" repeated five
// times down the side of the plot is not a label, it is a wall.
static void fmt_axis(int g, char *b, size_t n) {
  switch (s_units) {
    case UI8_KG:   snprintf(b, n, "%.2f", g / 1000.0); break;
    case UI8_LB:
    case UI8_LBOZ: snprintf(b, n, "%.1f", g / 453.59237); break;
    case UI8_OZ:   snprintf(b, n, "%.0f", g / 28.349523125); break;
    default:       snprintf(b, n, "%d", g); break;
  }
}
static lv_obj_t *card(lv_obj_t *par) {          // a white rounded panel
  lv_obj_t *c = lv_obj_create(par);
  lv_obj_set_style_bg_color(c, lv_color_hex(CLR_CARD), 0);
  lv_obj_set_style_border_width(c, 0, 0);
  lv_obj_set_style_radius(c, 10, 0);
  lv_obj_set_style_pad_all(c, 8, 0);
  lv_obj_clear_flag(c, LV_OBJ_FLAG_SCROLLABLE);
  return c;
}
static lv_obj_t *label(lv_obj_t *par, const char *txt, uint32_t color, const lv_font_t *font) {
  lv_obj_t *l = lv_label_create(par); lv_label_set_text(l, txt);
  lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
  if (font) lv_obj_set_style_text_font(l, font, 0);
  return l;
}
// a pill button; returns the button, *out_lbl (if non-NULL) gets its label
static lv_obj_t *pill(lv_obj_t *par, const char *txt, uint32_t bg, uint32_t fg,
                      lv_event_cb_t cb, void *user, lv_obj_t **out_lbl) {
  lv_obj_t *b = lv_btn_create(par);
  lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
  lv_obj_set_style_radius(b, 8, 0);
  lv_obj_set_style_shadow_width(b, 0, 0);
  if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, user);
  lv_obj_t *l = lv_label_create(b); lv_label_set_text(l, txt); lv_obj_center(l);
  lv_obj_set_style_text_color(l, lv_color_hex(fg), 0);
  if (out_lbl) *out_lbl = l;
  return b;
}

// ---------- event trampolines ----------
static void ev_rn_open(lv_event_t *e);    // defined with the rename sheet, used by Tare and More
static void ev_tare_tog(lv_event_t *e);   // defined with the Tare tab, used by the Scale tab
static void ev_scan_open(lv_event_t *e);  // defined with the picker sheet, used by More
static void ev_wifi_open(lv_event_t *e);  // likewise: the three setup sheets are defined
static void ev_mqtt_open(lv_event_t *e);  // below, next to each other, but every one of
static void ev_baby_open(lv_event_t *e);  // them is reached from a row on the More tab
static void ev_morepage(lv_event_t *e) { ui8_more_page((int)(intptr_t)lv_event_get_user_data(e)); }
static void ev_growth(lv_event_t *e) {
  const int r = (int)(intptr_t)lv_event_get_user_data(e);
  ui8_growth_range(r);
  // The app persists it, so the tab reopens on the range last looked at
  // even after a power cycle. ui8_growth_range() itself stays silent so
  // the app can restore the stored value without writing it straight
  // back, and so the simulator can drive the picker without a host.
  if (s_cb.on_growth_range) s_cb.on_growth_range(r);
}
static void ev_lang(lv_event_t *e) { int l = (int)(intptr_t)lv_event_get_user_data(e);
                                     if (s_cb.on_lang) s_cb.on_lang(l); }
static void ev_layout(lv_event_t *e) { int l = (int)(intptr_t)lv_event_get_user_data(e);
                                       if (s_cb.on_layout) s_cb.on_layout(l); }
static void ev_record(lv_event_t *e) { (void)e; if (s_cb.on_record) s_cb.on_record(); }
static void ev_units(lv_event_t *e) {
  int u = (int)(intptr_t)lv_event_get_user_data(e);
  ui8_set_units(u);
  if (s_cb.on_units) s_cb.on_units(u);
}
static void ev_wfw(lv_event_t *e) {                 // one button cycles the WFW state machine
  (void)e;
  s_wfwStep = (s_wfwStep == UI8_WFW_STARTED) ? UI8_WFW_DONE : UI8_WFW_STARTED;
  if (s_wfwStep == UI8_WFW_DONE) { if (s_cb.on_wfw) s_cb.on_wfw(UI8_WFW_DONE); s_wfwStep = UI8_WFW_IDLE; }
  else                           { if (s_cb.on_wfw) s_cb.on_wfw(UI8_WFW_STARTED); }
}
// Abandon a feed in progress. Without this a mis-tapped start is stuck: the only
// way out was to "End feed" and log a bogus intake, which then has to be undone
// in HA. Only visible while a feed is actually running.
static void ev_wfw_cancel(lv_event_t *e) {
  (void)e;
  s_wfwStep = UI8_WFW_IDLE;
  if (s_cb.on_wfw) s_cb.on_wfw(UI8_WFW_IDLE);
}
static void ev_log(lv_event_t *e) {                 // packed (type<<8 | arg) in user data
  int packed = (int)(intptr_t)lv_event_get_user_data(e);
  if (s_cb.on_log) s_cb.on_log(packed >> 8, packed & 0xFF);
}
static void ev_sleep(lv_event_t *e) {
  (void)e; static bool running = false; running = !running;
  lv_label_set_text(g_sleepBtnLbl, running ? T(OPT_STOP_SLP) : T(OPT_START_SLP));
  if (s_cb.on_sleep_toggle) s_cb.on_sleep_toggle(running);
}
static void ev_brightness(lv_event_t *e) {
  int pct = (int)lv_slider_get_value(lv_event_get_target(e));
  if (g_brightVal) { char b[8]; snprintf(b, sizeof(b), "%d%%", pct); lv_label_set_text(g_brightVal, b); }
  if (s_cb.on_brightness) s_cb.on_brightness(pct);
}
static void fmt_idle(int min, char *b, size_t n) {   // 31 (slider max) = "Never sleep"
  if (min >= 31) snprintf(b, n, "%s", T(M_NEVER)); else snprintf(b, n, "%d min", min);
}
static void ev_idle(lv_event_t *e) {
  int min = (int)lv_slider_get_value(lv_event_get_target(e));
  if (g_idleVal) { char b[12]; fmt_idle(min, b, sizeof(b)); lv_label_set_text(g_idleVal, b); }
  if (s_cb.on_idle) s_cb.on_idle(min);
}
static void ev_tabchk(lv_event_t *e) {
  const int t = (int)(intptr_t)lv_event_get_user_data(e);
  const bool on = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
  unsigned m = s_tabMask;
  if (on) m |= UI8_TAB_BIT(t); else m &= ~UI8_TAB_BIT(t);
  m |= UI8_TABS_FIXED;
  if (m == s_tabMask) return;
  s_tabMask = m;
  // Rebuilding deletes the checkbox whose click we are handling, so the caller
  // defers it to the main loop — the same dance the language picker does.
  if (s_cb.on_tabs) s_cb.on_tabs(m);
}
#define LOGARG(type, arg) ((void *)(intptr_t)(((type) << 8) | ((arg) & 0xFF)))

// ---------- top bar ----------
static lv_obj_t *mkIcon(lv_obj_t *par, const char *sym) {
  lv_obj_t *l = lv_label_create(par); lv_label_set_text(l, sym);
  lv_obj_set_style_text_color(l, lv_color_hex(ICON_OFF), 0);
  return l;
}
static void build_topbar(lv_obj_t *scr) {
  lv_obj_t *tb = lv_obj_create(scr); lv_obj_remove_style_all(tb);
  lv_obj_set_pos(tb, 0, 0); lv_obj_set_size(tb, SCR_W, TOPBAR_H);
  lv_obj_set_style_bg_color(tb, lv_color_hex(CLR_TEAL), 0); lv_obj_set_style_bg_opa(tb, LV_OPA_COVER, 0);
  lv_obj_set_style_pad_hor(tb, 12, 0); lv_obj_clear_flag(tb, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_t *ic = lv_obj_create(tb); lv_obj_remove_style_all(ic);
  lv_obj_set_size(ic, LV_SIZE_CONTENT, TOPBAR_H); lv_obj_align(ic, LV_ALIGN_LEFT_MID, 0, 0);
  lv_obj_set_flex_flow(ic, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(ic, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_column(ic, 14, 0);
  g_icScale = mkIcon(ic, LV_SYMBOL_DOWNLOAD); g_icWifi = mkIcon(ic, LV_SYMBOL_WIFI);
  g_icBle = mkIcon(ic, LV_SYMBOL_BLUETOOTH); g_icPhone = mkIcon(ic, LV_SYMBOL_CALL);
  g_topWeight = label(tb, "-- g", 0xFFFFFF, &lv_font_montserrat_20);
  lv_obj_align(g_topWeight, LV_ALIGN_RIGHT_MID, 0, 0);
  // Wall clock in the middle of the top bar: that space was empty, so the clock
  // costs nothing on the Scale tab, which is already down to 4 px of slack.
  // 28 px (line height 36 = TOPBAR_H exactly) so it reads from across the room;
  // always Montserrat, never the CJK face -- "10:42 PM" is pure ASCII and the
  // Latin glyphs in the fallback chain are the narrower Droid ones.
  g_clock = label(tb, "", 0xFFFFFF, &lv_font_montserrat_28);
  lv_obj_align(g_clock, LV_ALIGN_CENTER, 0, 0);
}

// ---------- Scale tab: shared between the two layouts ----------
// Both layouts put a lot of small type in narrow columns, so the secondary text
// drops to 14 px in English. There is no CJK face below 16, so Chinese stays.
static const lv_font_t *fsmall(void) { return zh() ? f16() : &lv_font_montserrat_14; }

// A fixed-size, absolutely positioned label. Never LV_SIZE_CONTENT: a
// content-sized label re-runs its parent's layout every time a digit changes
// the text width, and a re-layout invalidates the whole tab — a full-screen
// repaint, ~45 ms of SPI, several times a second under a moving baby. Fixed
// boxes keep each update a local repaint.
static lv_obj_t *flabel(lv_obj_t *par, int x, int y, int w, int h, uint32_t color,
                        const lv_font_t *font, lv_text_align_t al) {
  lv_obj_t *l = label(par, "", color, font);
  lv_obj_set_pos(l, x, y); lv_obj_set_size(l, w, h);
  lv_obj_set_style_text_align(l, al, 0);
  lv_label_set_long_mode(l, LV_LABEL_LONG_CLIP);
  return l;
}

// ---------- Tare: one button, four states, no long press ----------
// A press on the glass pushes on the load cell, so the zero is NEVER taken at
// the moment of touch. A tap only ARMS it; app8.cpp latches the zero once the
// reading has held within +/-3 g for 1.2 s, i.e. after the finger is gone. That
// deferral has always been there (app8.cpp on_tare / the stableNow gate in
// loop) — it was just invisible. This makes it visible, cancellable, and
// reversible. A long press would be the WORST possible gesture here: it is the
// longest disturbance you can apply to the thing you are trying to zero.
//
//   READY    ghost outline, "Tare"           a tap arms the zero
//   WAIT     "Cancel" + a filling bar        hands off; tapping aborts
//   BLOCKED  dimmed and inert                something heavy is on the pad
//   UNDO     teal "Undo zero", draining bar  10 s to take the last zero back
//
// BLOCKED is the mis-tap fix: above TARE_BLOCK_G the only thing on the pad is
// the baby, so the button does not arm at all and says why — no press duration,
// no confirm step. UNDO is the backstop for everything lighter, where taring is
// a legitimate thing to want: a zero taken by accident on a towel is one tap
// from being restored, with the baby left where it is.
#define TARE_BLOCK_G 1500

static int s_tareSt = UI8_TARE_ST_READY;
static uint32_t s_tareFg, s_tareBorder;

static void ev_tare_btn(lv_event_t *e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  switch (s_tareSt) {
    case UI8_TARE_ST_READY:   if (s_cb.on_tare)         s_cb.on_tare();         break;
    case UI8_TARE_ST_WAIT:    if (s_cb.on_tare_cancel)  s_cb.on_tare_cancel();  break;
    case UI8_TARE_ST_UNDO:    if (s_cb.on_tare_undo)    s_cb.on_tare_undo();    break;
    case UI8_TARE_ST_BLOCKED: if (s_cb.on_tare_blocked) s_cb.on_tare_blocked(); break;
    default: break;
  }
}

void ui8_tare_state(int st, int pct) {
  if (!g_tareBtn || !g_tareLbl) return;
  if (st != s_tareSt) {
    s_tareSt = st;
    lv_label_set_text(g_tareLbl, st == UI8_TARE_ST_WAIT ? T(BTN_CANCEL)
                               : st == UI8_TARE_ST_UNDO ? T(BTN_UNDO_TARE)
                                                        : T(BTN_TARE));
    const bool undo = (st == UI8_TARE_ST_UNDO);
    lv_obj_set_style_text_color(g_tareLbl, lv_color_hex(undo ? CLR_TEAL_D : s_tareFg), 0);
    lv_obj_set_style_border_color(g_tareBtn, lv_color_hex(undo ? CLR_TEAL : s_tareBorder), 0);
    // Dimming the whole control is what reads as "inert" — no new glyph to
    // learn, and it cannot be confused with the other three states.
    lv_obj_set_style_opa(g_tareBtn, st == UI8_TARE_ST_BLOCKED ? LV_OPA_40 : LV_OPA_COVER, 0);
  }
  if (g_tareBar) {
    const bool bar = (st == UI8_TARE_ST_WAIT || st == UI8_TARE_ST_UNDO);
    lv_obj_set_style_bg_opa(g_tareBar, bar ? LV_OPA_COVER : LV_OPA_TRANSP, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(g_tareBar, bar ? LV_OPA_COVER : LV_OPA_TRANSP, 0);   // the track
    lv_obj_set_style_bg_color(g_tareBar,
        lv_color_hex(st == UI8_TARE_ST_UNDO ? CLR_TEAL : CLR_MUTED), LV_PART_INDICATOR);
    lv_bar_set_value(g_tareBar, pct < 0 ? 0 : pct > 100 ? 100 : pct, LV_ANIM_OFF);
  }
}

// Ghost button (border only) with a 4 px state bar along its bottom edge. A bar
// filling the whole button just greys the label out and reads as "disabled",
// which is the one thing WAIT and UNDO are not.
static lv_obj_t *tare_button(lv_obj_t *par, int w, int h, uint32_t fg, uint32_t border) {
  s_tareFg = fg; s_tareBorder = border; s_tareSt = UI8_TARE_ST_READY;
  lv_obj_t *b = lv_btn_create(par);
  lv_obj_remove_style_all(b);
  lv_obj_set_size(b, w, h);
  lv_obj_set_style_radius(b, 10, 0);
  lv_obj_set_style_border_width(b, 1, 0);
  lv_obj_set_style_border_color(b, lv_color_hex(border), 0);
  lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
  lv_obj_set_style_bg_color(b, lv_color_hex(CLR_TEAL), LV_STATE_PRESSED);
  lv_obj_set_style_bg_opa(b, LV_OPA_20, LV_STATE_PRESSED);
  lv_obj_set_ext_click_area(b, 6);
  lv_obj_add_event_cb(b, ev_tare_btn, LV_EVENT_CLICKED, NULL);
  g_tareBar = lv_bar_create(b);
  lv_obj_remove_style_all(g_tareBar);
  lv_obj_set_size(g_tareBar, w - 16, 4);
  lv_obj_align(g_tareBar, LV_ALIGN_BOTTOM_MID, 0, -6);
  lv_obj_set_style_radius(g_tareBar, 2, 0);
  lv_obj_set_style_radius(g_tareBar, 2, LV_PART_INDICATOR);
  lv_obj_set_style_bg_color(g_tareBar, lv_color_hex(CLR_LINE), 0);
  lv_obj_set_style_bg_opa(g_tareBar, LV_OPA_TRANSP, 0);
  lv_obj_set_style_bg_color(g_tareBar, lv_color_hex(CLR_MUTED), LV_PART_INDICATOR);
  lv_obj_set_style_bg_opa(g_tareBar, LV_OPA_TRANSP, LV_PART_INDICATOR);
  lv_bar_set_range(g_tareBar, 0, 100); lv_bar_set_value(g_tareBar, 0, LV_ANIM_OFF);
  lv_obj_clear_flag(g_tareBar, LV_OBJ_FLAG_CLICKABLE);
  g_tareLbl = label(b, T(BTN_TARE), fg, f16()); lv_obj_center(g_tareLbl);
  g_tareBtn = b;
  return b;
}

// A wardrobe chip. Lit = that item's weight is being subtracted. Lit chips are a
// TINT, not solid teal: on this screen solid teal means "the action", and only
// Record gets it. State is a pale fill, a teal rule and teal text.
#define CHIP_ON_FG  CLR_TEAL_D
#define CHIP_OFF_FG CLR_MUTED
static lv_obj_t *chip_tog(lv_obj_t *par, int i, const char *nm) {
  lv_obj_t *b = pill(par, nm, CLR_CARD, CHIP_OFF_FG, ev_tare_tog, (void *)(intptr_t)i,
                     &g_tareTogLbl[i]);
  lv_obj_set_style_radius(b, 10, 0);
  lv_obj_set_ext_click_area(b, 4);
  lv_obj_add_flag(b, LV_OBJ_FLAG_CHECKABLE);
  lv_obj_set_style_border_width(b, 2, 0);
  lv_obj_set_style_border_color(b, lv_color_hex(CLR_LINE), 0);
  lv_obj_set_style_bg_color(b, lv_color_hex(CLR_TEAL), LV_STATE_CHECKED);
  lv_obj_set_style_bg_opa(b, LV_OPA_30, LV_STATE_CHECKED);
  lv_obj_set_style_border_color(b, lv_color_hex(CLR_TEAL), LV_STATE_CHECKED);
  g_tareTog[i] = b;
  return b;
}
// The item names lived in four separate array literals -- the two Scale layouts,
// the Tare tab's rows, and the label refresh. A fourth item had to be added to
// all four or the arrays went short, so they read from one table now.
static const char *tare_name_default(int i) {
  switch (i) {
    case UI8_TARE_DIAPER:  return T(ITEM_DIAPER);
    case UI8_TARE_CLOTHES: return T(ITEM_CLOTHES);
    case UI8_TARE_SWADDLE: return T(ITEM_SWADDLE);
    case UI8_TARE_GLOVES:  return T(ITEM_GLOVES);
  }
  return "";
}
// What the item is called now: what the household typed, or the built-in name
// in the current language if it has not been renamed.
static const char *tare_name(int i) {
  if (i >= 0 && i < UI8_NTARE && s_tareName[i][0]) return s_tareName[i];
  return tare_name_default(i);
}
// A name typed on the device follows the STRING, not the language picker: the
// English UI's f16() is Montserrat, which has no CJK, and 尿布 under it is two
// tofu boxes. Anything non-ASCII is drawn with the CJK face whatever the UI
// language is -- the same rule the language endonyms on More already use.
static const lv_font_t *name_font(const char *s) {
#ifndef UI8_NO_CJK
  for (const unsigned char *p = (const unsigned char *)s; p && *p; p++)
    if (*p > 0x7F) return &lv_font_cjk_16;
#else
  (void)s;
#endif
  return f16();
}
// Checklist draws a tick in each row; Rail has no tick and leaves the slot NULL.
static void chip_sync(int item, bool use) {
  if (g_chipTick[item])
    lv_obj_set_style_text_color(g_chipTick[item], lv_color_hex(use ? CLR_TEAL : CLR_LINE), 0);
}

// ---------- Scale tab ----------
// Two layouts, picked on the More tab and switched by a rebuild. Both share one
// 12 | 456 | 12 grid with 8 px gutters, and in both only Record is solid teal:
// before this there were five solid teal blocks competing on one screen.
// Everything per-sample is a flabel() with a fixed box, so a changing digit
// repaints its own rectangle instead of relaying out the tab.

// CHECKLIST — measurement card left, wardrobe as a vertical checklist right,
// actions along the bottom. "Which of these is being subtracted" is a list
// question, not a row of pills. Tare sits in the card's top-right corner: the
// one spot with nothing frequently tapped within 100 px, and 130 px from Record.
static void build_scale_checklist(lv_obj_t *t) {
  const int GX = 12, GW = 456, GAP = 8;
  const int CW = 296, LW = GW - CW - GAP;      // card 296, list 152
  const int LX = GX + CW + GAP;                // 316
  const int TOP_H = 166;                       // y 8..174; actions below
  s_wfwW = 160; s_wfwWRun = 104;

  lv_obj_t *c = lv_obj_create(t); lv_obj_remove_style_all(c);
  lv_obj_set_pos(c, GX, 8); lv_obj_set_size(c, CW, TOP_H);
  lv_obj_set_style_bg_color(c, lv_color_hex(CLR_CARD), 0);
  lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(c, 12, 0);
  lv_obj_clear_flag(c, LV_OBJ_FLAG_SCROLLABLE);
  g_stable    = flabel(c, 16, 14, 160, 18, CLR_OK, f16(), LV_TEXT_ALIGN_LEFT);
  lv_label_set_text(g_stable, LV_SYMBOL_MINUS " ");
  g_recWeight = flabel(c, 14, 44, CW - 28, 52, CLR_INK, &lv_font_montserrat_48, LV_TEXT_ALIGN_LEFT);
  lv_label_set_text(g_recWeight, "-- g");
  g_status    = flabel(c, 15, 103, CW - 22, 18, CLR_MUTED, fsmall(), LV_TEXT_ALIGN_LEFT);
  lv_label_set_text(g_status, T(ST_CONNECTING));
  g_wfwInfo   = flabel(c, 15, 103, CW - 22, 18, CLR_AMBER, fsmall(), LV_TEXT_ALIGN_LEFT);
  lv_obj_add_flag(g_wfwInfo, LV_OBJ_FLAG_HIDDEN);
  lv_obj_t *hr = lv_obj_create(c); lv_obj_remove_style_all(hr);
  lv_obj_set_pos(hr, 16, 129); lv_obj_set_size(hr, CW - 32, 1);
  lv_obj_set_style_bg_color(hr, lv_color_hex(CLR_LINE), 0);
  lv_obj_set_style_bg_opa(hr, LV_OPA_COVER, 0);
  // the pad row under the rule, set like a table row: caption left, value right
  g_liveCap = flabel(c, 16, zh() ? 141 : 140, 120, 18, CLR_MUTED, f16(), LV_TEXT_ALIGN_LEFT);
  lv_obj_set_style_text_opa(g_liveCap, LV_OPA_70, 0);
  lv_label_set_text(g_liveCap, T(LBL_LIVE));
  g_weight  = flabel(c, CW - 16 - 130, 137, 130, 22, CLR_MUTED, &lv_font_montserrat_20,
                     LV_TEXT_ALIGN_RIGHT);
  lv_label_set_text(g_weight, "-- g");
  lv_obj_t *tb = tare_button(c, 112, TOUCH_MIN, CLR_MUTED, CLR_LINE);
  lv_obj_set_pos(tb, CW - 14 - 112, 12);

  { // 2x2. Four items stacked in this 152 px column gave 37 px rows, under the
    // TOUCH_MIN floor; two columns give 80 px ones. The chips lose their tick
    // and their room for one-line text, so the name sits over the grams and the
    // lit tint alone carries state -- which is how Rail has always shown it.
    const int cg = 6;
    const int cw = (LW - cg) / 2, ch = (TOP_H - cg) / 2;   // 73 x 80
    for (int i = 0; i < UI8_NTARE; i++) {
      lv_obj_t *b = chip_tog(t, i, tare_name(i));
      lv_obj_set_pos(b, LX + (i % 2) * (cw + cg), 8 + (i / 2) * (ch + cg));
      lv_obj_set_size(b, cw, ch);
      lv_obj_set_style_text_align(g_tareTogLbl[i], LV_TEXT_ALIGN_CENTER, 0);
    }
  }

  g_wfwBtn = pill(t, T(BTN_WFW), CLR_AMBER, 0xFFFFFF, ev_wfw, NULL, &g_wfwBtnLbl);
  lv_obj_set_pos(g_wfwBtn, GX, 8 + TOP_H + GAP);
  lv_obj_set_size(g_wfwBtn, s_wfwW, 52);
  lv_obj_set_style_radius(g_wfwBtn, 12, 0);
  if (!zh()) lv_obj_set_style_text_font(g_wfwBtnLbl, &lv_font_montserrat_14, 0);
  g_wfwCancel = pill(t, LV_SYMBOL_CLOSE, CLR_CARD, CLR_TEAL_D, ev_wfw_cancel, NULL, NULL);
  lv_obj_set_pos(g_wfwCancel, GX + s_wfwWRun + GAP, 8 + TOP_H + GAP);
  lv_obj_set_size(g_wfwCancel, s_wfwW - s_wfwWRun - GAP, 52);
  lv_obj_set_style_radius(g_wfwCancel, 12, 0);
  lv_obj_set_style_border_width(g_wfwCancel, 2, 0);
  lv_obj_set_style_border_color(g_wfwCancel, lv_color_hex(CLR_LINE), 0);
  lv_obj_add_flag(g_wfwCancel, LV_OBJ_FLAG_HIDDEN);
  lv_obj_t *br = pill(t, T(BTN_RECORD), CLR_TEAL, 0xFFFFFF, ev_record, NULL, NULL);
  lv_obj_set_pos(br, GX + s_wfwW + GAP, 8 + TOP_H + GAP);
  lv_obj_set_size(br, GW - s_wfwW - GAP, 52);
  lv_obj_set_style_radius(br, 12, 0);
  lv_obj_set_style_text_font(lv_obj_get_child(br, 0), f20(), 0);
}

// RAIL — the screen is landscape, so use it that way: the reading on the left,
// a rail of actions down the right edge where a right thumb lands while the
// left arm holds the baby. Record is a tall tile, the biggest target on the
// device. Tare goes in the card's BOTTOM-LEFT, diagonally opposite Record.
static void build_scale_rail(lv_obj_t *t) {
  const int GX = 12, GW = 456, RAIL = 148, GAP = 8;
  const int CW = GW - RAIL - GAP;              // 300: the measurement card
  const int RX = GX + CW + GAP;                // 320: the rail
  const int TOP_H = 174;                       // y 8..182; chips below
  s_wfwW = 148; s_wfwWRun = 92;

  lv_obj_t *c = lv_obj_create(t); lv_obj_remove_style_all(c);
  lv_obj_set_pos(c, GX, 8); lv_obj_set_size(c, CW, TOP_H);
  lv_obj_set_style_bg_color(c, lv_color_hex(CLR_CARD), 0);
  lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(c, 12, 0);
  lv_obj_clear_flag(c, LV_OBJ_FLAG_SCROLLABLE);
  g_stable    = flabel(c, 16, 12, 200, 18, CLR_OK, f16(), LV_TEXT_ALIGN_LEFT);
  lv_label_set_text(g_stable, LV_SYMBOL_MINUS " ");
  g_recWeight = flabel(c, 14, 32, CW - 28, 52, CLR_INK, &lv_font_montserrat_48, LV_TEXT_ALIGN_LEFT);
  lv_label_set_text(g_recWeight, "-- g");
  g_status    = flabel(c, 15, 88, CW - 22, 18, CLR_MUTED, fsmall(), LV_TEXT_ALIGN_LEFT);
  lv_label_set_text(g_status, T(ST_CONNECTING));
  g_wfwInfo   = flabel(c, 15, 88, CW - 22, 18, CLR_AMBER, fsmall(), LV_TEXT_ALIGN_LEFT);
  lv_obj_add_flag(g_wfwInfo, LV_OBJ_FLAG_HIDDEN);
  // The live row sits wholly BELOW the rule: Tare used to start at y 116, so the
  // rule at 120 ran through its top edge. Row = TOUCH_MIN, 8 px off the card foot.
  const int ROW_Y = TOP_H - 8 - TOUCH_MIN;     // 122..166
  lv_obj_t *hr = lv_obj_create(c); lv_obj_remove_style_all(hr);
  lv_obj_set_pos(hr, 16, ROW_Y - 8); lv_obj_set_size(hr, CW - 32, 1);
  lv_obj_set_style_bg_color(hr, lv_color_hex(CLR_LINE), 0);
  lv_obj_set_style_bg_opa(hr, LV_OPA_COVER, 0);
  lv_obj_t *tb = tare_button(c, 112, TOUCH_MIN, CLR_MUTED, CLR_LINE);
  lv_obj_set_pos(tb, 14, ROW_Y);
  g_weight  = flabel(c, CW - 14 - 110, ROW_Y + 13, 110, 22, CLR_MUTED,
                     &lv_font_montserrat_20, LV_TEXT_ALIGN_RIGHT);
  lv_label_set_text(g_weight, "-- g");
  g_liveCap = flabel(c, CW - 14 - 110 - 8 - 60, ROW_Y + 16, 60, 18, CLR_MUTED, f16(),
                     LV_TEXT_ALIGN_RIGHT);
  lv_obj_set_style_text_opa(g_liveCap, LV_OPA_70, 0);
  lv_label_set_text(g_liveCap, T(ST_LIVE));

  lv_obj_t *br = pill(t, "", CLR_TEAL, 0xFFFFFF, ev_record, NULL, NULL);
  lv_obj_set_pos(br, RX, 8); lv_obj_set_size(br, RAIL, TOP_H - GAP - 56);   // 110 tall
  lv_obj_set_style_radius(br, 12, 0);
  { lv_obj_t *ic = label(br, LV_SYMBOL_OK, 0xFFFFFF, &lv_font_montserrat_28);
    lv_obj_align(ic, LV_ALIGN_CENTER, 0, -18);
    lv_obj_t *tx = lv_obj_get_child(br, 0); lv_label_set_text(tx, T(BTN_RECORD));
    lv_obj_set_style_text_font(tx, f20(), 0); lv_obj_align(tx, LV_ALIGN_CENTER, 0, 16); }
  g_wfwBtn = pill(t, T(BTN_WFW), CLR_AMBER, 0xFFFFFF, ev_wfw, NULL, &g_wfwBtnLbl);
  lv_obj_set_pos(g_wfwBtn, RX, 8 + TOP_H - 56); lv_obj_set_size(g_wfwBtn, s_wfwW, 56);
  lv_obj_set_style_radius(g_wfwBtn, 12, 0);
  if (!zh()) lv_obj_set_style_text_font(g_wfwBtnLbl, &lv_font_montserrat_14, 0);
  g_wfwCancel = pill(t, LV_SYMBOL_CLOSE, CLR_CARD, CLR_TEAL_D, ev_wfw_cancel, NULL, NULL);
  lv_obj_set_pos(g_wfwCancel, RX + s_wfwWRun + GAP, 8 + TOP_H - 56);
  lv_obj_set_size(g_wfwCancel, s_wfwW - s_wfwWRun - GAP, 56);
  lv_obj_set_style_radius(g_wfwCancel, 12, 0);
  lv_obj_set_style_border_width(g_wfwCancel, 2, 0);
  lv_obj_set_style_border_color(g_wfwCancel, lv_color_hex(CLR_LINE), 0);
  lv_obj_add_flag(g_wfwCancel, LV_OBJ_FLAG_HIDDEN);

  { // One row of four, 108 px each -- wide enough for "Clothes 118" on a single
    // line, which is why Rail keeps the strip and only Checklist goes 2x2.
    // 52 px tall, not TOUCH_MIN: 8 + card + GAP + 52 is exactly the 242 px of
    // tab, so the last 8 px go into the target instead of sitting empty.
    const int gap = 8, w = (GW - (UI8_NTARE - 1) * gap) / UI8_NTARE;   // 108
    const int h = 242 - (8 + TOP_H + GAP);                             // 52
    for (int i = 0; i < UI8_NTARE; i++) {
      lv_obj_t *b = chip_tog(t, i, tare_name(i));
      lv_obj_set_pos(b, GX + i * (w + gap), 8 + TOP_H + GAP);
      lv_obj_set_size(b, w, h);
    }
  }
}

static void build_scale(lv_obj_t *t) {
  lv_obj_set_style_pad_all(t, 0, 0);
  lv_obj_clear_flag(t, LV_OBJ_FLAG_SCROLLABLE);
  if (s_layout == UI8_LAYOUT_RAIL) build_scale_rail(t);
  else                             build_scale_checklist(t);
}

// ---------- Log tab ----------
static void log_section(lv_obj_t *par, const char *title) {
  label(par, title, CLR_MUTED, f16());
}
static lv_obj_t *btn_row(lv_obj_t *par) {
  lv_obj_t *r = lv_obj_create(par); lv_obj_remove_style_all(r);
  lv_obj_set_size(r, lv_pct(100), LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_column(r, 8, 0); lv_obj_set_style_pad_bottom(r, 4, 0);
  return r;
}
static void chip(lv_obj_t *par, const char *txt, int type, int arg) {
  lv_obj_t *b = pill(par, txt, CLR_CARD, CLR_TEAL_D, ev_log, LOGARG(type, arg), NULL);
  lv_obj_set_height(b, 34); lv_obj_set_style_pad_hor(b, 12, 0);
  lv_obj_set_style_border_width(b, 1, 0); lv_obj_set_style_border_color(b, lv_color_hex(CLR_LINE), 0);
}
static void build_log(lv_obj_t *t) {
  lv_obj_set_flex_flow(t, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_all(t, 6, 0); lv_obj_set_style_pad_row(t, 0, 0);

  log_section(t, T(SEC_FEEDING));
  lv_obj_t *r1 = btn_row(t);
  chip(r1, T(OPT_LEFT), UI8_FEED, UI8_LEFT); chip(r1, T(OPT_RIGHT), UI8_FEED, UI8_RIGHT);
  chip(r1, T(OPT_BOTH), UI8_FEED, UI8_BOTHSIDE); chip(r1, T(OPT_BOTTLE), UI8_FEED, UI8_BOTTLE);

  log_section(t, T(SEC_DIAPER));
  lv_obj_t *r2 = btn_row(t);
  chip(r2, T(OPT_WET), UI8_DIAPER, UI8_WET); chip(r2, T(OPT_DIRTY), UI8_DIAPER, UI8_DIRTY);
  chip(r2, T(OPT_WET_DIRTY), UI8_DIAPER, UI8_BOTH);

  log_section(t, T(SEC_SLEEP));
  lv_obj_t *r3 = btn_row(t);
  lv_obj_t *sb = pill(r3, T(OPT_START_SLP), CLR_TEAL, 0xFFFFFF, ev_sleep, NULL, &g_sleepBtnLbl);
  lv_obj_set_height(sb, 34); lv_obj_set_style_pad_hor(sb, 12, 0);
  chip(r3, T(OPT_PUMP_L), UI8_PUMP, UI8_LEFT); chip(r3, T(OPT_PUMP_R), UI8_PUMP, UI8_RIGHT);

  log_section(t, T(SEC_NOTE));
  lv_obj_t *r4 = btn_row(t);
  chip(r4, T(OPT_FUSSY), UI8_NOTE, UI8_NOTE_FUSSY); chip(r4, T(OPT_HAPPY), UI8_NOTE, UI8_NOTE_HAPPY);
  chip(r4, T(OPT_MEDS), UI8_NOTE, UI8_NOTE_MEDS); chip(r4, T(OPT_TEMP), UI8_NOTE, UI8_NOTE_TEMP);
}

// ---------- Growth tab ----------
// Recorded-weight history model (newest at index 0). Rendered into g_wlog as a
// scrollable, date-grouped list mirroring the Hatch app's Weight screen.
#define WLOG_MAX 40
// Every row on screen is a container plus two labels — about 1 KB of LVGL heap
// each, and the list rebuilds in full on every weigh-in. Rendering all 40 put the
// 7-tab UI over its heap and segfaulted the simulator, so the on-screen list is
// bounded. Nothing is lost: the model, NVS and Home Assistant all still hold the
// full history, and the screen only shows ~6 rows at a time anyway.
#define WLOG_SHOW 20
static struct { int grams; char day[24]; char tm[16]; } s_rec[WLOG_MAX];
static int s_nrec = 0;

// The growth record, which is a different thing from the list above and the
// only thing the Growth tab's recorded ranges read. 400 days at four bytes:
// 1.6 KB, against the 17 KB the same span would cost as weigh-in rows, and
// none of it reaches the Weights list or the MQTT payload. dayhist.h has the
// argument in full.
#define HIST_MAX DH_DAYS
static DHRec s_hist[HIST_MAX];
static int   s_nhist = 0;
static char s_today[24] = "";   // date key for the current day; matching rows get a "Today" header

static lv_obj_t *wlog_header(const char *txt) {         // gray date band, full width
  lv_obj_t *h = lv_obj_create(g_wlog); lv_obj_remove_style_all(h);
  lv_obj_set_size(h, lv_pct(100), 24); lv_obj_clear_flag(h, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_bg_color(h, lv_color_hex(CLR_BG), 0); lv_obj_set_style_bg_opa(h, LV_OPA_COVER, 0);
  lv_obj_set_style_pad_hor(h, 12, 0);
  lv_obj_t *l = label(h, txt, CLR_MUTED, f16());
  lv_obj_align(l, LV_ALIGN_LEFT_MID, 0, 0);
  return h;
}
static lv_obj_t *wlog_row(int grams, const char *tm) {  // white row: weight left, time right, hairline
  lv_obj_t *r = lv_obj_create(g_wlog); lv_obj_remove_style_all(r);
  lv_obj_set_size(r, lv_pct(100), 40); lv_obj_clear_flag(r, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_bg_color(r, lv_color_hex(CLR_CARD), 0); lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
  lv_obj_set_style_pad_hor(r, 12, 0);
  lv_obj_set_style_border_color(r, lv_color_hex(CLR_LINE), 0);
  lv_obj_set_style_border_width(r, 1, 0);
  lv_obj_set_style_border_side(r, LV_BORDER_SIDE_BOTTOM, 0);
  char w[24]; fmt_weight(grams, w, sizeof(w));
  lv_obj_t *wl = label(r, w, CLR_INK, &lv_font_montserrat_20);
  lv_obj_align(wl, LV_ALIGN_LEFT_MID, 0, 0);
  lv_obj_t *tl = label(r, tm ? tm : "", CLR_MUTED, NULL);
  lv_obj_align(tl, LV_ALIGN_RIGHT_MID, 0, 0);
  return r;
}
static void wlog_render(void) {                         // rebuild the list from the model
  if (!g_wlog) return;
  lv_obj_clean(g_wlog);
  if (s_nrec == 0) { label(g_wlog, T(W_NONE), CLR_MUTED, f16()); return; }
  const char *curday = NULL;
  const int shown = s_nrec < WLOG_SHOW ? s_nrec : WLOG_SHOW;
  for (int i = 0; i < shown; i++) {
    if (!curday || strcmp(curday, s_rec[i].day) != 0) {
      curday = s_rec[i].day;
      wlog_header(s_today[0] && strcmp(curday, s_today) == 0 ? T(W_TODAY) : curday);
    }
    wlog_row(s_rec[i].grams, s_rec[i].tm);
  }
  if (s_nrec > shown) {
    char m[48]; snprintf(m, sizeof(m), "+ %d older - see Home Assistant", s_nrec - shown);
    label(g_wlog, m, CLR_MUTED, NULL);
  }
}
// ---- the chart: one chart, four ranges ----
// Only the first of them is about the scale: LIVE is
// what is on the pad right now, and Days / Weeks / Months are the recorded
// weigh-in log read back at three zoom levels. They share an axis -- grams
// against time -- so they share a chart, and the picker says which question is
// being asked.
// Live is 20 hours wide, as 40 half-hour buckets. The pad is sampled every
// 2 s, so keeping the samples themselves would be 36000 of them; each bucket
// keeps the HEAVIEST loaded reading it saw instead, and a bucket that never
// saw a load is a gap in the line rather than a zero. An empty pad reads 0 g
// and plotting that would bury five weigh-ins in twenty hours of floor.
#define GR_LIVE_PTS    40
#define GR_LIVE_BKT_MS (30u * 60u * 1000u)   // 40 x 30 min = 20 h
#define GR_LIVE_MIN_G  200                   // under this the pad counts as empty
// Windows for the recorded ranges. Days was once uncapped, because the 40-row
// weigh-in log was its own window; the growth record holds 400 days, so it
// needs saying out loud to keep Days the same 40 days it always showed.
#define GR_DAYS_BACK   40                    // the last 40 days
#define GR_WEEKS_BACK  20                    // the last 20 seven-day blocks
#define GR_MONTHS_BACK 12                    // ...and the last 12 calendar months
// Both the live buckets and the recorded buckets land in the same arrays.
#define GR_MAX_PTS  (WLOG_MAX > GR_LIVE_PTS ? WLOG_MAX : GR_LIVE_PTS)
// The live buckets are kept here as well as in the chart, because switching to
// Days and back must not throw the day away: the chart's own points are
// overwritten by whatever range is selected, and a scale that forgets what it
// just weighed because you looked at a different tab is a scale you stop
// trusting.
static int      s_live[GR_LIVE_PTS];     // heaviest loaded reading, -1 = pad stayed empty
static int      s_nlive = 0;             // 0 until the first sample, then always full
static int      s_liveW = 0;             // ring index of the NEWEST bucket
static uint32_t s_liveT0 = 0;            // tick at which that bucket started
static int s_grRange = UI8_GR_LIVE;
// What is on the X axis right now. The chart only knows point INDICES, so the
// tick callback needs the date each index stands for -- kept as "10/30"
// rather than a month name because this label is drawn in Montserrat in both
// languages and a translated month would be five tofu boxes.
static char s_grLbl[GR_MAX_PTS][8];
static int  s_grN  = 0;                  // buckets plotted (0 = Live or empty)
static int  s_grPc = GR_LIVE_PTS;        // the chart's current point_cnt
static int  s_grXt = 5;                  // X major ticks, never more than buckets

// Move the window on by however many half hours have actually gone by. The
// app only pushes while the pad is tared, so pushes can stop for hours and
// then resume -- the catch-up loop is what keeps the axis honest about that
// instead of smearing a stale maximum across the gap. It is capped at a full
// window: a gap longer than 20 h has nothing left to carry forward, so the
// window simply restarts rather than spending 20 h of arithmetic to empty
// itself one bucket at a time.
// The window opens FULL, as twenty hours of gaps with "now" at the right hand
// end, and fills in from the right as the hours pass. Growing it a bucket at
// a time instead would mean the axis of a freshly booted panel read "0h"
// alone, against a caption promising twenty hours, and then crept wider all
// day. It is also opened by build_growth(), not just by the first sample: the
// app pushes nothing until the scale has linked and tared, and until then the
// tab was drawing a bare grid with no axis on it at all.
static void live_init(uint32_t now) {
  for (int i = 0; i < GR_LIVE_PTS; i++) s_live[i] = -1;
  s_nlive = GR_LIVE_PTS; s_liveW = GR_LIVE_PTS - 1; s_liveT0 = now;
}
static int live_roll(uint32_t now) {               // -> buckets advanced
  if (s_nlive == 0) { live_init(now); return 1; }
  int steps = 0;
  while ((uint32_t)(now - s_liveT0) >= GR_LIVE_BKT_MS && steps < GR_LIVE_PTS) {
    s_liveT0 += GR_LIVE_BKT_MS;
    s_liveW = (s_liveW + 1) % GR_LIVE_PTS;
    s_live[s_liveW] = -1;                        // the bucket rolling in is empty
    steps++;
  }
  if ((uint32_t)(now - s_liveT0) >= GR_LIVE_BKT_MS) s_liveT0 = now;
  return steps;
}
// Returns whether the window actually moved. An empty pad is the normal state
// of this scale, and a sample that changes nothing must not cost a repaint:
// the caller redraws on true, so an idle pad is free rather than a chart, a
// caption and four pills rebuilt every two seconds.
static bool live_push(int grams, uint32_t now_ms) {
  const int rolled = live_roll(now_ms);
  // The heaviest reading, not the last or the mean: the bucket is asking "was
  // anything weighed in this half hour, and how much", and the baby being
  // lifted off mid-bucket must not answer it with the empty pad.
  if (grams >= GR_LIVE_MIN_G && grams > s_live[s_liveW]) {
    s_live[s_liveW] = grams;
    return true;
  }
  // A roll moves every point one bucket left and relabels the axis, and at a
  // full window it drops the oldest -- so it redraws even when the bucket it
  // opened is empty. s_nlive cannot be the test: it stops changing once the
  // window is full, which is the state the device spends all its time in.
  return rolled > 0;
}
static int live_at(int i) {                      // 0 = the oldest half hour
  return s_live[((s_liveW + 1) + i) % GR_LIVE_PTS];
}

// The median of a bucket, not its mean. This is the same statistic
// wlog_compact() uses to turn one sitting's three readings into the day's
// weight: a baby who wriggles gives one honest number and some noise, and a
// mean keeps the noise. v is copied and sorted in place by the caller's buffer.
static int bucket_median(int *v, int n) {
  for (int a = 1; a < n; a++) {                  // insertion sort; n is small
    const int x = v[a]; int b = a - 1;
    while (b >= 0 && v[b] > x) { v[b + 1] = v[b]; b--; }
    v[b + 1] = x;
  }
  return (n & 1) ? v[n / 2] : (v[n / 2 - 1] + v[n / 2] + 1) / 2;
}

// Collapse the growth record into one value per bucket, oldest first. Returns
// how many it wrote.
//
// This reads s_hist, NOT the weigh-in log. The log is forty rows of formatted
// date and time, which after daily compaction is forty days, and the windows
// below ask for twenty weeks and twelve months -- read off the log, Weeks
// could never draw more than six buckets however long the device had been
// running, which is exactly what it was doing. dayhist.h has the argument.
//
// The record is already one entry a day and already ascending, so a single
// forward walk visits the buckets in order and each one's days are
// contiguous. No sort, and no unparseable rows to skip: a day number either
// got into the store or never did.
//
// Weeks are 7-day blocks counted back from the NEWEST day, not calendar
// weeks, so the rightmost block is always a full "the last seven days"
// instead of however much of this week has happened. Months are calendar
// months, because that is the unit people actually use about a baby.
static int growth_series(int range, int *out, char lbl[][8], int cap) {
  if (s_nhist <= 0) return 0;                    // nothing recorded yet
  const long newest = dayhist_day(s_hist, s_nhist - 1);
  int ny, nmo, nd;
  daykey_civil(newest, &ny, &nmo, &nd);
  const long newestM = (long)ny * 12 + (nmo - 1);

  int n = 0, nv = 0, have = 0;
  int v[GR_MAX_PTS];
  long curKey = 0;
  int lm = 0, ld = 0;                            // month/day of the newest day in the bucket
  for (int i = 0; i < s_nhist; i++) {            // the store is already oldest -> newest
    const long d = dayhist_day(s_hist, i);
    int yy, mm, dd;
    daykey_civil(d, &yy, &mm, &dd);
    long key;
    // Each range is a WINDOW back from the newest day, not simply everything
    // the record happens to hold. Days outside it are dropped here rather
    // than trimmed off the bucket list afterwards, so a sparse record cannot
    // reach further back than the window by having fewer buckets in it than
    // there are weeks.
    if (range == UI8_GR_WEEKS) {
      const long w = (newest - d) / 7;
      if (w >= GR_WEEKS_BACK) continue;
      key = -w;
    } else if (range == UI8_GR_MONTHS) {
      const long m = (long)yy * 12 + (mm - 1);
      if (newestM - m >= GR_MONTHS_BACK) continue;
      key = m;
    } else {
      if (newest - d >= GR_DAYS_BACK) continue;
      key = d;
    }
    if (have && key != curKey) {                 // bucket finished
      if (n < cap) { snprintf(lbl[n], 8, "%d/%d", lm, ld); out[n++] = bucket_median(v, nv); }
      nv = 0;
    }
    curKey = key; have = 1;
    // The bucket is labelled with its NEWEST day, and the walk is oldest
    // first, so the last day to land here is the one that names it.
    lm = mm; ld = dd;
    if (nv < GR_MAX_PTS) v[nv++] = (int)s_hist[i].grams;
  }
  if (have && nv && n < cap) { snprintf(lbl[n], 8, "%d/%d", lm, ld); out[n++] = bucket_median(v, nv); }
  return n;
}

// Round the Y axis out until its five ticks land on numbers somebody reads
// without doing arithmetic. Fitting the range tightly to the data gave
// 3100 / 3650 / 4200 / 4750 / 5300 -- correct, and useless at a glance.
// The ladder carries 300/600/800 as well as the usual 1-2-5, because grams
// want them: a newborn month is about 1.2 kg and the plain ladder steps
// straight over that into an axis half of which is empty.
static void nice_axis(int rlo, int rhi, int ticks, int *olo, int *ohi) {
  static const int LADDER[] = {1, 2, 5, 10, 20, 25, 50, 100, 150, 200, 250, 300,
                               400, 500, 600, 750, 800, 1000, 1200, 1500, 2000,
                               2500, 3000, 4000, 5000};
  const int ivs = ticks - 1;
  if (rhi - rlo < 100) {                     // one bucket, or a day that did
    const int mid = (rlo + rhi) / 2;         // not move: give it room to sit in
    rlo = mid - 100; rhi = mid + 100;
    if (rlo < 0) { rhi -= rlo; rlo = 0; }
  }
  for (unsigned i = 0; i < sizeof(LADDER) / sizeof(LADDER[0]); i++) {
    const int st = LADDER[i];
    const int lo = (rlo / st) * st;
    if ((long)lo + (long)st * ivs >= rhi) { *olo = lo; *ohi = lo + st * ivs; return; }
  }
  *olo = rlo; *ohi = rhi;                    // further than the ladder goes
}

// Axis tick text. LVGL hands the Y axis the interpolated VALUE and the X axis
// the major tick's INDEX, so the two sides need different arithmetic.
// Which bucket major tick t stands for. LVGL spaces ticks and points evenly
// across the same plot width, so tick t of s_grXt sits where point
// t*(point_cnt-1)/(s_grXt-1) sits. Clamped: a single bucket is drawn as two
// points that share one label.
static int gr_tick_point(int t) {
  int idx = s_grXt > 1 ? t * (s_grPc - 1) / (s_grXt - 1) : 0;
  if (idx < 0) idx = 0;
  if (idx > s_grN - 1) idx = s_grN - 1;
  return idx;
}
static void ev_chart_tick(lv_event_t *e) {
  lv_obj_draw_part_dsc_t *d = lv_event_get_draw_part_dsc(e);
  if (!lv_obj_draw_part_check_type(d, &lv_chart_class, LV_CHART_DRAW_PART_TICK_LABEL)) return;
  if (!d->text || d->text_length == 0) return;
  if (d->id == LV_CHART_AXIS_PRIMARY_Y) { fmt_axis((int)d->value, d->text, d->text_length); return; }
  if (d->id != LV_CHART_AXIS_PRIMARY_X) return;
  if (s_grN <= 0) { d->text[0] = 0; return; }         // nothing plotted, nothing to name
  const int t = (int)d->value;
  const int idx = gr_tick_point(t);
  // Two ticks can land on the same bucket -- a single month is drawn as two
  // points, and five ticks over three weeks repeat. Print the label once and
  // leave the duplicate blank, rather than stamping "10/30" across the axis
  // five times as if there were five of them.
  if (t > 0 && gr_tick_point(t - 1) == idx) { d->text[0] = 0; return; }
  snprintf(d->text, d->text_length, "%s", s_grLbl[idx]);
}

// Repaint the chart, the picker highlight and the caption for whatever range
// is selected. Called on every change that can move any of the three: a range
// tap, a new weigh-in, a unit change, a rebuild.
static void growth_render(void) {
  if (g_grSeg) {
    for (int i = 0; i < UI8_NGROWTH; i++) {
      lv_obj_t *b = lv_obj_get_child(g_grSeg, (uint32_t)i);
      if (!b) continue;
      const bool on = (i == s_grRange);
      lv_obj_set_style_bg_color(b, lv_color_hex(on ? CLR_TEAL : CLR_CARD), 0);
      lv_obj_set_style_text_color(lv_obj_get_child(b, 0), lv_color_hex(on ? 0xFFFFFF : CLR_TEAL_D), 0);
    }
  }
  if (!g_chart || !g_chartSer) return;

  char cap[128];
  int v[GR_MAX_PTS];
  int n = 0, lo = 0, hi = 8000;

  if (s_grRange == UI8_GR_LIVE) {
    n = s_nlive;
    for (int i = 0; i < n; i++) {
      const int g = live_at(i);
      v[i] = (g < 0) ? LV_CHART_POINT_NONE : g;   // nothing on the pad -> a gap
      // How long ago this bucket was, in whole hours, newest at the right.
      // Digits only: the tick label is drawn in Montserrat whatever the
      // language is, so "now" has no translation that would not be tofu.
      const int halfh = n - 1 - i;
      if (halfh == 0) snprintf(s_grLbl[i], 8, "0h");
      else            snprintf(s_grLbl[i], 8, "-%dh", (halfh * 30 + 30) / 60);
    }
    // This axis used to be pinned to 0..8000 g, because the trace was the raw
    // pad at one sample every 2 s and autoscaling turned the gram or two of
    // noise under a sleeping baby into a mountain range. That is no longer
    // what is plotted: a point is one half hour's heaviest LOADED reading,
    // the same kind of number the recorded ranges carry, so it is fitted the
    // same way. Pinned, five weigh-ins in a day are five dots at the same
    // height and the chart answers only "when", never "how much".
    { int rlo = 0, rhi = 0, got = 0;
      for (int i = 0; i < n; i++) {
        if (v[i] == LV_CHART_POINT_NONE) continue;     // a gap has no value to fit
        if (!got) { rlo = rhi = v[i]; got = 1; }
        else { if (v[i] < rlo) rlo = v[i]; if (v[i] > rhi) rhi = v[i]; }
      }
      if (got) nice_axis(rlo, rhi, 5, &lo, &hi);       // nothing weighed -> 0..8000
    }
    snprintf(cap, sizeof(cap), "%s", T(GR_CAP_LIVE));
  } else {
    n = growth_series(s_grRange, v, s_grLbl, GR_MAX_PTS);
    if (n == 0) {
      snprintf(cap, sizeof(cap), "%s", T(W_NONE));
    } else {
      int rlo = v[0], rhi = v[0];
      for (int i = 1; i < n; i++) { if (v[i] < rlo) rlo = v[i]; if (v[i] > rhi) rhi = v[i]; }
      // Growth is the signal here and it is small -- a newborn puts on about
      // 30 g a day against a 5 kg body -- so the recorded ranges fit the axis
      // to the data instead of starting at zero, where seven weeks of growth
      // is a flat line. Rounding out to the next readable step is also what
      // puts the end points off the frame, and what stops the axis jittering
      // by a few grams every time a row lands.
      nice_axis(rlo, rhi, 5, &lo, &hi);
      char a[24], b[24];
      fmt_weight(v[0], a, sizeof(a));             // oldest -> newest, not min -> max:
      fmt_weight(v[n - 1], b, sizeof(b));         // where it started and where it is now
      if (n == 1)                                 // one bucket: both ends are the
        snprintf(cap, sizeof(cap),                // same reading, so say it once
                 ui8_tr(s_grRange == UI8_GR_DAYS  ? UI8_S_GR_CAP_DAY1
                      : s_grRange == UI8_GR_WEEKS ? UI8_S_GR_CAP_WEEK1
                                                  : UI8_S_GR_CAP_MON1), a);
      else
        snprintf(cap, sizeof(cap),
                 ui8_tr(s_grRange == UI8_GR_DAYS  ? UI8_S_GR_CAP_DAYS
                      : s_grRange == UI8_GR_WEEKS ? UI8_S_GR_CAP_WEEKS
                                                  : UI8_S_GR_CAP_MONTH), n, a, b);
    }
  }

  // Never fewer than two points. LVGL spaces a line series across the plot by
  // dividing by (point_cnt - 1), so a one-point chart is a division by zero --
  // and what it actually did on the panel was draw NOTHING, with a caption
  // underneath confidently reporting the value it had not drawn. A single
  // bucket (one month of history, which is where this device starts) is
  // plotted as a flat segment at its level instead, which is also the honest
  // picture: one reading, no trend yet.
  s_grN  = n;
  s_grPc = n > 1 ? n : 2;
  // Up to seven buckets get a tick each, so every date on the axis sits on a
  // real reading and the gaps between them are the gaps in the data. Beyond
  // that the labels would collide, so five ticks are spread across the range
  // and each names the nearest bucket -- which for daily data is within a day.
  s_grXt = s_grN <= 7 ? (s_grN >= 2 ? s_grN : 2) : 5;
  lv_chart_set_axis_tick(g_chart, LV_CHART_AXIS_PRIMARY_X, 4, 0,
                         (uint16_t)s_grXt, 1, s_grN > 0, 24);
  lv_chart_set_point_count(g_chart, (uint16_t)s_grPc);
  lv_chart_set_x_start_point(g_chart, g_chartSer, 0);
  lv_chart_set_all_value(g_chart, g_chartSer, LV_CHART_POINT_NONE);
  lv_chart_set_range(g_chart, LV_CHART_AXIS_PRIMARY_Y, lo, hi);
  if (n == 1) {
    lv_chart_set_value_by_id(g_chart, g_chartSer, 0, v[0]);
    lv_chart_set_value_by_id(g_chart, g_chartSer, 1, v[0]);
  } else {
    for (int i = 0; i < n; i++) lv_chart_set_value_by_id(g_chart, g_chartSer, (uint16_t)i, v[i]);
  }
  lv_chart_refresh(g_chart);
  if (g_grCap) lv_label_set_text(g_grCap, cap);
}

// Growth tab — the range picker, the chart, and one line saying what is on it.
static void build_growth(lv_obj_t *t) {
  lv_obj_set_style_pad_all(t, 6, 0);
  lv_obj_clear_flag(t, LV_OBJ_FLAG_SCROLLABLE);

  g_grSeg = lv_obj_create(t); lv_obj_remove_style_all(g_grSeg);
  lv_obj_set_size(g_grSeg, lv_pct(100), TOUCH_MIN);
  lv_obj_align(g_grSeg, LV_ALIGN_TOP_MID, 0, 0);
  lv_obj_set_flex_flow(g_grSeg, LV_FLEX_FLOW_ROW);
  lv_obj_set_style_pad_column(g_grSeg, 6, 0);
  lv_obj_clear_flag(g_grSeg, LV_OBJ_FLAG_SCROLLABLE);
  { const char *rn[UI8_NGROWTH] = {T(GR_LIVE), T(GR_DAYS), T(GR_WEEKS), T(GR_MONTHS)};
    for (int i = 0; i < UI8_NGROWTH; i++) {
      lv_obj_t *b = pill(g_grSeg, rn[i], CLR_CARD, CLR_TEAL_D, ev_growth, (void *)(intptr_t)i, NULL);
      // 112 px: (468 of content - three 6 px gaps) / 4. Clears the 44 px
      // minimum in both directions, which is the floor for a control tapped
      // one-handed with the other arm holding the baby.
      lv_obj_set_size(b, 112, TOUCH_MIN);
      lv_obj_set_style_border_width(b, 2, 0);
      lv_obj_set_style_border_color(b, lv_color_hex(CLR_LINE), 0);
      lv_obj_set_style_text_font(lv_obj_get_child(b, 0), f16(), 0);
    } }

  g_chart = lv_chart_create(t);
  // LVGL draws tick labels OUTSIDE the chart object -- Y to the left of x1, X
  // below y2 -- so the gutters cannot be the chart's own padding. They are
  // made by standing the chart off the page edges instead: 46 px on the left
  // holds "5200" at Montserrat 14 plus the tick and its gap, and the 132 px
  // height leaves 182..204 for the dates, clear of the caption at 212.
  lv_obj_set_pos(g_chart, 46, TOUCH_MIN + 6);
  lv_obj_set_size(g_chart, 420, 132);
  lv_chart_set_type(g_chart, LV_CHART_TYPE_LINE);
  lv_chart_set_point_count(g_chart, GR_LIVE_PTS);
  lv_chart_set_update_mode(g_chart, LV_CHART_UPDATE_MODE_SHIFT);
  lv_chart_set_range(g_chart, LV_CHART_AXIS_PRIMARY_Y, 0, 8000);
  lv_obj_set_style_bg_color(g_chart, lv_color_hex(CLR_CARD), 0);
  // Room for the tick labels: LVGL draws them in the chart's own padding, so
  // the padding IS the axis gutter. 50 on the left holds "5200" or "11.5" at
  // Montserrat 14; 24 below holds "10/30".
  // Inner padding keeps the end points and their markers off the border, and
  // pulls the first and last X tick in far enough that neither date runs off
  // the screen when it is centred on its tick.
  lv_obj_set_style_pad_top(g_chart, 6, 0);
  lv_obj_set_style_pad_bottom(g_chart, 6, 0);
  lv_obj_set_style_pad_left(g_chart, 6, 0);
  lv_obj_set_style_pad_right(g_chart, 10, 0);
  lv_obj_set_style_pad_left(g_chart, 4, LV_PART_TICKS);    // label gap, Y side
  lv_obj_set_style_text_font(g_chart, &lv_font_montserrat_14, LV_PART_TICKS);
  lv_obj_set_style_text_color(g_chart, lv_color_hex(CLR_MUTED), LV_PART_TICKS);
  lv_obj_set_style_line_color(g_chart, lv_color_hex(CLR_LINE), LV_PART_TICKS);
  lv_chart_set_axis_tick(g_chart, LV_CHART_AXIS_PRIMARY_Y, 4, 0, 5, 1, true, 50);
  lv_obj_add_event_cb(g_chart, ev_chart_tick, LV_EVENT_DRAW_PART_BEGIN, NULL);
  g_chartSer = lv_chart_add_series(g_chart, lv_color_hex(CLR_TEAL), LV_CHART_AXIS_PRIMARY_Y);

  // Open the window if nothing has yet. Guarded, because ui8_rebuild() comes
  // back through here on a language or tab change and must not wipe the day.
  if (s_nlive == 0) live_init(0);

  g_grCap = label(t, "", CLR_MUTED, f16());
  lv_obj_align(g_grCap, LV_ALIGN_BOTTOM_LEFT, 2, 0);

  growth_render();
}
// Weights tab — the scrollable, date-grouped recorded-weigh-in log.
static void build_weights(lv_obj_t *t) {
  g_weightsTab = t;
  lv_obj_set_flex_flow(t, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(t, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_all(t, 0, 0); lv_obj_set_style_pad_row(t, 0, 0);
  lv_obj_set_scroll_dir(t, LV_DIR_VER);   // the whole list scrolls

  g_wlog = lv_obj_create(t); lv_obj_remove_style_all(g_wlog);
  lv_obj_set_size(g_wlog, lv_pct(100), LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(g_wlog, LV_FLEX_FLOW_COLUMN);
  lv_obj_clear_flag(g_wlog, LV_OBJ_FLAG_SCROLLABLE);   // the tab is the scroller, not this
  wlog_render();
}

// ---------- Today tab ----------
static lv_obj_t *stat_tile(lv_obj_t *par, const char *caption, lv_obj_t **out_val) {
  lv_obj_t *c = card(par); lv_obj_set_size(c, 140, 78);
  lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(c, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  *out_val = label(c, "0", CLR_TEAL_D, &lv_font_montserrat_28);
  label(c, caption, CLR_MUTED, NULL);
  return c;
}
static void build_today(lv_obj_t *t) {
  lv_obj_set_flex_flow(t, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(t, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_all(t, 8, 0); lv_obj_set_style_pad_row(t, 8, 0);
  label(t, T(TAB_TODAY), CLR_INK, f20());
  lv_obj_t *row = lv_obj_create(t); lv_obj_remove_style_all(row);
  lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  stat_tile(row, T(TD_FEEDS), &g_cFeed);
  stat_tile(row, T(TD_DIAPERS), &g_cDiaper);
  stat_tile(row, T(TD_SLEEPS), &g_cSleep);
  g_timer = label(t, "", CLR_AMBER, zh() ? &lv_font_cjk_20 : &lv_font_montserrat_20);
  g_last  = label(t, T(TD_NONE), CLR_MUTED, f16());
}

// ---------- Tare tab ----------
// Weigh the diaper, the outfit and the swaddle once each, tick the ones the baby
// is wearing, and every weigh-in has them taken back off. Without this the growth
// chart mostly tracks laundry: the clothing swing measured on this scale is
// 77-240 g against ~30 g/day of real newborn growth.
static void ev_tare_item(lv_event_t *e)  { int i = (int)(intptr_t)lv_event_get_user_data(e);
                                           if (s_cb.on_tare_item) s_cb.on_tare_item(i); }
static void ev_tare_clear(lv_event_t *e) { int i = (int)(intptr_t)lv_event_get_user_data(e);
                                           if (s_cb.on_tare_clear) s_cb.on_tare_clear(i); }
// Scale-tab toggle. Shares on_tare_use with the Tare tab's checkbox, and the app
// echoes back through ui8_set_tare_item so both views stay in step.
static void ev_tare_tog(lv_event_t *e) {
  int i = (int)(intptr_t)lv_event_get_user_data(e);
  lv_obj_t *b = lv_event_get_target(e);
  if (s_cb.on_tare_use) s_cb.on_tare_use(i, lv_obj_has_state(b, LV_STATE_CHECKED));
}
static void ev_tare_use(lv_event_t *e) {
  int i = (int)(intptr_t)lv_event_get_user_data(e);
  lv_obj_t *cb = lv_event_get_target(e);
  if (s_cb.on_tare_use) s_cb.on_tare_use(i, lv_obj_has_state(cb, LV_STATE_CHECKED));
}
// 2x2, not a four-row list. The rows were 44 px with 38 px buttons inside
// them -- under TOUCH_MIN -- and a fourth item pushed the total past the
// 242 px of tab, so the subtract-total scrolled off the bottom where nobody
// would see it. Four rows tall enough to hit simply do not fit one column. The
// screen is landscape; the second column was free the whole time.
static void build_tare(lv_obj_t *t) {
  lv_obj_set_style_pad_all(t, 0, 0);
  lv_obj_clear_flag(t, LV_OBJ_FLAG_SCROLLABLE);
  const int GX = 8, GW = 464, gap = 8;
  const int CW = (GW - gap) / 2;               // 228
  const int CH = 90;                           // 74 px of content: a 20 px head row
                                               // over a 44 px button row, both padded
  const int HEAD_Y = 4, GRID_Y = 28;

  // Head row: what is on the pad now, and what is coming off every weigh-in.
  g_tareLive  = flabel(t, GX, HEAD_Y, 220, 20, CLR_MUTED, f16(), LV_TEXT_ALIGN_LEFT);
  lv_label_set_text(g_tareLive, T(TARE_PAD_NA));
  g_tareTotal = flabel(t, GX + GW - 236, HEAD_Y, 236, 20, CLR_TEAL_D, f16(),
                       LV_TEXT_ALIGN_RIGHT);
  lv_label_set_text(g_tareTotal, "");

  for (int i = 0; i < UI8_NTARE; i++) {
    lv_obj_t *c = card(t);
    lv_obj_set_pos(c, GX + (i % 2) * (CW + gap), GRID_Y + (i / 2) * (CH + gap));
    lv_obj_set_size(c, CW, CH);
    const int IW = CW - 16;                    // content width inside card pad

    // The tick and the name are two controls, not one: the tick includes the
    // item in the subtraction, the name opens the rename sheet. They were one
    // checkbox until the name became editable, and a label that both toggles
    // and renames is a label that does the wrong one of the two.
    g_tareChk[i] = lv_checkbox_create(c);
    lv_checkbox_set_text(g_tareChk[i], "");
    lv_obj_set_pos(g_tareChk[i], 0, 0);
    lv_obj_set_width(g_tareChk[i], 22);
    // The box itself is only ~20 px tall. The halo brings the target to 44.
    lv_obj_set_ext_click_area(g_tareChk[i], 12);
    lv_obj_set_style_text_color(g_tareChk[i], lv_color_hex(CLR_INK), 0);
    lv_obj_set_style_text_font(g_tareChk[i], f16(), 0);
    lv_obj_set_style_bg_color(g_tareChk[i], lv_color_hex(CLR_TEAL), LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_set_style_border_color(g_tareChk[i], lv_color_hex(CLR_TEAL), LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_add_event_cb(g_tareChk[i], ev_tare_use, LV_EVENT_VALUE_CHANGED, (void *)(intptr_t)i);

    // x=34 clears the tick's 12 px halo by 2 px, so a tap near the box toggles
    // and a tap on the name renames -- never the other way round.
    g_tareNameLbl[i] = flabel(c, 34, 1, IW - 34 - 76, 20, CLR_INK, f16(), LV_TEXT_ALIGN_LEFT);
    lv_label_set_text(g_tareNameLbl[i], tare_name(i));
    lv_obj_set_style_text_font(g_tareNameLbl[i], name_font(tare_name(i)), 0);
    lv_obj_add_flag(g_tareNameLbl[i], LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(g_tareNameLbl[i], 12);       // 20 px of text, 44 px of target
    lv_obj_add_event_cb(g_tareNameLbl[i], ev_rn_open, LV_EVENT_CLICKED, (void *)(intptr_t)i);

    g_tareVal[i] = flabel(c, IW - 72, 1, 72, 20, CLR_INK, &lv_font_montserrat_16,
                          LV_TEXT_ALIGN_RIGHT);
    lv_label_set_text(g_tareVal[i], "-- g");

    const int bw = (IW - 8) / 2;               // 102 each
    lv_obj_t *b = pill(c, T(BTN_WEIGH), CLR_TEAL, 0xFFFFFF, ev_tare_item, (void *)(intptr_t)i, NULL);
    lv_obj_set_pos(b, 0, 30); lv_obj_set_size(b, bw, TOUCH_MIN);
    lv_obj_t *cl = pill(c, T(BTN_CLEAR), CLR_CARD, CLR_TEAL_D, ev_tare_clear, (void *)(intptr_t)i, NULL);
    lv_obj_set_pos(cl, bw + 8, 30); lv_obj_set_size(cl, IW - bw - 8, TOUCH_MIN);
    lv_obj_set_style_border_width(cl, 2, 0);
    lv_obj_set_style_border_color(cl, lv_color_hex(CLR_LINE), 0);
  }

  lv_obj_t *h = flabel(t, GX, GRID_Y + 2 * CH + gap + 4, GW, 18, CLR_MUTED, f16(),
                       LV_TEXT_ALIGN_LEFT);
  lv_label_set_text(h, T(TARE_HINT));
}

void ui8_set_tare_item(int item, int grams, bool use) {
  if (item < 0 || item >= UI8_NTARE) return;
  s_tareG[item] = grams; s_tareUse[item] = use;        // a rename redraws from these
  if (!g_tareVal[item]) return;
  char b[16];
  if (grams < 0) snprintf(b, sizeof(b), "-- g"); else snprintf(b, sizeof(b), "%d g", grams);
  lv_label_set_text(g_tareVal[item], b);
  if (use) lv_obj_add_state(g_tareChk[item], LV_STATE_CHECKED);
  else     lv_obj_clear_state(g_tareChk[item], LV_STATE_CHECKED);
  if (g_tareNameLbl[item]) {
    lv_label_set_text(g_tareNameLbl[item], tare_name(item));
    lv_obj_set_style_text_font(g_tareNameLbl[item], name_font(tare_name(item)), 0);
  }
  if (g_tareTog[item]) {                       // mirror onto the Scale tab
    if (use) lv_obj_add_state(g_tareTog[item], LV_STATE_CHECKED);
    else     lv_obj_clear_state(g_tareTog[item], LV_STATE_CHECKED);
    // Checklist's cells are 73 px wide -- "Clothes 118" does not fit on one
    // line there, and Rail's 108 px strip has no vertical room for two.
    const char *sep = (s_layout == UI8_LAYOUT_CHECKLIST) ? "\n" : " ";
    char t[32];
    if (grams > 0) snprintf(t, sizeof(t), "%s%s%d", tare_name(item), sep, grams);
    else           snprintf(t, sizeof(t), "%s%s--", tare_name(item), sep);
    lv_label_set_text(g_tareTogLbl[item], t);
    lv_obj_set_style_text_font(g_tareTogLbl[item], name_font(t), 0);
    // The label is a child, not the button, so LV_STATE_CHECKED never reaches it.
    // Colour it by hand or checked text renders dark-on-teal.
    lv_obj_set_style_text_color(g_tareTogLbl[item],
                                lv_color_hex(use ? CHIP_ON_FG : CHIP_OFF_FG), 0);
    chip_sync(item, use);          // Checklist's tick; a no-op in Rail
  }
}
void ui8_set_tare_name(int item, const char *name) {
  if (item < 0 || item >= UI8_NTARE) return;
  snprintf(s_tareName[item], sizeof(s_tareName[item]), "%s", name ? name : "");
  // Everything that shows the name is redrawn by the ordinary item painter, so
  // a rename and a weigh-in cannot drift apart.
  ui8_set_tare_item(item, s_tareG[item], s_tareUse[item]);
  if (g_rnItemBtn[item]) {
    lv_obj_t *l = lv_obj_get_child(g_rnItemBtn[item], 0);
    lv_label_set_text(l, tare_name(item));
    lv_obj_set_style_text_font(l, name_font(tare_name(item)), 0);
  }
}
const char *ui8_tare_name(int item) {
  return (item >= 0 && item < UI8_NTARE) ? tare_name(item) : "";
}
void ui8_set_tare_total(int grams) {
  if (!g_tareTotal) return;
  char b[32]; snprintf(b, sizeof(b), T(TARE_SUB), grams);
  lv_label_set_text(g_tareTotal, b);
}
void ui8_set_tare_live(int grams) {
  if (!g_tareLive) return;
  char b[24]; snprintf(b, sizeof(b), T(TARE_PAD), grams);
  lv_label_set_text(g_tareLive, b);
}

// ---------- More tab ----------
// One setup entry, on ONE 48 px row: the caption small above, the value as it
// stands below, and the button that changes it. It started as two rows -- a
// caption line plus a 44 px value line -- which came to 74 px each and left
// only two of the four visible on the Setup page. The whole point of putting
// them on their own page is seeing all four at once, so the caption moved
// inside the row. valFont is for the one value that is not prose: a BLE
// address reads better at 14 px and never needs the CJK face.
static void more_setup_row(lv_obj_t *t, const char *caption, const char *btn,
                           lv_event_cb_t cb, lv_obj_t **outVal,
                           const lv_font_t *valFont) {
  lv_obj_t *row = lv_obj_create(t); lv_obj_remove_style_all(row);
  lv_obj_set_size(row, lv_pct(100), 48);
  lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t *cap = label(row, caption, CLR_MUTED, f16());
  lv_obj_set_width(cap, 300);
  lv_label_set_long_mode(cap, LV_LABEL_LONG_DOT);
  lv_obj_align(cap, LV_ALIGN_TOP_LEFT, 0, 0);

  lv_obj_t *v = label(row, "", CLR_INK, valFont ? valFont : f16());
  // An SSID can be 32 characters and a broker hostname longer still; without a
  // bound the label grows straight under the button.
  lv_obj_set_width(v, 300);
  lv_label_set_long_mode(v, LV_LABEL_LONG_DOT);
  lv_obj_align(v, LV_ALIGN_BOTTOM_LEFT, 0, 0);
  *outVal = v;

  lv_obj_t *b = pill(row, btn, CLR_CARD, CLR_TEAL_D, cb, NULL, NULL);
  lv_obj_set_size(b, 150, TOUCH_MIN);
  lv_obj_set_style_border_width(b, 2, 0);
  lv_obj_set_style_border_color(b, lv_color_hex(CLR_LINE), 0);
  lv_obj_set_style_text_font(lv_obj_get_child(b, 0), f16(), 0);
  lv_obj_align(b, LV_ALIGN_RIGHT_MID, 0, 0);
}
static void more_paint_setup(void);      // defined with the sheets, below

// One of the two More pages: a column that scrolls on its own, so the
// segmented control above it stays put instead of scrolling away with the
// content it switches.
static lv_obj_t *more_page(lv_obj_t *t) {
  lv_obj_t *p = lv_obj_create(t); lv_obj_remove_style_all(p);
  lv_obj_set_width(p, lv_pct(100));
  lv_obj_set_flex_grow(p, 1);
  lv_obj_set_flex_flow(p, LV_FLEX_FLOW_COLUMN);
  // 6, not 10. The content area is 168 px and a setup row is 48 (the button's
  // 44 px minimum plus its border), so three rows is the arithmetic ceiling --
  // at 10 the fourth started below the fold and the page looked complete when
  // it was not. At 6 the top of it shows, which is the whole affordance.
  lv_obj_set_style_pad_row(p, 6, 0);
  lv_obj_clear_flag(p, LV_OBJ_FLAG_SCROLL_MOMENTUM | LV_OBJ_FLAG_SCROLL_ELASTIC);  // see sheet_body()
  return p;
}

static void build_more(lv_obj_t *t) {
  lv_obj_set_flex_flow(t, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_all(t, 10, 0); lv_obj_set_style_pad_row(t, 10, 0);
  lv_obj_clear_flag(t, LV_OBJ_FLAG_SCROLLABLE);   // the pages scroll, not the tab

  g_moreSeg = lv_obj_create(t); lv_obj_remove_style_all(g_moreSeg);
  lv_obj_set_size(g_moreSeg, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(g_moreSeg, LV_FLEX_FLOW_ROW);
  lv_obj_set_style_pad_column(g_moreSeg, 6, 0);
  { const char *pn[2] = {T(M_SETUP), T(M_GENERAL)};
    for (int i = 0; i < 2; i++) {
      lv_obj_t *b = pill(g_moreSeg, pn[i], CLR_CARD, CLR_TEAL_D, ev_morepage,
                         (void *)(intptr_t)i, NULL);
      lv_obj_set_size(b, 150, TOUCH_MIN); lv_obj_set_style_border_width(b, 2, 0);
      lv_obj_set_style_border_color(b, lv_color_hex(CLR_LINE), 0);
      lv_obj_set_style_text_font(lv_obj_get_child(b, 0), f16(), 0);
    } }

  lv_obj_t *sp = g_morePg[0] = more_page(t);   // setup: what the device must be told
  lv_obj_t *gp = g_morePg[1] = more_page(t);   // general: what you change day to day
#ifndef UI8_NO_CJK
  label(gp, T(M_LANGUAGE), CLR_MUTED, f16());
  g_langSeg = lv_obj_create(gp); lv_obj_remove_style_all(g_langSeg);
  lv_obj_set_size(g_langSeg, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(g_langSeg, LV_FLEX_FLOW_ROW);
  lv_obj_set_style_pad_column(g_langSeg, 6, 0);
  { const char *ln[UI8_NLANG] = {T(LANG_NAME_EN), T(LANG_NAME_ZH)};
    for (int i = 0; i < UI8_NLANG; i++) {
      lv_obj_t *b = pill(g_langSeg, ln[i], CLR_CARD, CLR_TEAL_D, ev_lang, (void *)(intptr_t)i, NULL);
      lv_obj_set_size(b, 130, TOUCH_MIN); lv_obj_set_style_border_width(b, 2, 0);
      lv_obj_set_style_border_color(b, lv_color_hex(CLR_LINE), 0);
      // NOT f16(): these two labels are endonyms — each is written in its own
      // language and never translated — so the font has to follow the STRING,
      // not the selected language. "繁體中文" under Montserrat was four tofu
      // boxes in the English UI; "English" stays on Montserrat in either UI.
      lv_obj_set_style_text_font(b, i == UI8_LANG_ZH_TW ? &lv_font_cjk_16
                                                        : &lv_font_montserrat_16, 0);
    } }
  ui8_set_lang_sel(ui8_lang());
#endif

  // Which tabs to show. The device ships with seven and most homes use three or
  // four; lv_tabview divides the button row evenly, so hiding the unused ones
  // makes the rest wider and easier to hit. Scale and More have no checkbox:
  // Scale is the point of the device, and hiding More would strand you with no
  // way to turn anything back on.
  // Scale layout. Two genuinely different arrangements of the same tab, kept
  // switchable so they can be compared on the real panel under a real baby
  // rather than argued about from renders.
  // Everything a brand-new device has to be told before it works: the network,
  // the scale, the broker, the baby. All four were compile-time #defines, so
  // owning one of these meant owning the toolchain. Shown rather than hidden
  // behind a setup wizard, because the first question when the pad reads
  // nothing is "what is this thing even talking to", and it used to be
  // answerable only by reading the source.
  more_setup_row(sp, T(M_WIFI),  T(WF_CHANGE), ev_wifi_open, &g_wifiSsidLbl, NULL);
  more_setup_row(sp, T(M_SCALE), T(SC_SCAN),   ev_scan_open, &g_scaleMacLbl,
                 &lv_font_montserrat_14);
  more_setup_row(sp, T(M_MQTT),  T(MQ_EDIT),   ev_mqtt_open, &g_mqttLbl, NULL);
  more_setup_row(sp, T(M_BABY),  T(SET_EDIT),  ev_baby_open, &g_babyLbl, NULL);
  more_paint_setup();

  label(gp, T(M_LAYOUT), CLR_MUTED, f16());
  g_layoutSeg = lv_obj_create(gp); lv_obj_remove_style_all(g_layoutSeg);
  lv_obj_set_size(g_layoutSeg, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(g_layoutSeg, LV_FLEX_FLOW_ROW);
  lv_obj_set_style_pad_column(g_layoutSeg, 6, 0);
  { const char *ln[UI8_NLAYOUT] = {T(LAY_CHECKLIST), T(LAY_RAIL)};
    for (int i = 0; i < UI8_NLAYOUT; i++) {
      lv_obj_t *b = pill(g_layoutSeg, ln[i], CLR_CARD, CLR_TEAL_D, ev_layout,
                         (void *)(intptr_t)i, NULL);
      lv_obj_set_size(b, 130, TOUCH_MIN); lv_obj_set_style_border_width(b, 2, 0);
      lv_obj_set_style_border_color(b, lv_color_hex(CLR_LINE), 0);
      lv_obj_set_style_text_font(lv_obj_get_child(b, 0), f16(), 0);
    } }
  ui8_set_layout_sel(s_layout);

  // Renaming is reachable by tapping the name on the Tare tab, but nothing
  // about a label says it can be tapped -- so the four names are here too,
  // where someone looking for a setting will look for it.
  label(gp, T(M_ITEMNAMES), CLR_MUTED, f16());
  { lv_obj_t *row = lv_obj_create(gp); lv_obj_remove_style_all(row);
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_column(row, 6, 0); lv_obj_set_style_pad_row(row, 6, 0);
    for (int i = 0; i < UI8_NTARE; i++) {
      lv_obj_t *lbl = NULL;
      lv_obj_t *b = pill(row, tare_name(i), CLR_CARD, CLR_TEAL_D, ev_rn_open,
                         (void *)(intptr_t)i, &lbl);
      lv_obj_set_size(b, 108, TOUCH_MIN);      // 4 x 108 + 3 x 6 = 450 of 460
      lv_obj_set_style_border_width(b, 2, 0);
      lv_obj_set_style_border_color(b, lv_color_hex(CLR_LINE), 0);
      lv_obj_set_style_text_font(lbl, name_font(tare_name(i)), 0);
      g_rnItemBtn[i] = b;
    } }

  label(gp, T(M_TABS), CLR_MUTED, f16());
  { lv_obj_t *grid = lv_obj_create(gp); lv_obj_remove_style_all(grid);
    lv_obj_set_size(grid, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_column(grid, 16, 0); lv_obj_set_style_pad_row(grid, 6, 0);
    const int hideable[] = {UI8_TAB_LOG, UI8_TAB_GROWTH, UI8_TAB_WEIGHTS,
                            UI8_TAB_TODAY, UI8_TAB_TARE};
    for (unsigned i = 0; i < sizeof(hideable) / sizeof(hideable[0]); i++) {
      const int id = hideable[i];
      const char *nm = id == UI8_TAB_LOG     ? T(TAB_LOG)
                     : id == UI8_TAB_GROWTH  ? T(TAB_GROWTH)
                     : id == UI8_TAB_WEIGHTS ? T(TAB_WEIGHTS)
                     : id == UI8_TAB_TODAY   ? T(TAB_TODAY)
                                             : T(TAB_TARE);
      lv_obj_t *cb = lv_checkbox_create(grid);
      lv_checkbox_set_text(cb, nm);
      lv_obj_set_style_text_color(cb, lv_color_hex(CLR_INK), 0);
      lv_obj_set_style_text_font(cb, f16(), 0);
      lv_obj_set_style_bg_color(cb, lv_color_hex(CLR_TEAL), LV_PART_INDICATOR | LV_STATE_CHECKED);
      lv_obj_set_style_border_color(cb, lv_color_hex(CLR_TEAL), LV_PART_INDICATOR | LV_STATE_CHECKED);
      lv_obj_set_ext_click_area(cb, 8);
      if (s_tabMask & UI8_TAB_BIT(id)) lv_obj_add_state(cb, LV_STATE_CHECKED);
      lv_obj_add_event_cb(cb, ev_tabchk, LV_EVENT_VALUE_CHANGED, (void *)(intptr_t)id);
      g_tabChk[id] = cb;
    }
  }

  label(gp, T(M_UNITS), CLR_MUTED, f16());
  g_unitSeg = lv_obj_create(gp); lv_obj_remove_style_all(g_unitSeg);
  lv_obj_set_size(g_unitSeg, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(g_unitSeg, LV_FLEX_FLOW_ROW);
  lv_obj_set_style_pad_column(g_unitSeg, 6, 0);
  const char *un[] = {"g", "kg", "lb", "lb-oz", "oz"};
  for (int i = 0; i < UI8_NUNITS; i++) {
    lv_obj_t *b = pill(g_unitSeg, un[i], CLR_CARD, CLR_TEAL_D, ev_units, (void *)(intptr_t)i, NULL);
    lv_obj_set_size(b, 80, TOUCH_MIN); lv_obj_set_style_border_width(b, 2, 0);
    lv_obj_set_style_border_color(b, lv_color_hex(CLR_LINE), 0);
  }
  label(gp, T(M_BRIGHT), CLR_MUTED, f16());
  {
    lv_obj_t *row = lv_obj_create(gp); lv_obj_remove_style_all(row);
    lv_obj_set_size(row, lv_pct(100), 40);                  // fixed height so the tall knob isn't clipped
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 28, 0);               // gap so the knob can't reach the value text at max
    lv_obj_set_style_pad_left(row, 20, 0);                 // inset so the knob isn't clipped at the far left
    g_bright = lv_slider_create(row);
    lv_slider_set_range(g_bright, 10, 100);
    lv_slider_set_value(g_bright, 100, LV_ANIM_OFF);
    lv_obj_set_flex_grow(g_bright, 1);
    lv_obj_set_height(g_bright, 16);                        // thin bar...
    lv_obj_set_style_pad_all(g_bright, 10, LV_PART_KNOB);   // ...with a knob taller than the bar (36 vs 16)
    lv_obj_set_style_bg_color(g_bright, lv_color_hex(CLR_TEAL), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(g_bright, lv_color_hex(CLR_CARD), LV_PART_KNOB);          // white knob...
    lv_obj_set_style_border_color(g_bright, lv_color_hex(CLR_TEAL_D), LV_PART_KNOB);    // ...with a teal ring so it
    lv_obj_set_style_border_width(g_bright, 3, LV_PART_KNOB);                           //    stays visible on the fill
    lv_obj_set_style_radius(g_bright, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_obj_add_event_cb(g_bright, ev_brightness, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_set_ext_click_area(g_bright, 16);                 // grab the slider even when the touch is off the thin bar
    g_brightVal = label(row, "100%", CLR_INK, f16());
    lv_obj_set_width(g_brightVal, 56);
  }
  label(gp, T(M_TIMEOUT), CLR_MUTED, f16());
  {
    lv_obj_t *row = lv_obj_create(gp); lv_obj_remove_style_all(row);
    lv_obj_set_size(row, lv_pct(100), 40);                  // fixed height so the tall knob isn't clipped
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 28, 0);               // gap so the knob can't reach the value text at max
    lv_obj_set_style_pad_left(row, 20, 0);                 // inset so the knob isn't clipped at the far left
    g_idle = lv_slider_create(row);
    lv_slider_set_range(g_idle, 1, 31);                    // 31 = Never sleep
    lv_slider_set_value(g_idle, 1, LV_ANIM_OFF);
    lv_obj_set_flex_grow(g_idle, 1);
    lv_obj_set_height(g_idle, 16);                          // thin bar...
    lv_obj_set_style_pad_all(g_idle, 10, LV_PART_KNOB);     // ...with a knob taller than the bar (36 vs 16)
    lv_obj_set_style_bg_color(g_idle, lv_color_hex(CLR_TEAL), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(g_idle, lv_color_hex(CLR_CARD), LV_PART_KNOB);            // white knob...
    lv_obj_set_style_border_color(g_idle, lv_color_hex(CLR_TEAL_D), LV_PART_KNOB);      // ...with a teal ring so it
    lv_obj_set_style_border_width(g_idle, 3, LV_PART_KNOB);                             //    stays visible on the fill
    lv_obj_set_style_radius(g_idle, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_obj_add_event_cb(g_idle, ev_idle, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_set_ext_click_area(g_idle, 16);                  // grab the slider even when the touch is off the thin bar
    g_idleVal = label(row, "1 min", CLR_INK, f16());
    lv_obj_set_width(g_idleVal, 64);
  }
  g_battery = label(gp, "", CLR_INK, f16());
  // IP, build and link state sit with Setup, not with the sliders: they are
  // the answer to "did any of that work", and that question is only ever
  // asked on the page where the network was just configured.
  g_devinfo = label(sp, "", CLR_MUTED, f16());
  g_conn    = label(sp, "", CLR_MUTED, f16());
  ui8_set_units(s_units);   // paint the initial unit selection
  ui8_more_page(s_morePage);
}

// ---------- build ----------
// ---------- Boot splash ----------
// The panel powers up with garbage in its GRAM, and setup() used to raise the
// backlight BEFORE gfx->begin(), so every boot opened on a screenful of noise.
// The backlight now stays dark until this has been drawn and flushed, so the
// first thing the panel ever shows is the mark.
//
// It lives on lv_layer_top(), which ui8_build() does not clean (only
// ui8_rebuild() does), so the whole UI is assembled BEHIND it and
// ui8_splash_hide() uncovers a finished screen instead of one still filling in.
//
// Drawn, not an image: arcs, discs and labels cost nothing in flash, re-colour
// with the palette, and render in the simulator like any other screen, so the
// boot screen is golden-tested the same as the Scale tab.
//
// Two halves. Left: a dial -- a 270-degree ring that fills as boot advances,
// framing the mark (the weight resting on its pad). Right: the name, the build
// stamp and a checklist of the five things setup() waits on. Light ground and
// teal accents rather than a full-bleed brand colour: this is a scale used at
// 3 a.m., and it hands over to the (light) UI without a flash.
//
// WHY A CHECKLIST AND NOT A SWEEPING BAR. setup() does not run LVGL while it
// joins WiFi (up to 10 s) or brings up BLE, so any animation that relies on
// ticks freezes mid-frame for exactly as long as the slow step takes and then
// lurches. A bar that does that looks broken. A row that says "WiFi" with a
// dot beside it says the right thing for as long as it has to, and the ring
// only ever moves during the short pumps app8 gives it after each milestone.
// The one free-running animation -- the ripple -- starts at UI8_BOOT_READY,
// when nothing blocking is left and LVGL ticks continuously until hide.
#define SPLASH_NAME "Hatch Grow"
// Dial geometry. The ring is open at the bottom like a gauge: 135 deg around
// to 45 deg clockwise, 270 deg of travel. Centred in the left 240 px.
enum { SPL_CX = 132, SPL_CY = 160, SPL_RING = 208, SPL_RING_W = 14, SPL_SWEEP = 270,
       SPL_FIELD = 244,     // the tinted disc behind the dial; fits the left edge with 10 px to spare
       SPL_COL_X = 268,     // where the text column starts
       // The ready pulse grows from just outside the disc to the screen's left
       // edge (SPL_CX * 2) and no further: a ring cut off by the bezel looks
       // like a layout bug, not a wave leaving the frame.
       SPL_RIPPLE_MIN = 80, SPL_RIPPLE_MAX = SPL_CX * 2, SPL_RIPPLE_MS = 1000 };
static lv_obj_t *g_splash, *g_splashArc, *g_splashRipple[2];
static lv_obj_t *g_splashDot[UI8_NBOOT], *g_splashRow[UI8_NBOOT];
static const char *const SPLASH_STEP[UI8_NBOOT] = {
  "Display", "Settings", "Weigh-in log", "WiFi", "Bluetooth" };

// Degrees of ring for a step that is in progress: the steps before it plus
// half credit for the one being worked on, so the frame the backlight comes up
// on already shows a nub of teal rather than an empty track, and "WiFi" sits
// visibly past the middle while it waits.
static int splash_sweep(int step) {
  if (step >= UI8_NBOOT) return SPL_SWEEP;
  return SPL_SWEEP * (2 * step + 1) / (2 * UI8_NBOOT);
}
static void splash_arc_exec(void *o, int32_t v) { lv_arc_set_value((lv_obj_t *)o, v); }
// The ripple is a bordered circle that grows out from the mark and fades.
// Size and opacity are two animations on the same object; resizing through
// the exec keeps it centred, since a plain size change would grow it from the
// top-left corner.
static void splash_ripple_size(void *o, int32_t v) {
  lv_obj_set_size((lv_obj_t *)o, v, v);
  lv_obj_set_pos((lv_obj_t *)o, SPL_CX - v / 2, SPL_CY - v / 2);
}
static void splash_ripple_opa(void *o, int32_t v) {
  lv_obj_set_style_border_opa((lv_obj_t *)o, (lv_opa_t)v, 0);
}

// Nothing behind a sheet is visible, and on this panel a frame is not free.
// The top bar carries the LIVE weight, so while the Wi-Fi picker was up the one
// thing still dirtying the screen was a number nobody could see -- and every
// one of those frames cost the full redraw of a 12-row list. The device logged
// lv=186419us n=6: six frames a second, with the touchscreen read once per
// frame. That is what "I pressed Close and nothing happened" was. The live
// setters below go quiet while a sheet is up and repaint on the way out.
static bool sheet_up(void);
static void sheet_closed(void);

// ---------- sheets ----------
// Every full-screen setup surface -- scale picker, Wi-Fi picker, keyboard,
// broker form, baby form -- is the same object: a panel on lv_layer_top() that
// covers the tab bar, with a title, an optional action button and a Close.
// Factored out at the second one. The chrome is ~40 lines of alignment
// arithmetic that has to AGREE between sheets, or the Close button moves as you
// walk through setup; the scale picker's four goldens are what proves it still
// lands on the same pixels.
static lv_obj_t *sheet_new(void) {
  lv_obj_t *s = lv_obj_create(lv_layer_top());
  lv_obj_remove_style_all(s);
  lv_obj_set_size(s, lv_pct(100), lv_pct(100));
  lv_obj_set_pos(s, 0, 0);
  lv_obj_set_style_bg_color(s, lv_color_hex(CLR_BG), 0);
  lv_obj_set_style_bg_opa(s, LV_OPA_COVER, 0);
  lv_obj_clear_flag(s, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_flex_flow(s, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_all(s, 10, 0);
  lv_obj_set_style_pad_row(s, 6, 0);
  return s;
}
// An outlined pill, 44 px tall, in the sheets' one button style.
static lv_obj_t *sheet_btn(lv_obj_t *par, const char *txt, int w,
                           lv_event_cb_t cb, void *user) {
  lv_obj_t *b = pill(par, txt, CLR_CARD, CLR_TEAL_D, cb, user, NULL);
  lv_obj_set_size(b, w, TOUCH_MIN);
  lv_obj_set_style_border_width(b, 2, 0);
  lv_obj_set_style_border_color(b, lv_color_hex(CLR_LINE), 0);
  lv_obj_set_style_text_font(lv_obj_get_child(b, 0), f16(), 0);
  return b;
}
// Close is a full 44 px target at the far edge, not a glyph in the corner: the
// way out of a modal must not be the hardest thing on it to hit. actTxt is the
// sheet's one affordance that is not "leave" -- rescan, search the network --
// and sits immediately inboard of it.
static void sheet_head(lv_obj_t *s, const char *title, lv_event_cb_t closeCb,
                       const char *actTxt, int actW, lv_event_cb_t actCb) {
  lv_obj_t *h = lv_obj_create(s); lv_obj_remove_style_all(h);
  lv_obj_set_size(h, lv_pct(100), TOUCH_MIN);
  lv_obj_clear_flag(h, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_t *ttl = label(h, title, CLR_INK, f20());
  // Bounded, because one of these titles carries user data: "Password for
  // <ssid>" with a 32-character SSID is ~500 px of 20 pt type on a 460 px row,
  // and it would run straight under the Close button -- on the sheet whose
  // whole job is to let you leave without typing anything.
  lv_obj_set_width(ttl, 460 - 104 - (actTxt ? actW + 8 : 0));
  lv_label_set_long_mode(ttl, LV_LABEL_LONG_DOT);
  lv_obj_align(ttl, LV_ALIGN_LEFT_MID, 0, 0);
  lv_obj_t *x = sheet_btn(h, T(SC_CLOSE), 96, closeCb, NULL);
  lv_obj_align(x, LV_ALIGN_RIGHT_MID, 0, 0);
  if (actTxt) {
    lv_obj_t *a = sheet_btn(h, actTxt, actW, actCb, NULL);
    lv_obj_align(a, LV_ALIGN_RIGHT_MID, -104, 0);   // 96 wide + 8 gap
  }
}
// A scrolling body between the header and a pinned footer button. The forms
// are within a few pixels of 320 either way; this is what keeps a long label or
// a taller font from pushing Save off the bottom of the panel.
static lv_obj_t *sheet_body(lv_obj_t *s) {
  lv_obj_t *b = lv_obj_create(s); lv_obj_remove_style_all(b);
  lv_obj_set_width(b, lv_pct(100));
  lv_obj_set_flex_grow(b, 1);
  lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(b, 6, 0);
  // No fling, and no rubber band. LVGL hands the next press to whatever is
  // still coasting rather than delivering a click, and the thing people tap
  // straight after scrolling a list of networks is Close -- so that press
  // vanished. Momentum alone was not enough: with it off
  // _lv_indev_scroll_throw_handler() zeroes the throw vector and then
  // elastic_diff() puts it straight back while the content is out of range,
  // so scroll_obj stays live for as long as the overscroll takes to settle.
  // Measured on the panel: one press swallowed, and still swallowed 1.5 s
  // later. Both flags off and the scroller lets go on the release frame.
  lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLL_MOMENTUM | LV_OBJ_FLAG_SCROLL_ELASTIC);
  return b;
}
// The one filled button on a sheet: the commit. Teal on white, full width, so
// it does not read as another outlined option.
static lv_obj_t *sheet_save(lv_obj_t *s, const char *txt, lv_event_cb_t cb) {
  lv_obj_t *b = pill(s, txt, CLR_TEAL, CLR_CARD, cb, NULL, NULL);
  lv_obj_set_size(b, lv_pct(100), TOUCH_MIN);
  lv_obj_set_style_text_font(lv_obj_get_child(b, 0), f16(), 0);
  return b;
}

// ---------- unusual-reading confirmation ----------
// The one sheet that is not setup. A weigh-in once recorded 3162 g
// between 5336 g and 5476 g -- the baby was not all the way on the pad -- and
// the firmware DID notice -- babyband.* put the plausible range at 5237-5872 g
// that day -- it just recorded the reading and said so in a toast, which is
// gone by the time you have put the baby down. The check was right; what it
// did about it was not. This is what it does about it now.
//
// It does NOT refuse the reading. Sometimes the odd number is the true one,
// and a scale that silently discards what it disagrees with is worse than one
// that records a mistake you can delete. So this makes you look, with the two
// numbers side by side, and leaves the decision where it belongs. Cancel is
// the wide, plain option; recording anyway is the deliberate one.
static lv_obj_t *g_rcSheet = NULL;

static void rc_close(void) {
  if (g_rcSheet) { lv_obj_del(g_rcSheet); g_rcSheet = NULL; }
  sheet_closed();
}
static void ev_rc_cancel(lv_event_t *e) { (void)e; rc_close(); }
static void ev_rc_keep(lv_event_t *e) {
  (void)e;
  rc_close();
  if (s_cb.on_record_confirmed) s_cb.on_record_confirmed();
}

void ui8_record_confirm(int grams, int lo, int hi, const char *why) {
  if (g_rcSheet) return;                       // already asking
  lv_obj_t *s = sheet_new();
  g_rcSheet = s;
  sheet_head(s, T(RC_TITLE), ev_rc_cancel, NULL, 0, NULL);

  lv_obj_t *b = sheet_body(s);
  lv_obj_set_style_pad_row(b, 10, 0);

  // The reading itself, in the size the Scale tab shows it, because that is
  // the number being questioned.
  char buf[96];
  fmt_weight(grams, buf, sizeof(buf));         // honours the units setting
  lv_obj_t *big = label(b, buf, CLR_INK, &lv_font_montserrat_28);
  lv_obj_set_style_pad_top(big, 6, 0);

  snprintf(buf, sizeof(buf), T(RC_BAND), lo, hi);
  label(b, buf, CLR_INK, f20());

  snprintf(buf, sizeof(buf), T(RC_HINT), why ? why : "");
  lv_obj_t *hint = label(b, buf, CLR_MUTED, f16());
  lv_obj_set_width(hint, 440);
  lv_label_set_long_mode(hint, LV_LABEL_LONG_WRAP);

  // Cancel takes the filled bottom slot that every other sheet gives to Save,
  // because here leaving is the safe answer -- and the bottom of the panel is
  // where the thumb of the hand not holding the baby already is. Recording
  // anyway sits above it, outlined: reachable, deliberately not the default.
  lv_obj_t *keep = sheet_btn(s, T(RC_KEEP), lv_pct(100), ev_rc_keep, NULL);
  lv_obj_set_width(keep, lv_pct(100));
  sheet_save(s, T(BTN_CANCEL), ev_rc_cancel);
}

// ---------- scale picker ----------
// WHY A SHEET AND NOT A TAB: this is the one screen a brand-new device has to
// show before anything else can work -- no scale address means no weight, and
// no tab worth looking at. It covers everything, the tab bar included, so it
// cannot be navigated away from by accident, and it is the only way to learn a
// scale's BLE address without a computer.
static void ev_scan_pick(lv_event_t *e) {
  const char *mac = (const char *)lv_event_get_user_data(e);
  if (mac && s_cb.on_scan_pick) s_cb.on_scan_pick(mac);
}
static void ev_scan_close(lv_event_t *e) {
  (void)e;
  if (s_cb.on_scan_close) s_cb.on_scan_close();
  ui8_scan_close();
}
static void ev_scan_open(lv_event_t *e) {
  (void)e;
  if (s_cb.on_scan_open) s_cb.on_scan_open();
}

bool ui8_scan_is_open(void) { return g_scanSheet != NULL; }

void ui8_scan_open(const char *curMac) {
  if (g_scanSheet) return;
  lv_obj_t *s = sheet_new();
  g_scanSheet = s;
  // "Scan again": without it, a user who reads "is it awake?", goes and wakes
  // the scale, then comes back has no way to retry except closing the sheet and
  // reopening it -- on the one screen a new device cannot get past.
  sheet_head(s, T(SC_PICK), ev_scan_close, T(SC_AGAIN), 120, ev_scan_open);

  g_scanCur = label(s, "", CLR_MUTED, f16());
  { char b[64];
    snprintf(b, sizeof(b), "%s: %s", T(M_SCALE),
             (curMac && curMac[0]) ? curMac : T(SC_NOTSET));
    lv_label_set_text(g_scanCur, b); }
  g_scanStatus = label(s, T(SC_SCANNING), CLR_TEAL_D, f16());

  g_scanList = lv_obj_create(s); lv_obj_remove_style_all(g_scanList);
  lv_obj_set_width(g_scanList, lv_pct(100));
  lv_obj_set_flex_grow(g_scanList, 1);
  lv_obj_set_flex_flow(g_scanList, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(g_scanList, 6, 0);
}

void ui8_scan_close(void) {
  if (!g_scanSheet) return;
  lv_obj_del(g_scanSheet);
  g_scanSheet = g_scanList = g_scanStatus = g_scanCur = NULL;
  sheet_closed();
}

void ui8_scan_clear(void) { if (g_scanList) lv_obj_clean(g_scanList); }

void ui8_set_scale_mac(const char *mac) {
  snprintf(s_scaleMac, sizeof(s_scaleMac), "%s", mac ? mac : "");
  more_paint_setup();
}

void ui8_scan_status(const char *txt) {
  if (g_scanStatus) lv_label_set_text(g_scanStatus, txt ? txt : "");
}

void ui8_scan_add(const char *name, const char *mac, int rssi) {
  if (!g_scanList || !mac) return;
  const uint32_t n = lv_obj_get_child_cnt(g_scanList);
  if (n >= UI8_SCAN_MAX) return;
  // The row's callback keeps this pointer, so it has to outlive the call. It
  // points into g_scanMac rather than at the caller's buffer, which the app
  // reuses on the next scan.
  snprintf(g_scanMac[n], sizeof(g_scanMac[n]), "%s", mac);

  lv_obj_t *r = card(g_scanList);
  // card() pads 8 all round, so a TOUCH_MIN row leaves 28 px of content for two
  // lines of 16 and 14 px type -- they collided. 58 gives 42 px, which fits
  // them with air, and the row is still well over the 44 px touch minimum.
  lv_obj_set_size(r, lv_pct(100), 58);
  lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_clear_flag(r, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_event_cb(r, ev_scan_pick, LV_EVENT_CLICKED, g_scanMac[n]);

  { char b[16]; snprintf(b, sizeof(b), "%d dBm", rssi);
    lv_obj_t *rs = label(r, b, CLR_MUTED, &lv_font_montserrat_14);
    lv_obj_align(rs, LV_ALIGN_RIGHT_MID, 0, 0); }

  if (name && name[0]) {
    lv_obj_t *nm = label(r, name, CLR_INK, f16());
    lv_obj_align(nm, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_t *ad = label(r, mac, CLR_MUTED, &lv_font_montserrat_14);
    lv_obj_align(ad, LV_ALIGN_TOP_LEFT, 0, 24);
  } else {
    // Nameless advertiser: printing the address as both the title and the
    // subtitle just said the same thing twice. One line, centred.
    lv_obj_t *ad = label(r, mac, CLR_INK, f16());
    lv_obj_align(ad, LV_ALIGN_LEFT_MID, 0, 0);
  }
}

// ---------- setup sheets: Wi-Fi, keyboard, broker, baby ----------
// Between them these cover everything a brand-new device has to be told. They
// share the chrome helpers above and one rule: only ONE sheet is up at a time.
// A sheet that raises another closes itself first and is rebuilt from the
// staging statics when the second is dismissed, so there is no stack to keep
// consistent across a language switch (which deletes the whole top layer).
static void kb_open(int purpose, int back, const char *title, const char *initial,
                    bool numeric, int maxlen);
static void mqtt_open(void);
static void baby_open(void);

// ---- the four values on the More tab ----
static void setup_val(lv_obj_t *l, const char *txt, const lv_font_t *font) {
  if (!l) return;
  const bool have = txt && txt[0];
  lv_label_set_text(l, have ? txt : T(SC_NOTSET));
  lv_obj_set_style_text_font(l, (have && font) ? font : f16(), 0);
  lv_obj_align(l, LV_ALIGN_LEFT_MID, 0, 0);
}
static void more_paint_setup(void) {
  setup_val(g_wifiSsidLbl, s_wifiSsid, NULL);
  setup_val(g_scaleMacLbl, s_scaleMac, &lv_font_montserrat_14);
  setup_val(g_mqttLbl,     s_mqLive,   NULL);
  char b[48];
  if (s_bbLiveG > 0) snprintf(b, sizeof(b), "%d g   %04d-%02d-%02d",
                              s_bbLiveG, s_bbLiveY, s_bbLiveM, s_bbLiveD);
  else               snprintf(b, sizeof(b), "%s", T(BB_OFF));
  setup_val(g_babyLbl, b, NULL);
}
void ui8_set_wifi_ssid(const char *ssid) {
  snprintf(s_wifiSsid, sizeof(s_wifiSsid), "%s", ssid ? ssid : "");
  more_paint_setup();
}

// ---- a tappable "caption ..... value" row, used by both forms ----
static lv_obj_t *form_row(lv_obj_t *par, const char *cap, const char *val,
                          lv_event_cb_t cb, void *user) {
  lv_obj_t *r = card(par);
  lv_obj_set_size(r, lv_pct(100), TOUCH_MIN);
  lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(r, cb, LV_EVENT_CLICKED, user);
  lv_obj_t *c = label(r, cap, CLR_MUTED, f16());
  lv_obj_align(c, LV_ALIGN_LEFT_MID, 0, 0);
  lv_obj_t *v = label(r, (val && val[0]) ? val : T(SC_NOTSET), CLR_INK, f16());
  lv_obj_set_width(v, 300);
  lv_label_set_long_mode(v, LV_LABEL_LONG_DOT);
  lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
  lv_obj_align(v, LV_ALIGN_RIGHT_MID, 0, 0);
  return v;
}

// ---------- Wi-Fi picker ----------
static void ev_wifi_close(lv_event_t *e) {
  (void)e;
  if (s_cb.on_wifi_close) s_cb.on_wifi_close();
  ui8_wifi_close();
}
static void ev_wifi_open(lv_event_t *e) {
  (void)e;
  ui8_wifi_open(s_wifiSsid);
  if (s_cb.on_wifi_open) s_cb.on_wifi_open();
}
static void ev_wifi_pick(lv_event_t *e) {
  ui8_wifi_pick((int)(intptr_t)lv_event_get_user_data(e));
}
void ui8_wifi_pick(int i) {
  if (i < 0 || i >= UI8_WIFI_MAX || !g_wfSsid[i][0]) return;
  snprintf(s_wfPick, sizeof(s_wfPick), "%s", g_wfSsid[i]);
  const bool secure = g_wfSec[i];
  ui8_wifi_close();
  // An open network has nothing to ask for; raising an empty keyboard and
  // making the user press OK on it would be theatre.
  if (!secure) { if (s_cb.on_wifi_save) s_cb.on_wifi_save(s_wfPick, ""); return; }
  char ttl[72]; snprintf(ttl, sizeof(ttl), T(WF_PASS), s_wfPick);
  kb_open(KBP_WIFI_PASS, KBB_WIFI, ttl, "", false, 63);
}

bool ui8_wifi_is_open(void) { return g_wfSheet != NULL; }

void ui8_wifi_open(const char *curSsid) {
  if (g_wfSheet) return;
  lv_obj_t *s = sheet_new();
  g_wfSheet = s;
  sheet_head(s, T(WF_PICK), ev_wifi_close, T(SC_AGAIN), 120, ev_wifi_open);

  g_wfCur = label(s, "", CLR_MUTED, f16());
  { char b[64];
    snprintf(b, sizeof(b), "%s: %s", T(M_WIFI),
             (curSsid && curSsid[0]) ? curSsid : T(SC_NOTSET));
    lv_label_set_text(g_wfCur, b); }
  g_wfStatus = label(s, T(SC_SCANNING), CLR_TEAL_D, f16());

  g_wfList = sheet_body(s);
}

void ui8_wifi_close(void) {
  if (!g_wfSheet) return;
  lv_obj_del(g_wfSheet);
  g_wfSheet = g_wfList = g_wfStatus = g_wfCur = NULL;
  sheet_closed();
}

void ui8_wifi_clear(void) { if (g_wfList) lv_obj_clean(g_wfList); }

void ui8_wifi_status(const char *txt) {
  if (g_wfStatus) lv_label_set_text(g_wfStatus, txt ? txt : "");
}

// Signal strength as four bars, not "-67 dBm". Nobody picks a network by
// decibels, and the number was the widest thing on the row. Drawn from four
// rectangles rather than a glyph: Montserrat's symbol set has a single flat
// LV_SYMBOL_WIFI with no levels in it.
static void rssi_bars(lv_obj_t *par, int rssi) {
  static const int h[4] = {6, 10, 14, 18};
  const int lit = rssi >= -55 ? 4 : rssi >= -65 ? 3 : rssi >= -75 ? 2 : 1;
  for (int i = 0; i < 4; i++) {
    lv_obj_t *b = lv_obj_create(par); lv_obj_remove_style_all(b);
    lv_obj_set_size(b, 5, h[i]);
    lv_obj_set_style_radius(b, 1, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(i < lit ? CLR_TEAL : CLR_LINE), 0);
    // Right-aligned, 8 px pitch, and nudged down so all four share a baseline.
    lv_obj_align(b, LV_ALIGN_RIGHT_MID, -(3 - i) * 8, (18 - h[i]) / 2);
  }
}

// An SSID is arbitrary bytes from somebody else's router: CJK, Hangul, emoji,
// a stray 0x80. No font on this device covers that, and LVGL draws a missing
// glyph as a filled box -- a scan in a dense building came back as rows of
// tofu. Every codepoint the active face cannot draw becomes '?', so the row
// stays legible and still says how long the name is. It is not decoration:
// the alternative was a row you cannot read AND cannot tell apart.
static void ssid_safe(const char *in, char *out, size_t n) {
  const lv_font_t *f = f16();
  lv_font_glyph_dsc_t d;
  uint32_t i = 0; size_t o = 0;
  while (in[i] && o + 1 < n) {
    const uint32_t at = i;
    const uint32_t cp = _lv_txt_encoded_next(in, &i);
    if (!cp || i <= at) break;
    const size_t len = i - at;
    if (cp >= 0x20 && lv_font_get_glyph_dsc(f, &d, cp, 0) && o + len + 1 <= n) {
      memcpy(out + o, in + at, len); o += len;
    } else {
      out[o++] = '?';
    }
  }
  out[o] = '\0';
}

void ui8_wifi_add(const char *ssid, int rssi, bool secure) {
  if (!g_wfList || !ssid || !ssid[0]) return;
  const uint32_t n = lv_obj_get_child_cnt(g_wfList);
  if (n >= UI8_WIFI_MAX) return;
  snprintf(g_wfSsid[n], sizeof(g_wfSsid[n]), "%s", ssid);
  g_wfSec[n] = secure;

  lv_obj_t *r = card(g_wfList);
  lv_obj_set_size(r, lv_pct(100), TOUCH_MIN);
  lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(r, ev_wifi_pick, LV_EVENT_CLICKED, (void *)(intptr_t)n);

  rssi_bars(r, rssi);
  // Only the exception is labelled. A padlock on every secured row is noise;
  // "open" on the one row that will not ask for a password is information --
  // and LVGL's symbol font has no padlock glyph to draw anyway.
  if (!secure) {
    lv_obj_t *op = label(r, T(WF_OPEN), CLR_AMBER, f16());
    lv_obj_align(op, LV_ALIGN_RIGHT_MID, -40, 0);   // clear of the 29 px bars
  }
  char safe[96]; ssid_safe(ssid, safe, sizeof(safe));
  lv_obj_t *nm = label(r, safe, CLR_INK, f16());
  lv_obj_set_width(nm, 290);
  lv_label_set_long_mode(nm, LV_LABEL_LONG_DOT);
  lv_obj_align(nm, LV_ALIGN_LEFT_MID, 0, 0);
}

// ---------- the keyboard ----------
// One sheet for every string the device needs typed. The text is NOT masked,
// deliberately: a Wi-Fi passphrase typed blind on a 480x320 panel with no
// backspace-and-check is a guaranteed second attempt, and the screen is in the
// owner's home, held by the owner, for the ten seconds it takes.
static void ev_kb_cancel(lv_event_t *e);
static void ev_kb_ready(lv_event_t *e);

// LVGL's stock layout packs 12 cells into the top row and weights them 5-4-7,
// which on a 480 px panel makes a letter key 37 px wide -- under the 44 px
// minimum every other control on this device meets, on the one screen where a
// mistyped character costs a reboot. These maps are the same keys re-arranged
// into four rows of ten equal cells: 48 px wide, 47 tall. The mode keys keep
// LVGL's exact texts ("1#", "ABC", "abc", LV_SYMBOL_OK, LV_SYMBOL_CLOSE)
// because lv_keyboard_def_event_cb dispatches on the TEXT, not on an index.
#define KBW LV_BTNMATRIX_CTRL_POPOVER | 1        /* a letter: popover preview */
#define KBC LV_KEYBOARD_CTRL_BTN_FLAGS | 1       /* a control key, 1 cell     */
static const char *kb_map_lc[] = {   /* non-const array: lv_keyboard_set_map takes char *[] */
  "q", "w", "e", "r", "t", "y", "u", "i", "o", "p", "\n",
  "a", "s", "d", "f", "g", "h", "j", "k", "l", LV_SYMBOL_BACKSPACE, "\n",
  "1#", "z", "x", "c", "v", "b", "n", "m", ".", LV_SYMBOL_OK, "\n",
  "ABC", " ", LV_SYMBOL_CLOSE, ""
};
static const char *kb_map_uc[] = {   /* non-const array: lv_keyboard_set_map takes char *[] */
  "Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P", "\n",
  "A", "S", "D", "F", "G", "H", "J", "K", "L", LV_SYMBOL_BACKSPACE, "\n",
  "1#", "Z", "X", "C", "V", "B", "N", "M", ".", LV_SYMBOL_OK, "\n",
  "abc", " ", LV_SYMBOL_CLOSE, ""
};
static const char *kb_map_sp[] = {   /* non-const array: lv_keyboard_set_map takes char *[] */
  "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "\n",
  "@", "#", "$", "%", "&", "*", "(", ")", "-", "_", "\n",
  "!", "?", "/", "\\", ":", ";", "'", "\"", "+", LV_SYMBOL_BACKSPACE, "\n",
  "abc", " ", LV_SYMBOL_OK, LV_SYMBOL_CLOSE, ""
};
static const lv_btnmatrix_ctrl_t kb_ctrl_txt[] = {
  KBW, KBW, KBW, KBW, KBW, KBW, KBW, KBW, KBW, KBW,
  KBW, KBW, KBW, KBW, KBW, KBW, KBW, KBW, KBW, LV_BTNMATRIX_CTRL_CHECKED | 1,
  KBC, KBW, KBW, KBW, KBW, KBW, KBW, KBW, KBW, KBC,
  LV_KEYBOARD_CTRL_BTN_FLAGS | 2, 6, LV_KEYBOARD_CTRL_BTN_FLAGS | 2
};
static const lv_btnmatrix_ctrl_t kb_ctrl_sp[] = {
  KBW, KBW, KBW, KBW, KBW, KBW, KBW, KBW, KBW, KBW,
  KBW, KBW, KBW, KBW, KBW, KBW, KBW, KBW, KBW, KBW,
  KBW, KBW, KBW, KBW, KBW, KBW, KBW, KBW, KBW, LV_BTNMATRIX_CTRL_CHECKED | 1,
  LV_KEYBOARD_CTRL_BTN_FLAGS | 2, 4, LV_KEYBOARD_CTRL_BTN_FLAGS | 2,
  LV_KEYBOARD_CTRL_BTN_FLAGS | 2
};

static void kb_close(void) {
  if (!g_kbSheet) return;
  lv_obj_del(g_kbSheet);
  g_kbSheet = g_kbTa = NULL;
  sheet_closed();
}
static void kb_open(int purpose, int back, const char *title, const char *initial,
                    bool numeric, int maxlen) {
  if (g_kbSheet) return;
  s_kbPurpose = purpose; s_kbBack = back;
  lv_obj_t *s = sheet_new();
  g_kbSheet = s;
  sheet_head(s, title, ev_kb_cancel, NULL, 0, NULL);

  g_kbTa = lv_textarea_create(s);
  lv_obj_set_width(g_kbTa, lv_pct(100));
  lv_obj_set_height(g_kbTa, TOUCH_MIN);
  lv_textarea_set_one_line(g_kbTa, true);
  lv_textarea_set_max_length(g_kbTa, (uint32_t)maxlen);
  lv_textarea_set_text(g_kbTa, initial ? initial : "");
  // Montserrat, not f16(): what gets typed here is a passphrase, a hostname or
  // a number, and the keyboard can only produce ASCII in the first place.
  lv_obj_set_style_text_font(g_kbTa, &lv_font_montserrat_16, 0);
  lv_obj_set_style_border_color(g_kbTa, lv_color_hex(CLR_TEAL), LV_STATE_FOCUSED);

  lv_obj_t *kb = lv_keyboard_create(s);
  // The number pad is already 4 columns of 120 px; only the text modes need
  // re-laying out.
  lv_keyboard_set_map(kb, LV_KEYBOARD_MODE_TEXT_LOWER,   kb_map_lc, kb_ctrl_txt);
  lv_keyboard_set_map(kb, LV_KEYBOARD_MODE_TEXT_UPPER,   kb_map_uc, kb_ctrl_txt);
  lv_keyboard_set_map(kb, LV_KEYBOARD_MODE_SPECIAL,      kb_map_sp, kb_ctrl_sp);
  lv_keyboard_set_mode(kb, numeric ? LV_KEYBOARD_MODE_NUMBER : LV_KEYBOARD_MODE_TEXT_LOWER);
  lv_keyboard_set_textarea(kb, g_kbTa);
  lv_obj_set_width(kb, lv_pct(100));
  // The constructor sizes it to half the parent and aligns it bottom; under the
  // sheet's flex column it takes whatever is left instead, which on 320 px is
  // ~190 -- four rows of 47, each key still over the 44 px minimum.
  lv_obj_set_flex_grow(kb, 1);
  lv_obj_set_style_text_font(kb, &lv_font_montserrat_16, LV_PART_ITEMS);
  lv_obj_set_style_bg_color(kb, lv_color_hex(CLR_TEAL), LV_PART_ITEMS | LV_STATE_PRESSED);
  lv_obj_add_event_cb(kb, ev_kb_ready,  LV_EVENT_READY,  NULL);
  lv_obj_add_event_cb(kb, ev_kb_cancel, LV_EVENT_CANCEL, NULL);
}
static void kb_back(int back) {
  if (back == KBB_MQTT) mqtt_open();
  else if (back == KBB_BABY) baby_open();
  else if (back == KBB_WIFI) {
    // Put the picker back AND rescan. The list went away with the sheet, and a
    // picker showing nothing with no way to refill it is worse than no picker.
    ui8_wifi_open(s_wifiSsid);
    if (s_cb.on_wifi_open) s_cb.on_wifi_open();
  }
}
static void ev_kb_cancel(lv_event_t *e) {
  (void)e;
  const int back = s_kbBack;
  s_kbPurpose = KBP_NONE; s_kbBack = KBB_NONE;
  kb_close();
  kb_back(back);
}
static void ev_kb_ready(lv_event_t *e) {
  (void)e;
  // Copy before closing: the textarea owns the string and kb_close() frees it.
  char txt[80];
  snprintf(txt, sizeof(txt), "%s", g_kbTa ? lv_textarea_get_text(g_kbTa) : "");
  const int purpose = s_kbPurpose, back = s_kbBack;
  s_kbPurpose = KBP_NONE; s_kbBack = KBB_NONE;
  kb_close();
  switch (purpose) {
    case KBP_WIFI_PASS:
      if (s_cb.on_wifi_save) s_cb.on_wifi_save(s_wfPick, txt);
      return;                                   // the app restarts; nothing to go back to
    case KBP_MQ_ADDR:   snprintf(s_mqAddr, sizeof(s_mqAddr), "%s", txt); break;
    case KBP_MQ_USER:   snprintf(s_mqUser, sizeof(s_mqUser), "%s", txt); break;
    case KBP_MQ_PASS:   snprintf(s_mqPass, sizeof(s_mqPass), "%s", txt); break;
    case KBP_BB_WEIGHT: s_bbG = atoi(txt); break;
    default: break;
  }
  kb_back(back);
}

// ---------- broker form ----------
// Splits "host:port" the way it is written down. Only a trailing all-digit
// group after the LAST colon counts as a port, so a bare hostname -- or an
// address with colons of its own -- keeps every character.
static void mqtt_split(const char *addr, char *host, size_t hn, int *port) {
  snprintf(host, hn, "%s", addr ? addr : "");
  *port = 1883;
  char *c = strrchr(host, ':');
  if (!c || !c[1]) return;
  for (const char *d = c + 1; *d; d++) if (*d < '0' || *d > '9') return;
  const int p = atoi(c + 1);
  if (p <= 0 || p > 65535) return;
  *port = p; *c = '\0';
}
static void ev_mqtt_close(lv_event_t *e) { (void)e; ui8_mqtt_close(); }
static void ev_mqtt_open(lv_event_t *e)  { (void)e; mqtt_open(); }
static void ev_mqtt_find(lv_event_t *e) {
  (void)e;
  ui8_mqtt_status(T(MQ_SEARCHING));
  if (s_cb.on_mqtt_find) s_cb.on_mqtt_find();
}
static void ev_mqtt_row(lv_event_t *e) {
  const int which = (int)(intptr_t)lv_event_get_user_data(e);
  ui8_mqtt_close();
  if (which == 0)      kb_open(KBP_MQ_ADDR, KBB_MQTT, T(MQ_HOST), s_mqAddr, false, 79);
  else if (which == 1) kb_open(KBP_MQ_USER, KBB_MQTT, T(MQ_USER), s_mqUser, false, 32);
  else                 kb_open(KBP_MQ_PASS, KBB_MQTT, T(MQ_PASS), s_mqPass, false, 64);
}
static void ev_mqtt_save(lv_event_t *e) {
  (void)e;
  char host[80]; int port = 1883;
  mqtt_split(s_mqAddr, host, sizeof(host), &port);
  snprintf(s_mqLive, sizeof(s_mqLive), "%s", s_mqAddr);   // the edit is now the truth
  ui8_mqtt_close();
  more_paint_setup();
  if (s_cb.on_mqtt_save) s_cb.on_mqtt_save(host, port, s_mqUser, s_mqPass);
}
void ui8_mqtt_open(void) { mqtt_open(); }
static void mqtt_open(void) {
  if (g_mqSheet) return;
  lv_obj_t *s = sheet_new();
  g_mqSheet = s;
  sheet_head(s, T(MQ_TITLE), ev_mqtt_close, T(MQ_FIND), 170, ev_mqtt_find);
  g_mqStatus = label(s, "", CLR_TEAL_D, f16());
  lv_obj_t *b = sheet_body(s);
  g_mqVal[0] = form_row(b, T(MQ_HOST), s_mqAddr, ev_mqtt_row, (void *)(intptr_t)0);
  g_mqVal[1] = form_row(b, T(MQ_USER), s_mqUser, ev_mqtt_row, (void *)(intptr_t)1);
  { char dots[17]; size_t n = strlen(s_mqPass); if (n > 16) n = 16;
    memset(dots, '*', n); dots[n] = '\0';
    g_mqVal[2] = form_row(b, T(MQ_PASS), dots, ev_mqtt_row, (void *)(intptr_t)2); }
  sheet_save(s, T(SET_SAVE), ev_mqtt_save);
}
bool ui8_mqtt_is_open(void) { return g_mqSheet != NULL; }
void ui8_mqtt_close(void) {
  if (!g_mqSheet) return;
  lv_obj_del(g_mqSheet);
  g_mqSheet = g_mqStatus = NULL;
  g_mqVal[0] = g_mqVal[1] = g_mqVal[2] = NULL;
  sheet_closed();
}
void ui8_mqtt_status(const char *txt) {
  if (g_mqStatus) lv_label_set_text(g_mqStatus, txt ? txt : "");
}
// The port is only ever written out when it is NOT the default, so the common
// case shows a bare address instead of a number everyone has to read past.
static void mqtt_fmt(char *out, size_t n, const char *host, int port) {
  if (port > 0 && port != 1883) snprintf(out, n, "%s:%d", host, port);
  else                          snprintf(out, n, "%s", host);
}
void ui8_set_mqtt(const char *host, int port, const char *user, const char *pass) {
  // NULL leaves a field alone. The app calls this once at boot with the live
  // configuration, so this is also what the More row is showing.
  if (host) {
    mqtt_fmt(s_mqAddr, sizeof(s_mqAddr), host, port);
    snprintf(s_mqLive, sizeof(s_mqLive), "%s", s_mqAddr);
  }
  if (user) snprintf(s_mqUser, sizeof(s_mqUser), "%s", user);
  if (pass) snprintf(s_mqPass, sizeof(s_mqPass), "%s", pass);
  more_paint_setup();
}
void ui8_mqtt_suggest(const char *host, int port) {
  if (!host || !host[0]) return;
  mqtt_fmt(s_mqAddr, sizeof(s_mqAddr), host, port);
  if (g_mqVal[0]) {                       // fill the field in under the user
    setup_val(g_mqVal[0], s_mqAddr, NULL);
    lv_obj_align(g_mqVal[0], LV_ALIGN_RIGHT_MID, 0, 0);
  }
}

// ---------- baby form ----------
// Birth weight and birth date are the plausibility band's only inputs: they are
// what lets the firmware tell a newborn from a cat, a stack of laundry or a
// hand resting on the pad. Leaving the weight at 0 switches the check off
// rather than rejecting everything, so this form is genuinely optional.
#define BB_Y0 2015
#define BB_Y1 2040
static int days_in_month(int y, int m) {
  static const int d[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (m < 1 || m > 12) return 31;
  if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) return 29;
  return d[m - 1];
}
static void bb_opts(char *buf, size_t n, int lo, int hi, int pad) {
  size_t k = 0;
  for (int v = lo; v <= hi && k + 8 < n; v++)
    k += (size_t)snprintf(buf + k, n - k, pad == 4 ? "%s%04d" : "%s%02d",
                          v == lo ? "" : "\n", v);
}
static lv_obj_t *bb_roller(lv_obj_t *par, const char *opts, int sel) {
  lv_obj_t *r = lv_roller_create(par);
  lv_roller_set_options(r, opts, LV_ROLLER_MODE_NORMAL);
  lv_roller_set_visible_row_count(r, 3);
  lv_obj_set_width(r, 146);
  lv_obj_set_style_text_font(r, &lv_font_montserrat_20, 0);
  lv_obj_set_style_text_color(r, lv_color_hex(CLR_INK), 0);
  lv_obj_set_style_bg_color(r, lv_color_hex(CLR_CARD), 0);
  lv_obj_set_style_border_width(r, 0, 0);
  lv_obj_set_style_radius(r, 10, 0);
  lv_obj_set_style_bg_color(r, lv_color_hex(CLR_TEAL), LV_PART_SELECTED);
  lv_obj_set_style_text_color(r, lv_color_hex(0xFFFFFF), LV_PART_SELECTED);
  lv_roller_set_selected(r, (uint16_t)(sel < 0 ? 0 : sel), LV_ANIM_OFF);
  return r;
}
static void ev_baby_close(lv_event_t *e) { (void)e; ui8_baby_close(); }
static void ev_baby_open(lv_event_t *e)  { (void)e; baby_open(); }
static void ev_baby_weight(lv_event_t *e) {
  (void)e;
  char cur[12]; snprintf(cur, sizeof(cur), "%d", s_bbG > 0 ? s_bbG : 0);
  ui8_baby_close();
  kb_open(KBP_BB_WEIGHT, KBB_BABY, T(BB_WEIGHT), s_bbG > 0 ? cur : "", true, 5);
}
static void ev_baby_save(lv_event_t *e) {
  (void)e;
  if (g_bbRoll[0]) {
    const int y = BB_Y0 + (int)lv_roller_get_selected(g_bbRoll[0]);
    const int m = 1 + (int)lv_roller_get_selected(g_bbRoll[1]);
    int d = 1 + (int)lv_roller_get_selected(g_bbRoll[2]);
    // The day roller always offers 31. Clamping beats hiding days, which would
    // mean rebuilding the roller on every month change and silently moving the
    // selection under the finger.
    const int dim = days_in_month(y, m);
    if (d > dim) d = dim;
    s_bbY = y; s_bbM = m; s_bbD = d;
  }
  s_bbLiveG = s_bbG; s_bbLiveY = s_bbY; s_bbLiveM = s_bbM; s_bbLiveD = s_bbD;
  ui8_baby_close();
  more_paint_setup();
  if (s_cb.on_baby_save) s_cb.on_baby_save(s_bbG, s_bbY, s_bbM, s_bbD);
}
void ui8_baby_open(void) { baby_open(); }
static void baby_open(void) {
  if (g_bbSheet) return;
  lv_obj_t *s = sheet_new();
  g_bbSheet = s;
  sheet_head(s, T(BB_TITLE), ev_baby_close, NULL, 0, NULL);
  lv_obj_t *b = sheet_body(s);

  { char w[24];
    if (s_bbG > 0) snprintf(w, sizeof(w), "%d g", s_bbG);
    else           snprintf(w, sizeof(w), "%s", T(SC_NOTSET));
    g_bbWeightVal = form_row(b, T(BB_WEIGHT), w, ev_baby_weight, NULL); }

  label(b, T(BB_DATE), CLR_MUTED, f16());
  { lv_obj_t *row = lv_obj_create(b); lv_obj_remove_style_all(row);
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row, 8, 0);
    char o[192];
    bb_opts(o, sizeof(o), BB_Y0, BB_Y1, 4);
    g_bbRoll[0] = bb_roller(row, o, s_bbY - BB_Y0);
    bb_opts(o, sizeof(o), 1, 12, 2);
    g_bbRoll[1] = bb_roller(row, o, s_bbM - 1);
    bb_opts(o, sizeof(o), 1, 31, 2);
    g_bbRoll[2] = bb_roller(row, o, s_bbD - 1); }

  sheet_save(s, T(SET_SAVE2), ev_baby_save);
}
void ui8_baby_close(void) {
  if (!g_bbSheet) return;
  lv_obj_del(g_bbSheet);
  g_bbSheet = g_bbWeightVal = NULL;
  g_bbRoll[0] = g_bbRoll[1] = g_bbRoll[2] = NULL;
  sheet_closed();
}
void ui8_set_baby(int grams, int year, int mon, int day) {
  s_bbG = grams;
  if (year >= BB_Y0 && year <= BB_Y1) s_bbY = year;
  if (mon  >= 1 && mon  <= 12)        s_bbM = mon;
  if (day  >= 1 && day  <= 31)        s_bbD = day;
  s_bbLiveG = s_bbG; s_bbLiveY = s_bbY; s_bbLiveM = s_bbM; s_bbLiveD = s_bbD;
  more_paint_setup();
}

void ui8_splash(const char *sub) {
  if (g_splash) return;
  lv_obj_t *s = lv_obj_create(lv_layer_top());
  lv_obj_remove_style_all(s);
  lv_obj_set_size(s, lv_pct(100), lv_pct(100));
  lv_obj_set_pos(s, 0, 0);
  lv_obj_set_style_bg_color(s, lv_color_hex(CLR_BG), 0);
  lv_obj_set_style_bg_opa(s, LV_OPA_COVER, 0);
  lv_obj_clear_flag(s, LV_OBJ_FLAG_SCROLLABLE);

  // A faint teal field behind the dial. One flat colour (mixed once, so no
  // gradient to band on RGB565) that lifts the dial off the ground and gives
  // the ripple something to travel across.
  lv_obj_t *field = lv_obj_create(s); lv_obj_remove_style_all(field);
  lv_obj_set_size(field, SPL_FIELD, SPL_FIELD);
  lv_obj_set_pos(field, SPL_CX - SPL_FIELD / 2, SPL_CY - SPL_FIELD / 2);
  lv_obj_set_style_radius(field, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(field, lv_color_mix(lv_color_hex(CLR_TEAL), lv_color_hex(CLR_BG), 18), 0);
  lv_obj_set_style_bg_opa(field, LV_OPA_COVER, 0);

  // The dial. A plain arc widget with its knob removed: the track in CLR_LINE,
  // the indicator in teal with round caps. Not clickable -- a finger on the
  // splash must not drag the boot progress around.
  lv_obj_t *arc = lv_arc_create(s);
  lv_obj_remove_style(arc, NULL, LV_PART_KNOB);
  lv_obj_clear_flag(arc, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_size(arc, SPL_RING, SPL_RING);
  lv_obj_set_pos(arc, SPL_CX - SPL_RING / 2, SPL_CY - SPL_RING / 2);
  lv_arc_set_rotation(arc, 135);
  lv_arc_set_bg_angles(arc, 0, SPL_SWEEP);
  lv_arc_set_range(arc, 0, SPL_SWEEP);
  lv_arc_set_value(arc, splash_sweep(UI8_BOOT_DISPLAY));
  lv_obj_set_style_arc_width(arc, SPL_RING_W, LV_PART_MAIN);
  lv_obj_set_style_arc_color(arc, lv_color_hex(CLR_LINE), LV_PART_MAIN);
  lv_obj_set_style_arc_rounded(arc, true, LV_PART_MAIN);
  lv_obj_set_style_arc_width(arc, SPL_RING_W, LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(arc, lv_color_hex(CLR_TEAL), LV_PART_INDICATOR);
  lv_obj_set_style_arc_rounded(arc, true, LV_PART_INDICATOR);
  g_splashArc = arc;
  // Milestone notches: a small light dot on the track at each step boundary,
  // so the ring reads as five segments and the fill is seen to land on a
  // mark rather than somewhere along a smooth sweep. Placed with LVGL's
  // integer trig (no libm), at the centre line of the track.
  for (int i = 0; i <= UI8_NBOOT; i++) {
    int ang = 135 + SPL_SWEEP * i / UI8_NBOOT;          // degrees, clockwise from 3 o'clock
    int r = (SPL_RING - SPL_RING_W) / 2;
    int cx = SPL_CX + (r * lv_trigo_cos((int16_t)ang)) / LV_TRIGO_SIN_MAX;
    int cy = SPL_CY + (r * lv_trigo_sin((int16_t)ang)) / LV_TRIGO_SIN_MAX;
    lv_obj_t *k = lv_obj_create(s); lv_obj_remove_style_all(k);
    lv_obj_set_size(k, 6, 6); lv_obj_set_pos(k, cx - 3, cy - 3);
    lv_obj_set_style_radius(k, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(k, lv_color_hex(CLR_CARD), 0);
    lv_obj_set_style_bg_opa(k, LV_OPA_COVER, 0);
  }

  // The mark, inside the dial: a weight resting on the pad. The pad is flush
  // under the disc (resting, not floating) and the pair sits a touch above the
  // ring's centre so the open bottom of the gauge does not read as a base.
  lv_obj_t *w = lv_obj_create(s); lv_obj_remove_style_all(w);
  lv_obj_set_size(w, 60, 60); lv_obj_set_pos(w, SPL_CX - 30, SPL_CY - 40);
  lv_obj_set_style_radius(w, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(w, lv_color_hex(CLR_TEAL), 0);
  lv_obj_set_style_bg_opa(w, LV_OPA_COVER, 0);
  lv_obj_t *pad = lv_obj_create(s); lv_obj_remove_style_all(pad);
  lv_obj_set_size(pad, 112, 11); lv_obj_set_pos(pad, SPL_CX - 56, SPL_CY + 20);
  lv_obj_set_style_radius(pad, 6, 0);
  lv_obj_set_style_bg_color(pad, lv_color_hex(CLR_TEAL_D), 0);
  lv_obj_set_style_bg_opa(pad, LV_OPA_COVER, 0);

  // The ripples, created hidden; UI8_BOOT_READY shows them and starts them
  // moving, half a period apart so one is always on its way out. Drawn above
  // the dial so they visibly cross the ring.
  for (int i = 0; i < 2; i++) {
    lv_obj_t *rp = lv_obj_create(s); lv_obj_remove_style_all(rp);
    lv_obj_set_style_radius(rp, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_color(rp, lv_color_hex(CLR_TEAL), 0);
    lv_obj_set_style_border_width(rp, 3, 0);
    lv_obj_set_style_border_opa(rp, LV_OPA_0, 0);
    lv_obj_add_flag(rp, LV_OBJ_FLAG_HIDDEN);
    splash_ripple_size(rp, SPL_RIPPLE_MIN);
    g_splashRipple[i] = rp;
  }

  lv_obj_t *n = label(s, SPLASH_NAME, CLR_INK, &lv_font_montserrat_28);
  lv_obj_set_pos(n, SPL_COL_X, 58);
  // Montserrat, not f16(): the build stamp is ASCII and this runs before any
  // language has been applied anyway.
  lv_obj_t *v = label(s, sub ? sub : "", CLR_MUTED, &lv_font_montserrat_14);
  lv_obj_set_pos(v, SPL_COL_X + 2, 96);
  // A hairline under the header, in the pad's colour, to tie the column to the
  // mark and separate the name from the list.
  lv_obj_t *rule = lv_obj_create(s); lv_obj_remove_style_all(rule);
  lv_obj_set_size(rule, 40, 3); lv_obj_set_pos(rule, SPL_COL_X + 2, 126);
  lv_obj_set_style_radius(rule, 2, 0);
  lv_obj_set_style_bg_color(rule, lv_color_hex(CLR_TEAL), 0);
  lv_obj_set_style_bg_opa(rule, LV_OPA_COVER, 0);

  // The checklist. Every row starts pending (hollow ring, muted text);
  // ui8_splash_step() restyles rows rather than rebuilding them, so a step is
  // a couple of style writes and a small invalidated area, not a redraw of
  // the whole splash on every milestone.
  for (int i = 0; i < UI8_NBOOT; i++) {
    int y = 148 + i * 30;
    lv_obj_t *d = lv_obj_create(s); lv_obj_remove_style_all(d);
    lv_obj_set_size(d, 14, 14); lv_obj_set_pos(d, SPL_COL_X + 2, y + 3);
    lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(d, 2, 0);
    lv_obj_set_style_border_color(d, lv_color_hex(CLR_LINE), 0);
    lv_obj_set_style_bg_color(d, lv_color_hex(CLR_TEAL), 0);
    lv_obj_set_style_bg_opa(d, LV_OPA_0, 0);
    g_splashDot[i] = d;
    lv_obj_t *r = label(s, SPLASH_STEP[i], CLR_MUTED, &lv_font_montserrat_16);
    lv_obj_set_pos(r, SPL_COL_X + 28, y);
    lv_obj_set_style_text_opa(r, LV_OPA_60, 0);
    g_splashRow[i] = r;
  }
  g_splash = s;
  ui8_splash_step(UI8_BOOT_DISPLAY);
}

void ui8_splash_pending(int step) {
  if (!g_splash || step < 0 || step >= UI8_NBOOT) return;
  lv_obj_t *d = g_splashDot[step], *r = g_splashRow[step];
  lv_obj_set_style_bg_opa(d, LV_OPA_0, 0);                          // hollow again
  lv_obj_set_style_border_color(d, lv_color_hex(CLR_TEAL), 0);      // but still live, not grey
  lv_obj_set_style_text_color(r, lv_color_hex(CLR_INK), 0);
  lv_obj_set_style_text_opa(r, LV_OPA_COVER, 0);
}

void ui8_splash_step(int step) {
  if (!g_splash) return;
  if (step < 0) step = 0;
  if (step > UI8_BOOT_READY) step = UI8_BOOT_READY;
  for (int i = 0; i < UI8_NBOOT; i++) {
    lv_obj_t *d = g_splashDot[i], *r = g_splashRow[i];
    if (i < step) {             // done: solid teal, text settles back to muted
      lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
      lv_obj_set_style_border_color(d, lv_color_hex(CLR_TEAL), 0);
      lv_obj_set_style_text_color(r, lv_color_hex(CLR_MUTED), 0);
      lv_obj_set_style_text_opa(r, LV_OPA_COVER, 0);
    } else if (i == step) {     // in progress: hollow teal ring, ink text
      lv_obj_set_style_bg_opa(d, LV_OPA_0, 0);
      lv_obj_set_style_border_color(d, lv_color_hex(CLR_TEAL), 0);
      lv_obj_set_style_text_color(r, lv_color_hex(CLR_INK), 0);
      lv_obj_set_style_text_opa(r, LV_OPA_COVER, 0);
    } else {                    // pending
      lv_obj_set_style_bg_opa(d, LV_OPA_0, 0);
      lv_obj_set_style_border_color(d, lv_color_hex(CLR_LINE), 0);
      lv_obj_set_style_text_color(r, lv_color_hex(CLR_MUTED), 0);
      lv_obj_set_style_text_opa(r, LV_OPA_60, 0);
    }
  }
  // Ease the ring from wherever it is to the new mark. Short, because app8
  // only pumps LVGL for a moment after each milestone; whatever is left of
  // the ease simply lands on the next pump, and a ring stopped part-way is
  // indistinguishable from a ring at rest.
  lv_anim_t a; lv_anim_init(&a);
  lv_anim_set_var(&a, g_splashArc);
  lv_anim_set_exec_cb(&a, splash_arc_exec);
  lv_anim_set_values(&a, lv_arc_get_value(g_splashArc), splash_sweep(step));
  lv_anim_set_time(&a, 240);
  lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
  lv_anim_start(&a);
  // The pulse is started once: a repeated READY would stack a second pair of
  // animations on the same two objects and the ripples would judder.
  if (step < UI8_BOOT_READY || !lv_obj_has_flag(g_splashRipple[0], LV_OBJ_FLAG_HIDDEN)) return;

  // Ready: the ring closes and the mark pulses -- a ripple every half period,
  // growing from inside the ring to the edge of the screen while it fades
  // out. This is the only free-running animation on the splash, and it starts
  // here because this is the first moment nothing blocking is left to freeze
  // it. The second ripple is the first one delayed by half a period; after its
  // first run the repeat keeps the offset.
  for (int i = 0; i < 2; i++) {
    lv_obj_t *rp = g_splashRipple[i];
    lv_obj_clear_flag(rp, LV_OBJ_FLAG_HIDDEN);
    lv_anim_init(&a);
    lv_anim_set_var(&a, rp);
    lv_anim_set_delay(&a, i * SPL_RIPPLE_MS / 2);
    lv_anim_set_time(&a, SPL_RIPPLE_MS);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_exec_cb(&a, splash_ripple_size);
    lv_anim_set_values(&a, SPL_RIPPLE_MIN, SPL_RIPPLE_MAX);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
    lv_anim_set_exec_cb(&a, splash_ripple_opa);
    lv_anim_set_values(&a, LV_OPA_70, LV_OPA_0);
    lv_anim_set_path_cb(&a, lv_anim_path_linear);
    lv_anim_start(&a);
  }
}
void ui8_splash_hide(void) {
  if (!g_splash) return;
  // No lv_anim_del() needed: lv_obj_destructor() drops the animations of every
  // object it tears down, children included, so the ring ease and the ripple
  // go with the tree -- here and in ui8_rebuild()'s lv_obj_clean() alike.
  lv_obj_del(g_splash);
  g_splash = g_splashArc = g_splashRipple[0] = g_splashRipple[1] = NULL;
}

void ui8_build(const ui8_cbs_t *cbs) {
  s_cb = *cbs;
  lv_obj_t *scr = lv_scr_act();
  lv_obj_set_style_bg_color(scr, lv_color_hex(CLR_BG), 0);
  // Inherited default, so labels that do not name a font still get CJK glyphs.
  lv_obj_set_style_text_font(scr, f16(), 0);
  lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
  build_topbar(scr);

  lv_obj_t *tv = lv_tabview_create(scr, LV_DIR_BOTTOM, 42);
  g_tabview = tv;
  lv_obj_set_pos(tv, 0, TOPBAR_H); lv_obj_set_size(tv, SCR_W, SCR_H - TOPBAR_H);
  // Tabs change via the bottom buttons only — no horizontal swipe. This removes the
  // slider-drag-swipes-tab problem at the source (and the partial-scroll grey state).
  lv_obj_clear_flag(lv_tabview_get_content(tv), LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_text_font(lv_tabview_get_tab_btns(tv), f16(), 0);
  // The bar is chrome and should recede; the Record button is the one thing on
  // the Scale tab you are meant to hit. Both were CLR_TEAL, so a full-width
  // teal button sitting above a teal bar read as a single block even with a
  // gap between them. Dark bar, bright selected cell, brightest button.
  lv_obj_set_style_bg_color(lv_tabview_get_tab_btns(tv), lv_color_hex(CLR_TEAL_D), 0);
  lv_obj_set_style_text_color(lv_tabview_get_tab_btns(tv), lv_color_hex(0xFFFFFF), 0);
  // The SELECTED tab. Only the base state was ever styled, so the checked one
  // fell through to LVGL's default theme accent -- blue text and a blue bar on
  // a teal background, which is close to unreadable on the panel. The buttons
  // are LV_PART_ITEMS of a btnmatrix; the line above only paints the strip
  // behind them, which is why this was easy to miss from the code alone.
  { lv_obj_t *bt = lv_tabview_get_tab_btns(tv);
    const lv_style_selector_t SEL = LV_PART_ITEMS | LV_STATE_CHECKED;
    lv_obj_set_style_bg_color(bt, lv_color_hex(CLR_TEAL), SEL);
    lv_obj_set_style_bg_opa(bt, LV_OPA_COVER, SEL);
    lv_obj_set_style_text_color(bt, lv_color_hex(0xFFFFFF), SEL);
    lv_obj_set_style_radius(bt, 0, SEL);
    // The darker bar IS the separation and the brighter cell IS the indicator;
    // neither needs a rule. A 2 px white border on LV_PART_MAIN was tried here
    // and removed: btnmatrix draws its items OVER the main border, so the
    // selected cell alone painted across the line and sat 2 px proud of its
    // neighbours -- the bar looked like one key had popped up.
    lv_obj_set_style_border_width(bt, 0, SEL);
    lv_obj_set_style_border_width(bt, 0, LV_PART_MAIN);
    // Pressed inherits the same default blue; give it a tint of the dark teal
    // so a tap reads as a tap and not as a glitch.
    const lv_style_selector_t PRS = LV_PART_ITEMS | LV_STATE_PRESSED;
    lv_obj_set_style_bg_color(bt, lv_color_hex(CLR_TEAL_D), PRS);
    lv_obj_set_style_bg_opa(bt, LV_OPA_50, PRS);
    lv_obj_set_style_text_color(bt, lv_color_hex(0xFFFFFF), PRS); }
  // Only the enabled tabs are built at all. lv_tabview shares the button row
  // evenly, so dropping three of seven makes the rest noticeably wider — which
  // is the point: unused tabs were stealing width from the ones in daily use.
  { int next = 0;
    for (int t = 0; t < UI8_NTAB; t++) s_tabIdx[t] = -1;
    for (int t = 0; t < UI8_NTAB; t++) {
      if (!(s_tabMask & UI8_TAB_BIT(t))) continue;
      const char *nm = t == UI8_TAB_SCALE   ? T(TAB_SCALE)
                     : t == UI8_TAB_LOG     ? T(TAB_LOG)
                     : t == UI8_TAB_GROWTH  ? T(TAB_GROWTH)
                     : t == UI8_TAB_WEIGHTS ? T(TAB_WEIGHTS)
                     : t == UI8_TAB_TODAY   ? T(TAB_TODAY)
                     : t == UI8_TAB_TARE    ? T(TAB_TARE)
                                            : T(TAB_MORE);
      lv_obj_t *pg = lv_tabview_add_tab(tv, nm);
      s_tabIdx[t] = next++;
      switch (t) {
        case UI8_TAB_SCALE:   build_scale(pg);   break;
        case UI8_TAB_LOG:     build_log(pg);     break;
        case UI8_TAB_GROWTH:  build_growth(pg);  break;
        case UI8_TAB_WEIGHTS: build_weights(pg); break;
        case UI8_TAB_TODAY:   build_today(pg);   break;
        case UI8_TAB_TARE:    build_tare(pg);    break;
        default:              build_more(pg);    break;
      }
    }
  }

  // toast on the top layer so it floats over any tab
  // f16(), NOT montserrat: this label shows translated text, and Montserrat
  // has no CJK glyphs — every Chinese toast drew as a row of tofu boxes in a
  // dark bar across the bottom of the screen. ASCII toasts still render:
  // lv_font_cjk_16 chains .fallback to montserrat_16 for Latin.
  g_toast = label(lv_layer_top(), "", 0xFFFFFF, f16());
  lv_obj_set_style_bg_color(g_toast, lv_color_hex(CLR_INK), 0);
  lv_obj_set_style_bg_opa(g_toast, LV_OPA_90, 0);
  lv_obj_set_style_pad_all(g_toast, 8, 0);
  lv_obj_set_style_radius(g_toast, 8, 0);
  lv_obj_align(g_toast, LV_ALIGN_BOTTOM_MID, 0, -52);
  lv_obj_add_flag(g_toast, LV_OBJ_FLAG_HIDDEN);
}

// ---------- rename sheet: what the four tare items are called ----------
// The names were four compile-time strings. A household that swaddles in a
// muslin, or weighs a hat, or simply speaks Chinese, could not say so -- and
// the name is not decoration: it is what the toast says when the item is
// weighed, and what the Scale tab's chip is labelled with.
//
// Two keypads on one sheet. ABC is the Latin one, laid out like the Wi-Fi
// keyboard's so the two do not disagree. 注音 is a real input method --
// zhuyin.h over a 5401-character dictionary -- rather than a list of preset
// names, because a preset list decides for the household what the baby wears.
//
// LAYOUT, and why the field is in the head rather than under it: 320 px holds
// the sheet's 10 px padding, a 44 px head, a 44 px candidate strip, two 6 px
// gaps and 200 px of keypad -- exactly four rows of 50. Giving the field a row
// of its own costs 50 and takes the keypad under the 44 px minimum, so the
// field IS the head, with Close beside it.
enum { RN_ABC = 0, RN_UPPER, RN_SYM, RN_ZY };
// The mode key is the one literal in these maps that is not ASCII. An image
// built UI8_NO_CJK has no face that can draw it and no dictionary behind it,
// so there the key is a wider space bar instead of a dead button.
// "" terminates a btnmatrix map, so the key cannot simply be blanked out --
// the whole row has to be a different row.
#ifndef UI8_NO_CJK
#define RN_ZY_KEY "注音"
#define RN_LAST_ROW(mode) mode, " ", RN_ZY_KEY, ""
#else
#define RN_LAST_ROW(mode) mode, " ", ""
#endif
static int s_rnMode = RN_ABC;
static char s_rnSym[64];                      // the 注音 being composed, UTF-8
#ifndef UI8_NO_CJK
static ZyCand s_rnCand[ZY_MAX_CAND];
static int s_rnNCand;
#define RN_SHOWN_CAND 12                      // 460 px of strip, scrollable past that
#endif

static void rn_close(void);
static void rn_set_mode(int m);
static void ev_rn_key(lv_event_t *e);
static void ev_rn_cand(lv_event_t *e);
static void ev_rn_close(lv_event_t *e) { (void)e; rn_close(); }

// Rows of ten, 48 px wide: the same grid as the Wi-Fi keyboard, for the same
// reason (LVGL's stock layout makes a 37 px key). The bottom row is 2-6-2.
#define RNW (LV_BTNMATRIX_CTRL_NO_REPEAT | LV_BTNMATRIX_CTRL_CLICK_TRIG | 1)
#define RNW2 (LV_BTNMATRIX_CTRL_NO_REPEAT | LV_BTNMATRIX_CTRL_CLICK_TRIG | 2)
#define RNW6 (LV_BTNMATRIX_CTRL_NO_REPEAT | LV_BTNMATRIX_CTRL_CLICK_TRIG | 6)
static const char *rn_map_lc[] = {
  "q", "w", "e", "r", "t", "y", "u", "i", "o", "p", "\n",
  "a", "s", "d", "f", "g", "h", "j", "k", "l", LV_SYMBOL_BACKSPACE, "\n",
  LV_SYMBOL_UP, "z", "x", "c", "v", "b", "n", "m", ".", LV_SYMBOL_OK, "\n",
  RN_LAST_ROW("1#")
};
static const char *rn_map_uc[] = {
  "Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P", "\n",
  "A", "S", "D", "F", "G", "H", "J", "K", "L", LV_SYMBOL_BACKSPACE, "\n",
  LV_SYMBOL_DOWN, "Z", "X", "C", "V", "B", "N", "M", ".", LV_SYMBOL_OK, "\n",
  RN_LAST_ROW("1#")
};
static const char *rn_map_sym[] = {
  "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "\n",
  "@", "#", "$", "%", "&", "*", "(", ")", "-", LV_SYMBOL_BACKSPACE, "\n",
  "!", "?", "/", ":", ";", "'", "\"", "+", ",", LV_SYMBOL_OK, "\n",
  RN_LAST_ROW("abc")
};
// The 大千 layout -- the one on every phone and every keyboard sold in
// Taiwan -- NOT the order the symbols are recited in. A hand that learned
// 注音 at six recites ㄅㄆㄇㄈ, but it TYPES by position, and after thirty
// years the position is the qwerty one: ㄆ under q, ㄇ under a, ㄈ under z.
// The recital grid this started as looked like the chart on a classroom wall
// and read like one -- every symbol had to be hunted for.
//
// Rows 2-4 are the phone's rows 2-4, key for key -- 30 of the 37 symbols,
// each under the finger that already knows it.
//
// Row 1 is where the compromise lives. The phone's row 1 is
// ㄅ ㄉ ˇ ˋ ㄓ ˊ ˙ ㄚ ㄞ ㄢ ㄦ: four TONE keys, dead weight here because the
// dictionary matches toneless (see zhuyin.h), and an eleventh cell for ㄦ that
// 480 px has no room for at 44 px a key. Dropping the tones frees exactly the
// three cells the controls need -- but scattered through the middle of the
// row, which is where they first went and which read as noise: ⌫ buried
// between two symbols, OK sitting against ㄚ waiting to be hit by a thumb
// aiming one key left. So row 1 packs its seven symbols left, in the phone's
// own order, and groups the controls at the right edge with ⌫ in the
// corner, where every phone keeps it and where the ABC pad's own ⌫ is. ABC
// sits between ⌫ and OK on purpose: a slip off ⌫ then costs a keypad
// switch, not a half-typed name committed to NVS.
static const char *rn_map_zy[] = {
  "ㄅ", "ㄉ", "ㄓ", "ㄚ", "ㄞ", "ㄢ", "ㄦ", LV_SYMBOL_OK, "ABC", LV_SYMBOL_BACKSPACE, "\n",
  "ㄆ", "ㄊ", "ㄍ", "ㄐ", "ㄔ", "ㄗ", "ㄧ", "ㄛ", "ㄟ", "ㄣ", "\n",
  "ㄇ", "ㄋ", "ㄎ", "ㄑ", "ㄕ", "ㄘ", "ㄨ", "ㄜ", "ㄠ", "ㄤ", "\n",
  "ㄈ", "ㄌ", "ㄏ", "ㄒ", "ㄖ", "ㄙ", "ㄩ", "ㄝ", "ㄡ", "ㄥ", ""
};
static const lv_btnmatrix_ctrl_t rn_ctrl_abc[] = {
  RNW, RNW, RNW, RNW, RNW, RNW, RNW, RNW, RNW, RNW,
  RNW, RNW, RNW, RNW, RNW, RNW, RNW, RNW, RNW, RNW,
  RNW, RNW, RNW, RNW, RNW, RNW, RNW, RNW, RNW, RNW,
#ifndef UI8_NO_CJK
  RNW2, RNW6, RNW2
#else
  RNW2, (LV_BTNMATRIX_CTRL_NO_REPEAT | LV_BTNMATRIX_CTRL_CLICK_TRIG | 8)
#endif
};
#define RNC (LV_BTNMATRIX_CTRL_NO_REPEAT | LV_BTNMATRIX_CTRL_CLICK_TRIG | \
             LV_BTNMATRIX_CTRL_CHECKED | 1)     /* a control key, tinted */
static const lv_btnmatrix_ctrl_t rn_ctrl_zy[] = {
  RNW, RNW, RNW, RNW, RNW, RNW, RNW, RNC, RNC, RNC,
  RNW, RNW, RNW, RNW, RNW, RNW, RNW, RNW, RNW, RNW,
  RNW, RNW, RNW, RNW, RNW, RNW, RNW, RNW, RNW, RNW,
  RNW, RNW, RNW, RNW, RNW, RNW, RNW, RNW, RNW, RNW
};

// A name is bounded in BYTES (UI8_NAME_MAX), not characters: six Chinese
// characters and twenty Latin ones are the same budget, and the limit has to
// be the one NVS and the chip label actually live under.
static void rn_insert(const char *txt) {
  if (!g_rnTa || !txt || !*txt) return;
  const char *cur = lv_textarea_get_text(g_rnTa);
  if (strlen(cur) + strlen(txt) > UI8_NAME_MAX) return;
  lv_textarea_add_text(g_rnTa, txt);
}
static void rn_cands_refresh(void) {
  if (!g_rnStrip) return;
  lv_obj_clean(g_rnStrip);
  g_rnCompLbl = NULL;
#ifndef UI8_NO_CJK
  s_rnNCand = 0;
  if (s_rnMode == RN_ZY && s_rnSym[0]) {
    // The syllables so far, shown even when nothing matches them: a keypad
    // that swallows taps and shows nothing looks broken. With nothing composed
    // the row carries the hint instead -- a placeholder next to the hint was
    // two different kinds of grey text in one 44 px row.
    g_rnCompLbl = label(g_rnStrip, s_rnSym, CLR_MUTED, &lv_font_cjk_16);
    // One line, however much is composing: it wrapped at 72 px and pushed the
    // candidates off their own row. Eight syllables is the parser's limit and
    // nobody types that into a four-letter name, so clip rather than scroll.
    lv_obj_set_width(g_rnCompLbl, LV_SIZE_CONTENT);
    lv_obj_set_style_max_width(g_rnCompLbl, 120, 0);
    lv_label_set_long_mode(g_rnCompLbl, LV_LABEL_LONG_CLIP);
    uint16_t syl[ZY_MAX_SYL];
    const int ns = zy_parse(s_rnSym, syl, ZY_MAX_SYL, NULL);
    s_rnNCand = zy_candidates(syl, ns, s_rnCand, ZY_MAX_CAND);
    for (int i = 0; i < s_rnNCand && i < RN_SHOWN_CAND; i++) {
      lv_obj_t *lbl = NULL;
      lv_obj_t *b = pill(g_rnStrip, s_rnCand[i].text, CLR_CARD, CLR_INK, ev_rn_cand,
                         (void *)(intptr_t)i, &lbl);
      lv_obj_set_size(b, LV_SIZE_CONTENT, TOUCH_MIN);
      lv_obj_set_style_min_width(b, TOUCH_MIN, 0);
      lv_obj_set_style_pad_hor(b, 10, 0);
      lv_obj_set_style_border_width(b, 2, 0);
      lv_obj_set_style_border_color(b, lv_color_hex(CLR_LINE), 0);
      lv_obj_set_style_text_font(lbl, &lv_font_cjk_16, 0);
    }
    // Composing with nothing to offer (a bare ㄅ is not a syllable yet) shows
    // the symbols alone. The hint below would sit beside them and read as if
    // it were about what is being typed.
    if (s_rnNCand || s_rnSym[0]) return;
  }
#endif
  // Nothing to choose from: the row carries the one thing that is not obvious
  // from looking at the sheet -- that an empty field is not an empty name.
  lv_obj_t *h = label(g_rnStrip, T(RN_HINT), CLR_MUTED, f16());
  lv_obj_set_style_text_opa(h, LV_OPA_80, 0);
}
static void rn_set_mode(int m) {
  s_rnMode = m;
  if (!g_rnKb) return;
  const char **map = m == RN_UPPER ? rn_map_uc
                   : m == RN_SYM   ? rn_map_sym
                   : m == RN_ZY    ? rn_map_zy
                                   : rn_map_lc;
  lv_btnmatrix_set_map(g_rnKb, map);
  lv_btnmatrix_set_ctrl_map(g_rnKb, m == RN_ZY ? rn_ctrl_zy : rn_ctrl_abc);
#ifndef UI8_NO_CJK
  // The CJK face in EVERY mode, not just 注音: the Latin keypad carries the
  // 注音 key, and Montserrat drew it as two tofu boxes. The face has the
  // 0x20-0x7F range built in, so the letters come from it too -- Droid Sans
  // rather than Montserrat, one sheet in the device, and the alternative is a
  // mode key nobody can read.
  lv_obj_set_style_text_font(g_rnKb, &lv_font_cjk_16, LV_PART_ITEMS);
#endif
  if (m != RN_ZY) s_rnSym[0] = '\0';
  rn_cands_refresh();
}
// A name is stored EMPTY when it is the built-in one, so that a device renamed
// under the Chinese UI does not show Chinese after switching to English. The
// comparison is against the resolved default, so re-typing "Diaper" by hand
// also leaves the item on the default rather than pinning it.
static void rn_commit(void) {
  char name[UI8_NAME_MAX + 1] = "";
  if (g_rnTa) snprintf(name, sizeof(name), "%s", lv_textarea_get_text(g_rnTa));
  const int item = s_rnItem;
  rn_close();
  if (item < 0 || item >= UI8_NTARE) return;
  if (strcmp(name, tare_name_default(item)) == 0) name[0] = '\0';
  ui8_set_tare_name(item, name);
  if (s_cb.on_tare_rename) s_cb.on_tare_rename(item, name);
}
static void rn_backspace(void) {
  if (s_rnSym[0]) {                        // unwind the composing syllable first
    size_t n = strlen(s_rnSym);
    while (n > 0 && ((unsigned char)s_rnSym[n - 1] & 0xC0) == 0x80) n--;
    if (n > 0) n--;
    s_rnSym[n] = '\0';
    rn_cands_refresh();
    return;
  }
  if (g_rnTa) lv_textarea_del_char(g_rnTa);
}
static void ev_rn_key(lv_event_t *e) {
  lv_obj_t *bm = lv_event_get_target(e);
  const char *txt = lv_btnmatrix_get_btn_text(bm, lv_btnmatrix_get_selected_btn(bm));
  if (!txt) return;
  if (strcmp(txt, LV_SYMBOL_OK) == 0)              { rn_commit(); return; }
  if (strcmp(txt, LV_SYMBOL_BACKSPACE) == 0)       { rn_backspace(); return; }
  if (strcmp(txt, LV_SYMBOL_UP) == 0)              { rn_set_mode(RN_UPPER); return; }
  if (strcmp(txt, LV_SYMBOL_DOWN) == 0)            { rn_set_mode(RN_ABC); return; }
  if (strcmp(txt, "1#") == 0)                      { rn_set_mode(RN_SYM); return; }
  if (strcmp(txt, "abc") == 0 || strcmp(txt, "ABC") == 0) { rn_set_mode(RN_ABC); return; }
#ifndef UI8_NO_CJK
  if (strcmp(txt, T(KB_ZHUYIN)) == 0)              { rn_set_mode(RN_ZY); return; }
  if (s_rnMode == RN_ZY) {                         // a 注音 symbol: compose, never type
    if (strlen(s_rnSym) + strlen(txt) < sizeof(s_rnSym)) strcat(s_rnSym, txt);
    rn_cands_refresh();
    return;
  }
#endif
  rn_insert(txt);
  if (s_rnMode == RN_UPPER) rn_set_mode(RN_ABC);   // one capital, like a phone
}
static void ev_rn_cand(lv_event_t *e) {
#ifndef UI8_NO_CJK
  const int i = (int)(intptr_t)lv_event_get_user_data(e);
  if (i < 0 || i >= s_rnNCand) return;
  rn_insert(s_rnCand[i].text);
  // Drop the syllables that word just used and keep whatever was typed past
  // them: picking 尿布 out of ㄋㄧㄠㄅㄨㄐㄧㄣ must leave ㄐㄧㄣ composing.
  uint16_t syl[ZY_MAX_SYL], off[ZY_MAX_SYL];
  const int ns = zy_parse_at(s_rnSym, syl, off, ZY_MAX_SYL, NULL);
  const int used = s_rnCand[i].nsyl;
  if (used >= ns) s_rnSym[0] = '\0';
  else            memmove(s_rnSym, s_rnSym + off[used], strlen(s_rnSym + off[used]) + 1);
  rn_cands_refresh();
#else
  (void)e;
#endif
}
static void rn_close(void) {
  if (!g_rnSheet) return;
  lv_obj_del(g_rnSheet);
  g_rnSheet = g_rnTa = g_rnStrip = g_rnKb = g_rnCompLbl = NULL;
  s_rnItem = -1; s_rnSym[0] = '\0';
  sheet_closed();
}
static void rn_open(int item) {
  if (g_rnSheet || item < 0 || item >= UI8_NTARE) return;
  s_rnItem = item;
  s_rnSym[0] = '\0';
  lv_obj_t *s = sheet_new();
  g_rnSheet = s;

  lv_obj_t *h = lv_obj_create(s); lv_obj_remove_style_all(h);
  lv_obj_set_size(h, lv_pct(100), TOUCH_MIN);
  lv_obj_clear_flag(h, LV_OBJ_FLAG_SCROLLABLE);
  g_rnTa = lv_textarea_create(h);
  lv_obj_set_size(g_rnTa, 460 - 104, TOUCH_MIN);
  lv_obj_align(g_rnTa, LV_ALIGN_LEFT_MID, 0, 0);
  lv_textarea_set_one_line(g_rnTa, true);
  lv_textarea_set_max_length(g_rnTa, UI8_NAME_MAX);   // bytes are bounded in rn_insert
  lv_textarea_set_text(g_rnTa, tare_name(item));
  lv_obj_set_style_text_font(g_rnTa, name_font(tare_name(item)), 0);
  lv_obj_set_style_border_color(g_rnTa, lv_color_hex(CLR_TEAL), LV_STATE_FOCUSED);
  lv_obj_t *x = sheet_btn(h, T(SC_CLOSE), 96, ev_rn_close, NULL);
  lv_obj_align(x, LV_ALIGN_RIGHT_MID, 0, 0);

  g_rnStrip = lv_obj_create(s); lv_obj_remove_style_all(g_rnStrip);
  lv_obj_set_size(g_rnStrip, lv_pct(100), TOUCH_MIN);
  lv_obj_set_flex_flow(g_rnStrip, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(g_rnStrip, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                        LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_column(g_rnStrip, 6, 0);
  lv_obj_set_scroll_dir(g_rnStrip, LV_DIR_HOR);
  lv_obj_clear_flag(g_rnStrip, LV_OBJ_FLAG_SCROLL_MOMENTUM | LV_OBJ_FLAG_SCROLL_ELASTIC);

  g_rnKb = lv_btnmatrix_create(s);
  lv_obj_set_width(g_rnKb, lv_pct(100));
  lv_obj_set_flex_grow(g_rnKb, 1);
  lv_obj_set_style_pad_all(g_rnKb, 2, 0);
  lv_obj_set_style_pad_gap(g_rnKb, 2, 0);
  lv_obj_set_style_border_width(g_rnKb, 0, 0);
  lv_obj_set_style_bg_opa(g_rnKb, LV_OPA_TRANSP, 0);
  lv_obj_set_style_bg_color(g_rnKb, lv_color_hex(CLR_CARD), LV_PART_ITEMS);
  lv_obj_set_style_bg_color(g_rnKb, lv_color_hex(CLR_TEAL), LV_PART_ITEMS | LV_STATE_PRESSED);
  lv_obj_set_style_text_color(g_rnKb, lv_color_hex(CLR_INK), LV_PART_ITEMS);
  lv_obj_set_style_radius(g_rnKb, 6, LV_PART_ITEMS);
  lv_obj_set_style_border_width(g_rnKb, 0, LV_PART_ITEMS);
  // Backspace, ABC and OK sit INSIDE the symbol grid, in the cells the tone
  // keys occupy on a phone. Tinting them is what stops a thumb reading row 1
  // as ten symbols and hitting OK while reaching for ㄚ.
  lv_obj_set_style_bg_color(g_rnKb, lv_color_hex(CLR_BG), LV_PART_ITEMS | LV_STATE_CHECKED);
  lv_obj_set_style_text_color(g_rnKb, lv_color_hex(CLR_TEAL_D), LV_PART_ITEMS | LV_STATE_CHECKED);
  lv_obj_add_event_cb(g_rnKb, ev_rn_key, LV_EVENT_VALUE_CHANGED, NULL);

  // Which keypad opens first follows the UI language, because that is the best
  // guess available at the fewest taps: a Chinese UI is a household that will
  // type Chinese names, and one tap puts the other keypad up either way.
  rn_set_mode(zh() ? RN_ZY : RN_ABC);
}
static void ev_rn_open(lv_event_t *e) {
  rn_open((int)(intptr_t)lv_event_get_user_data(e));
}
void ui8_rename_open(int item, const char *compose) {
  rn_open(item);
  if (!g_rnSheet || !compose || !*compose) return;
#ifndef UI8_NO_CJK
  rn_set_mode(RN_ZY);
  snprintf(s_rnSym, sizeof(s_rnSym), "%s", compose);
  rn_cands_refresh();
#endif
}

static bool sheet_up(void) {
  return g_scanSheet || g_wfSheet || g_kbSheet || g_mqSheet || g_bbSheet || g_rcSheet ||
         g_rnSheet;
}
// Called by every sheet's close path. If one sheet handed straight over to
// another -- picking a network opens the keyboard -- sheet_up() is true again
// and these go back to sleep without having painted anything.
static void sheet_closed(void) {
  if (sheet_up()) return;
  ui8_set_weight_g(s_lastG);
  ui8_set_record_g(s_lastRecG);
  ui8_set_stable(s_lastStable);
}

// ---------- setters ----------
void ui8_set_weight_g(int grams) {           // live reading, net of tare
  s_lastG = grams;
  if (sheet_up()) return;                    // invisible; sheet_closed() repaints
  char b[24]; fmt_weight(grams, b, sizeof(b));
  if (g_weight)    lv_label_set_text(g_weight, b);
  if (g_topWeight) lv_label_set_text(g_topWeight, b);
  // Pad load alone decides READY vs BLOCKED. WAIT and UNDO are app-driven and
  // must not be stamped on by a weight update arriving mid-settle.
  if (s_tareSt == UI8_TARE_ST_READY || s_tareSt == UI8_TARE_ST_BLOCKED)
    ui8_tare_state(grams > TARE_BLOCK_G ? UI8_TARE_ST_BLOCKED : UI8_TARE_ST_READY, 0);
}
// The settled estimate — the exact number Record would save. grams < 0 means
// there is no estimate yet (empty pad, or not enough samples).
void ui8_set_record_g(int grams) {
  s_lastRecG = grams;
  if (sheet_up()) return;                    // invisible; sheet_closed() repaints
  if (!g_recWeight) return;
  if (grams < 0) { lv_label_set_text(g_recWeight, "-- g"); return; }
  char b[24]; fmt_weight(grams, b, sizeof(b));
  lv_label_set_text(g_recWeight, b);
}
void ui8_set_status(const char *txt) { if (g_status) lv_label_set_text(g_status, txt); }
// Caption over the big number: what it is, and whether to trust it yet.
void ui8_set_stable(bool stable) {
  s_lastStable = stable;
  if (sheet_up()) return;                    // invisible; sheet_closed() repaints
  if (!g_stable) return;
  char b[40];
  snprintf(b, sizeof(b), "%s %s", stable ? LV_SYMBOL_OK : LV_SYMBOL_MINUS,
           ui8_tr(UI8_S_LBL_TORECORD));
  lv_label_set_text(g_stable, b);
  lv_obj_set_style_text_color(g_stable, lv_color_hex(stable ? CLR_OK : CLR_MUTED), 0);
  if (g_recWeight) lv_obj_set_style_text_color(g_recWeight, lv_color_hex(stable ? CLR_INK : CLR_MUTED), 0);
}
void ui8_set_icon(int idx, bool on) {
  lv_obj_t *ic = idx == 0 ? g_icScale : idx == 1 ? g_icWifi : idx == 2 ? g_icBle : g_icPhone;
  if (ic) lv_obj_set_style_text_color(ic, lv_color_hex(on ? ICON_ON : ICON_OFF), 0);
}
void ui8_chart_push_g(int grams, uint32_t now_ms) {
  const bool moved = live_push(grams, now_ms);
  // Only repaint when the chart IS the live window. Under any other range the
  // chart holds the growth record and a live sample would walk across it; the
  // buckets above keep the sample either way, so switching back to Live still
  // shows the whole day. A repaint rather than an append because a sample can
  // raise the bucket it lands in, not just add one on the end.
  if (moved && s_grRange == UI8_GR_LIVE) growth_render();
}
void ui8_growth_range(int range) {
  if (range < 0 || range >= UI8_NGROWTH) return;
  s_grRange = range;
  growth_render();
}
int ui8_growth_get_range(void) { return s_grRange; }
void ui8_wlog_clear(void) { s_nrec = 0; wlog_render(); }   // the growth record is a separate store
void ui8_set_today(const char *day) { snprintf(s_today, sizeof(s_today), "%s", day ? day : ""); wlog_render(); }
void ui8_wlog_add(int grams, const char *day, const char *tm) {
  if (s_nrec < WLOG_MAX) s_nrec++;
  for (int i = s_nrec - 1; i > 0; i--) s_rec[i] = s_rec[i - 1];   // shift down; oldest falls off
  s_rec[0].grams = grams;
  snprintf(s_rec[0].day, sizeof(s_rec[0].day), "%s", day ? day : "");
  snprintf(s_rec[0].tm,  sizeof(s_rec[0].tm),  "%s", tm  ? tm  : "");
  wlog_render();
  if (g_weightsTab) lv_obj_scroll_to_y(g_weightsTab, 0, LV_ANIM_OFF);  // keep the newest in view
}

// The growth record. Adding a weigh-in no longer repaints the chart on its
// own: the chart reads this store, and the app writes the day's value here
// after it has decided what the day's value IS, which is a separate step
// from logging the weigh-in. done() is that step's end.
void ui8_hist_clear(void) { s_nhist = 0; }
void ui8_hist_add(long day, int grams) {
  dayhist_put(s_hist, &s_nhist, HIST_MAX, day, grams);
}
void ui8_hist_done(void) { growth_render(); }
void ui8_set_units(int units) {
  s_units = units;
  ui8_set_weight_g(s_lastG);
  wlog_render();                                 // reformat the recorded-weight list in the new unit
  growth_render();                               // ...and the weights in the Growth caption
  if (g_unitSeg) {                              // highlight the active segment
    uint32_t n = lv_obj_get_child_cnt(g_unitSeg);
    for (uint32_t i = 0; i < n; i++) {
      lv_obj_t *b = lv_obj_get_child(g_unitSeg, i);
      bool sel = (int)i == units;
      lv_obj_set_style_bg_color(b, lv_color_hex(sel ? CLR_TEAL : CLR_CARD), 0);
      lv_obj_set_style_text_color(lv_obj_get_child(b, 0), lv_color_hex(sel ? 0xFFFFFF : CLR_TEAL_D), 0);
    }
  }
}
int ui8_units(void) { return s_units; }
void ui8_wfw_state(int step, int grams) {
  if (!g_wfwBtnLbl) return;
  s_wfwStep = (step == UI8_WFW_STARTED) ? UI8_WFW_STARTED : UI8_WFW_IDLE;
  const bool running = step == UI8_WFW_STARTED;
  if (g_wfwCancel) {
    if (running) lv_obj_clear_flag(g_wfwCancel, LV_OBJ_FLAG_HIDDEN);
    else         lv_obj_add_flag(g_wfwCancel, LV_OBJ_FLAG_HIDDEN);
  }
  // Both layouts place Cancel INSIDE the amber button's footprint, so nothing
  // else on the row has to move when a feed starts.
  if (g_wfwBtn) lv_obj_set_width(g_wfwBtn, running ? s_wfwWRun : s_wfwW);
  char b[40];
  if (running) {
    lv_label_set_text(g_wfwBtnLbl, T(BTN_END_FEED));
    char w[24]; fmt_weight(grams, w, sizeof(w));
    snprintf(b, sizeof(b), T(ST_WFW_START), w); lv_label_set_text(g_wfwInfo, b);
  } else if (step == UI8_WFW_DONE) {
    lv_label_set_text(g_wfwBtnLbl, T(BTN_WFW));
    char tmp[32]; snprintf(tmp, sizeof(tmp), T(ST_INTAKE), grams);
    snprintf(b, sizeof(b), "%s" LV_SYMBOL_OK, tmp); lv_label_set_text(g_wfwInfo, b);
  } else {
    lv_label_set_text(g_wfwBtnLbl, T(BTN_WFW));
    lv_label_set_text(g_wfwInfo, "");
  }
  // The intake line TAKES the status line's row rather than adding one. Both are
  // a single line of secondary text and the tab has no spare row for a second —
  // the two numbers and three finger-sized button rows use all 242 px.
  const bool wfwTxt = lv_label_get_text(g_wfwInfo)[0] != 0;
  if (wfwTxt) { lv_obj_clear_flag(g_wfwInfo, LV_OBJ_FLAG_HIDDEN);
                if (g_status) lv_obj_add_flag(g_status, LV_OBJ_FLAG_HIDDEN); }
  else        { lv_obj_add_flag(g_wfwInfo, LV_OBJ_FLAG_HIDDEN);
                if (g_status) lv_obj_clear_flag(g_status, LV_OBJ_FLAG_HIDDEN); }
}
static void toast_hide(lv_timer_t *t) { if (g_toast) lv_obj_add_flag(g_toast, LV_OBJ_FLAG_HIDDEN); lv_timer_del(t); g_toastTimer = NULL; }
void ui8_toast(const char *msg) {
  if (!g_toast) return;
  lv_label_set_text(g_toast, msg);
  lv_obj_clear_flag(g_toast, LV_OBJ_FLAG_HIDDEN);
  lv_obj_align(g_toast, LV_ALIGN_BOTTOM_MID, 0, -52);
  if (g_toastTimer) lv_timer_del(g_toastTimer);
  g_toastTimer = lv_timer_create(toast_hide, 2500, NULL);
}
void ui8_set_battery(int pct) {
  if (!g_battery) return;
  char b[24];
  if (pct < 0) snprintf(b, sizeof(b), "%s: --", T(M_BATTERY));
  else         snprintf(b, sizeof(b), "%s: %d%%", T(M_BATTERY), pct);
  lv_label_set_text(g_battery, b);
}
void ui8_set_devinfo(const char *model, const char *fw) {
  if (!g_devinfo) return;
  char b[64]; snprintf(b, sizeof(b), "%s: %s   fw %s", T(M_DEVICE), model && *model ? model : "Grow", fw && *fw ? fw : "--");
  lv_label_set_text(g_devinfo, b);
}
void ui8_set_conn(const char *txt) { if (g_conn) lv_label_set_text(g_conn, txt); }
void ui8_set_brightness(int pct) {
  if (pct < 10) pct = 10; if (pct > 100) pct = 100;
  if (g_bright) lv_slider_set_value(g_bright, pct, LV_ANIM_OFF);
  if (g_brightVal) { char b[8]; snprintf(b, sizeof(b), "%d%%", pct); lv_label_set_text(g_brightVal, b); }
}
void ui8_set_idle(int min) {
  if (min < 1) min = 1; if (min > 31) min = 31;
  if (g_idle) lv_slider_set_value(g_idle, min, LV_ANIM_OFF);
  if (g_idleVal) { char b[12]; fmt_idle(min, b, sizeof(b)); lv_label_set_text(g_idleVal, b); }
}
void ui8_set_counts(int feeds, int diapers, int sleeps) {
  char b[8];
  if (g_cFeed)   { snprintf(b, sizeof(b), "%d", feeds);   lv_label_set_text(g_cFeed, b); }
  if (g_cDiaper) { snprintf(b, sizeof(b), "%d", diapers); lv_label_set_text(g_cDiaper, b); }
  if (g_cSleep)  { snprintf(b, sizeof(b), "%d", sleeps);  lv_label_set_text(g_cSleep, b); }
}
void ui8_set_last(const char *txt)  { if (g_last)  lv_label_set_text(g_last, txt); }
void ui8_set_timer(const char *txt) {
  if (!g_timer) return;
  lv_label_set_text(g_timer, txt ? txt : "");
  if (txt && *txt) lv_obj_clear_flag(g_timer, LV_OBJ_FLAG_HIDDEN);
  else             lv_obj_add_flag(g_timer, LV_OBJ_FLAG_HIDDEN);
}
void ui8_set_clock(const char *hhmm) {
  if (!hhmm) return;
  snprintf(s_clock, sizeof(s_clock), "%s", hhmm);
  if (g_clock) lv_label_set_text(g_clock, s_clock);
}

void ui8_set_layout_sel(int layout) {
  if (!g_layoutSeg) return;
  for (int i = 0; i < UI8_NLAYOUT; i++) {
    lv_obj_t *b = lv_obj_get_child(g_layoutSeg, i);
    if (!b) continue;
    bool on = (i == layout);
    lv_obj_set_style_bg_color(b, lv_color_hex(on ? CLR_TEAL : CLR_CARD), 0);
    lv_obj_set_style_text_color(lv_obj_get_child(b, 0), lv_color_hex(on ? 0xFFFFFF : CLR_TEAL_D), 0);
  }
}

// For the simulator's scrolled golden: the More tab itself no longer scrolls,
// its two pages do, so there is nothing a test can reach from the outside.
void ui8_more_scroll(int y) {
  lv_obj_t *p = g_morePg[s_morePage];
  if (p) lv_obj_scroll_to_y(p, y, LV_ANIM_OFF);
}
void ui8_more_page(int page) {
  if (page < 0 || page > 1) return;
  s_morePage = page;
  for (int i = 0; i < 2; i++) {
    if (g_morePg[i]) {
      if (i == page) lv_obj_clear_flag(g_morePg[i], LV_OBJ_FLAG_HIDDEN);
      else           lv_obj_add_flag(g_morePg[i], LV_OBJ_FLAG_HIDDEN);
    }
    if (!g_moreSeg) continue;
    lv_obj_t *b = lv_obj_get_child(g_moreSeg, i);
    if (!b) continue;
    const bool on = (i == page);
    lv_obj_set_style_bg_color(b, lv_color_hex(on ? CLR_TEAL : CLR_CARD), 0);
    lv_obj_set_style_text_color(lv_obj_get_child(b, 0),
                                lv_color_hex(on ? 0xFFFFFF : CLR_TEAL_D), 0);
  }
}

void ui8_set_lang_sel(int lang) {
  if (!g_langSeg) return;
  for (int i = 0; i < UI8_NLANG; i++) {
    lv_obj_t *b = lv_obj_get_child(g_langSeg, i);
    if (!b) continue;
    bool on = (i == lang);
    lv_obj_set_style_bg_color(b, lv_color_hex(on ? CLR_TEAL : CLR_CARD), 0);
    lv_obj_set_style_text_color(lv_obj_get_child(b, 0), lv_color_hex(on ? 0xFFFFFF : CLR_TEAL_D), 0);
  }
}

// Tear the screen down and build it again in the current language. Every string
// is baked in at build time and LVGL cannot restyle a whole font tree in place,
// so a rebuild is the honest way to switch. Must NOT be called from inside an
// LVGL event callback — it would delete the object handling the event; app8
// defers it to the main loop.
void ui8_rebuild(void) {
  ui8_cbs_t cbs = s_cb;                 // s_cb is overwritten by ui8_build
  // A pending hide-timer would outlive the toast it belongs to and hide the
  // freshly built one instead.
  if (g_toastTimer) { lv_timer_del(g_toastTimer); g_toastTimer = NULL; }
  lv_obj_clean(lv_scr_act());
  // The toast lives on the TOP layer, which lv_obj_clean(lv_scr_act()) does not
  // reach — without this every rebuild strands another hidden label up there.
  lv_obj_clean(lv_layer_top());
  // ...and so does the boot splash. Nothing rebuilds while it is up today, but
  // the clean above would free it and leave g_splash dangling for
  // ui8_splash_hide() to delete a second time. One line now beats a
  // use-after-free the first time boot order changes.
  g_splash = g_splashArc = g_splashRipple[0] = g_splashRipple[1] = NULL;
  // Same for the scale picker, for the same reason: a language switch while it
  // is open is the obvious way to reach this.
  g_scanSheet = g_scanList = g_scanStatus = g_scanCur = NULL;
  g_wfSheet = g_wfList = g_wfStatus = g_wfCur = NULL;
  g_kbSheet = g_kbTa = NULL;
  g_mqSheet = g_mqStatus = g_mqVal[0] = g_mqVal[1] = g_mqVal[2] = NULL;
  g_bbSheet = g_bbWeightVal = g_bbRoll[0] = g_bbRoll[1] = g_bbRoll[2] = NULL;
  widgets_forget();                     // every pointer above is now dangling
  ui8_build(&cbs);
  wlog_render();                        // the model survived; repaint it
  // The topbar label is new and blank; the clock only ticks every 10 s, so
  // without this a language switch leaves an empty top bar for up to 10 s.
  if (g_clock && s_clock[0]) lv_label_set_text(g_clock, s_clock);
}

lv_obj_t *ui8_tabview(void) { return g_tabview; }
// Takes a UI8_TAB_* id and maps it through to the current tabview index, which
// moves as tabs are hidden. A hidden tab is a no-op rather than a wrong jump.
void ui8_show_tab(unsigned tab) {
  if (!g_tabview || tab >= UI8_NTAB || s_tabIdx[tab] < 0) return;
  lv_tabview_set_act(g_tabview, (uint32_t)s_tabIdx[tab], LV_ANIM_OFF);
}
