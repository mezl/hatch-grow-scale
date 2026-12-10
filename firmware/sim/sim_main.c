// Headless LVGL 8 renderer for the Hatch Grow UI. Builds the real ui8.c screen,
// seeds it with representative state, renders each tab to an in-memory RGB
// framebuffer (no display/X needed), and writes one PPM per tab. render.sh then
// converts the PPMs to PNG. Usage: ui_sim <outdir>
#include "lvgl.h"
#include "ui8.h"
#include "ui8_i18n.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../src/daykey.h"     // a date -> the day number the growth record keeps

// Seed one recorded weigh-in into BOTH stores, the way app8.cpp does.
// The Growth tab reads a store of its own -- one weight a day, 400 days --
// because the 40-row weigh-in log cannot reach back twenty weeks; the log is
// still what the Weights tab shows. Every day seeded here holds a single row,
// so that row IS the day's median and the two go in together.
static void seed_day(int grams, const char *key, const char *tm,
                     int y, int m, int d) {
  ui8_wlog_add(grams, key, tm);
  ui8_hist_add(daykey_civil_day(y, m, d), grams);
}

#define W 480
#define H 320
static uint8_t fb[W * H * 3];   // RGB888 output framebuffer

// LVGL flush -> unpack RGB565 (LV_COLOR_DEPTH 16, no swap) into the framebuffer
static unsigned long g_flushPx = 0;   // UI8_PERF: how much actually got redrawn
static void flush_cb(lv_disp_drv_t *d, const lv_area_t *a, lv_color_t *px) {
  g_flushPx += (unsigned long)(a->x2 - a->x1 + 1) * (unsigned long)(a->y2 - a->y1 + 1);
  for (int y = a->y1; y <= a->y2; y++) {
    for (int x = a->x1; x <= a->x2; x++) {
      uint16_t v = (px++)->full;
      uint8_t r = (v >> 11) & 0x1F, g = (v >> 5) & 0x3F, b = v & 0x1F;
      int i = (y * W + x) * 3;
      fb[i]     = (uint8_t)((r * 255) / 31);
      fb[i + 1] = (uint8_t)((g * 255) / 63);
      fb[i + 2] = (uint8_t)((b * 255) / 31);
    }
  }
  lv_disp_flush_ready(d);
}
static void dummy_read(lv_indev_drv_t *d, lv_indev_data_t *data) { (void)d; data->state = LV_INDEV_STATE_REL; }
static void noop(void) {}

static void pump(int ms) {           // advance the sim clock and let LVGL redraw
  for (int t = 0; t < ms; t += 15) { lv_tick_inc(15); lv_timer_handler(); }
}
static void save_ppm(const char *path) {
  FILE *f = fopen(path, "wb");
  if (!f) { perror(path); return; }
  fprintf(f, "P6\n%d %d\n255\n", W, H);
  fwrite(fb, 1, sizeof(fb), f);
  fclose(f);
  printf("wrote %s\n", path);
}

// Everything the app pushes into the UI after a build. Factored out so the
// UI8_REBUILD check can push the IDENTICAL state a second time: a rebuild
// followed by the same pushes must produce the same pixels. That is what
// catches a widget the rebuild forgot to recreate, anything stranded on the
// top layer, and a setter that no longer reaches its label.
// The APPEND-ONLY models (Growth chart, weigh-in log) are deliberately not
// here — they are pushed once, in main.
static void seed_live(void) {
  // Seed representative live state: scale+wifi+ble up, phone not connected, ~3.3 kg baby.
  ui8_set_icon(0, true); ui8_set_icon(1, true); ui8_set_icon(2, true); ui8_set_icon(3, false);
  // UI8_UNITS=3 (lb+oz) is the WIDEST the two numbers ever get -- "7 lb 3.2 oz"
  // against "3272 g" -- so the Scale tab's fit has to be checked in it, not just
  // in grams.
  { const char *u = getenv("UI8_UNITS"); ui8_set_units(u ? atoi(u) : UI8_G); }
  // Two numbers: the live reading wanders, the settled estimate does not, so
  // seed them a few grams apart — the whole point of the pair is that they differ.
  ui8_set_weight_g(3268);
  ui8_set_record_g(3272);
  ui8_set_status("averaging 14s  -  3272 +/- 4 g  (wriggling)");
  ui8_set_stable(true);
  // UI8_NOWFW=1 drops the intake line, so the ordinary state — status line
  // visible, no feed in progress — can be checked for fit too.
  if (!getenv("UI8_NOWFW")) ui8_wfw_state(UI8_WFW_DONE, 62);
  ui8_set_brightness(10);    // min: verify the knob isn't clipped at the far left
  ui8_set_idle(31);          // max: "Never" — verify the knob clears the text at the far right
  ui8_set_battery(87);
  ui8_set_devinfo("Grow", "2.1.9");
  // The paired scale's address, shown on More. Seeded so the golden covers the
  // real thing rather than an empty label -- it is also the longest string that
  // row ever has to hold next to a 150 px button.
  ui8_set_scale_mac("c7:84:05:9c:5d:98");
  // The other three setup rows on More, seeded the way app8.cpp seeds them from
  // g_cfg at boot. Without these the row values render as "not set" and the
  // golden never sees the widths they really have to hold.
  ui8_set_wifi_ssid("Mezlab-2.4G");
  ui8_set_mqtt("192.168.14.6", 1883, "hatch", "hunter2hunter2");
  ui8_set_baby(3400, 2026, 3, 11);
  { // built the way app8.cpp builds it, so UI8_LANG=zh shows the REAL line.
    // In English this is byte-identical to the literal it replaced.
    char c[112]; snprintf(c, sizeof(c), ui8_tr(UI8_S_CN_FMT), ui8_tr(UI8_S_CN_CONNECTED),
                          ui8_tr(UI8_S_CN_ONLINE), ui8_tr(UI8_S_CN_NONE));
    ui8_set_conn(c); }
  ui8_set_counts(6, 4, 3);
  { // "<event> <detail>", the shape logEvent() produces -- and the WIDEST one,
    // a weigh-feed-weigh entry, which is the only detail carrying a number.
    char l[64]; char d[32];
    snprintf(d, sizeof(d), ui8_tr(UI8_S_EV_WFW), 112);
    snprintf(l, sizeof(l), "%s %s", ui8_tr(UI8_S_EV_FEED), d);
    ui8_set_last(l); }
  { char b[40]; snprintf(b, sizeof(b), ui8_tr(UI8_S_ST_SLEEPING), 0UL, 42UL); ui8_set_timer(b); }
  // Tare tab: one measured item in use, one measured but off, one never weighed.
  ui8_set_tare_item(UI8_TARE_DIAPER,   42,  true);
  ui8_set_tare_item(UI8_TARE_CLOTHES, 118,  true);
  ui8_set_tare_item(UI8_TARE_SWADDLE,  -1, false);
  ui8_set_tare_item(UI8_TARE_GLOVES,    8,  true);
  ui8_set_tare_total(168);
  ui8_set_tare_live(3389);

  // UI8_WFW=1 previews the Scale tab mid-feed, so the Cancel button that only
  // exists while a feed is running can actually be looked at. Off by default so
  // the golden snapshots keep rendering the idle state.
  if (getenv("UI8_WFW")) ui8_wfw_state(UI8_WFW_STARTED, 3268);
  // UI8_TARE=<state>[:pct] exercises the Tare control: 0 ready / 1 settling /
  // 2 blocked / 3 undo. Set AFTER the weight seed, which drives ready/blocked.
  { const char *ts = getenv("UI8_TARE");
    if (ts) { const char *c = strchr(ts, ':');
               ui8_tare_state(atoi(ts), c ? atoi(c + 1) : 0); } }
  ui8_set_clock("2:32 PM");
  // UI8_TOAST=1 raises the confirmation toast, using a REAL translated, formatted
  // string rather than a literal, so the golden tracks the string table. The
  // toast is the only widget that carries translated text from a hardcoded font
  // slot, and it shipped as a bar of tofu boxes because nothing rendered it.
  { const char *tz = getenv("UI8_TOAST");
    if (tz && tz[0] == '2') {       // the longest string the toast ever carries
      char t[96]; snprintf(t, sizeof(t), ui8_tr(UI8_S_ST_NOT_ITEM), 3268, ui8_tr(UI8_S_ITEM_SWADDLE));
      ui8_toast(t);
    } else if (tz) {
      char t[72]; snprintf(t, sizeof(t), ui8_tr(UI8_S_ST_TARE_BUSY), 3268);
      ui8_toast(t);
    } }
}

// A divider must not run through a control. The golden test cannot catch that:
// it pins whatever was rendered, and Rail's Tare button sat across its card's
// rule for months, pinned. Rule = a visible, childless object 1 px thick; it is
// checked against its tappable siblings (overlays such as sheets are not siblings
// of a tab's rules, so they never trip it). Returns the number of crossings.
static int rules_cross_controls(lv_obj_t *parent) {
  int bad = 0;
  const uint32_t n = lv_obj_get_child_cnt(parent);
  for (uint32_t i = 0; i < n; i++) {
    lv_obj_t *r = lv_obj_get_child(parent, i);
    bad += rules_cross_controls(r);
    if (lv_obj_has_flag(r, LV_OBJ_FLAG_HIDDEN) || lv_obj_get_child_cnt(r)) continue;
    lv_area_t ra; lv_obj_get_coords(r, &ra);
    if (lv_area_get_height(&ra) != 1 && lv_area_get_width(&ra) != 1) continue;
    for (uint32_t j = 0; j < n; j++) {
      lv_obj_t *c = lv_obj_get_child(parent, j);
      if (c == r || lv_obj_has_flag(c, LV_OBJ_FLAG_HIDDEN)
          || !lv_obj_has_flag(c, LV_OBJ_FLAG_CLICKABLE)) continue;
      lv_area_t ca; lv_obj_get_coords(c, &ca);
      if (ra.x1 <= ca.x2 && ca.x1 <= ra.x2 && ra.y1 <= ca.y2 && ca.y1 <= ra.y2) {
        fprintf(stderr, "FAIL: a divider at (%d,%d)-(%d,%d) runs through a control at "
                "(%d,%d)-(%d,%d)\n", ra.x1, ra.y1, ra.x2, ra.y2, ca.x1, ca.y1, ca.x2, ca.y2);
        bad++;
      }
    }
  }
  return bad;
}

int main(int argc, char **argv) {
  const char *dir = argc > 1 ? argv[1] : ".";
  // UI8_TABS=<mask> renders with only those tabs built, so the hidden-tab
  // layout (and the wider buttons it is for) can be checked. Decimal bitmask of
  // UI8_TAB_BIT(); e.g. 105 = Scale|Weights|Tare|More.
  { const char *tb = getenv("UI8_TABS");
    if (tb) ui8_set_tabs((unsigned)strtoul(tb, NULL, 0)); }
  // UI8_LAYOUT=checklist renders the Scale tab's other arrangement (Rail is the
  // default, as on the device). Set before ui8_build: laid out once, at build time.
  { const char *ly = getenv("UI8_LAYOUT");
    if (ly) ui8_set_layout((ly[0] == 'c' || ly[0] == '0') ? UI8_LAYOUT_CHECKLIST : UI8_LAYOUT_RAIL); }
  // UI8_LANG=zh renders the Traditional Chinese UI (font coverage check).
  { const char *l = getenv("UI8_LANG");
    if (l && l[0] == 'z') ui8_set_lang(UI8_LANG_ZH_TW); }
  char path[512];

  lv_init();
  static lv_disp_draw_buf_t db;
  static lv_color_t buf[W * 40];
  lv_disp_draw_buf_init(&db, buf, NULL, W * 40);
  static lv_disp_drv_t dd; lv_disp_drv_init(&dd);
  dd.hor_res = W; dd.ver_res = H; dd.flush_cb = flush_cb; dd.draw_buf = &db;
  lv_disp_drv_register(&dd);
  static lv_indev_drv_t id; lv_indev_drv_init(&id);
  id.type = LV_INDEV_TYPE_POINTER; id.read_cb = dummy_read; lv_indev_drv_register(&id);

  static ui8_cbs_t cbs = {0};
  cbs.on_tare = noop; cbs.on_record = noop;
  cbs.on_tare_item = NULL; cbs.on_tare_use = NULL; cbs.on_tare_clear = NULL;
  // UI8_GROWTH=restore reproduces app8.cpp's boot order: the range stored in
  // NVS is applied BEFORE the UI exists, so build_growth()'s own first render
  // already shows it and the tab never flashes Live on a power-up. Compared
  // against growth_months, which reaches the same screen by tapping.
  { const char *g0 = getenv("UI8_GROWTH");
    if (g0 && strcmp(g0, "restore") == 0) ui8_growth_range(UI8_GR_MONTHS); }
  ui8_build(&cbs);

  // Twenty hours on the pad, which is what Live now shows: 40 half-hour
  // buckets, three samples each, and the baby was actually on it in five of
  // them. The other 35 buckets are an empty pad -- the chart leaves those as
  // gaps, not as zeroes, which is the whole reason the seeding cannot just be
  // a smooth curve.
  //
  // The clock here is this loop's own, not lv_tick: the sample time is an
  // argument precisely so that seeding twenty hours does not also age every
  // LVGL animation by twenty hours. It did, the first time -- the splash
  // ripple came out a phase further along and the toast had dismissed itself.
  //
  // UI8_GROWTH=live_fresh is the other end of it: one sample, empty pad, which
  // is a panel that booted a minute ago and is what this tab shows most of the
  // time. The window still has to read -20h..0h rather than a lone "0h" under
  // a caption promising twenty hours.
  { const char *gf = getenv("UI8_GROWTH");
    const int fresh = gf && strcmp(gf, "live_fresh") == 0;
    const int when[] = {4, 11, 19, 28, 37};               // buckets with a weigh-in
    const int what[] = {4902, 4951, 4930, 4988, 5012};    // ...and what it read
    uint32_t t = 0;
    int k = 0;
    if (fresh) ui8_chart_push_g(0, 0);
    for (int b = 0; !fresh && b < 40; b++) {
      const int on = (k < 5 && when[k] == b);
      for (int smp = 0; smp < 3; smp++) {
        // Lifted on, settled, lifted off: the middle sample is the heaviest,
        // so the bucket keeping the maximum is doing something visible.
        ui8_chart_push_g(on ? what[k] - 7 * (smp == 1 ? 0 : smp + 1) : 0, t);
        t += 10u * 60u * 1000u;                           // 3 x 10 min = one bucket
      }
      if (on) k++;
    }
  }

  seed_live();

  // Recorded-weight history (oldest first; each add prepends -> newest on top),
  // date-grouped like the Hatch app's Weight screen.
  ui8_wlog_add(400,  "Wed, Jul 08 26", "5:23 PM");
  ui8_wlog_add(0,    "Fri, Jul 10 26", "3:53 AM");
  ui8_wlog_add(6210, "Fri, Jul 10 26", "3:53 AM");
  ui8_wlog_add(220,  "Today", "3:18 AM");
  ui8_wlog_add(40,   "Today", "3:24 AM");
  ui8_wlog_add(1150, "Today", "7:09 AM");
  // app8.cpp pushes this from its NTP/rollover check, which is what resolves
  // today's rows to a translated "Today" header instead of their raw date key.
  // Without it the zh golden shows an English header the device never shows.
  ui8_set_today("Today");

  // UI8_GROWTH=days|weeks|months renders the Growth tab with that range
  // selected (live is the default and needs no flag). The six-row demo log
  // above spans two days, which says nothing about bucketing, so these three
  // replace it with 40 consecutive daily weigh-ins -- the most the device can
  // hold -- written through the SAME strftime format app8.cpp uses, so the
  // golden exercises the real date parse and not a convenient fiction.
  { const char *gr = getenv("UI8_GROWTH");
    if (gr) {
      // "restore" wants the months log without a second selection: the range
      // was already set above, before the UI was built.
      const int restore = strcmp(gr, "restore") == 0;
      const int r = strcmp(gr, "days")  == 0 ? UI8_GR_DAYS
                  : strcmp(gr, "weeks") == 0 ? UI8_GR_WEEKS
                  : (strcmp(gr, "months") == 0 || restore) ? UI8_GR_MONTHS
                  : UI8_GR_LIVE;
      // UI8_GROWTH=roundtrip leaves Live and comes straight back. The chart's
      // own points are overwritten by whichever range is selected, so the only
      // copy of the live trace is the ring buffer in ui8.c -- and if that ever
      // stops being restored, the Growth tab is simply empty for a minute and
      // a half after you glance at Days. Compared against the plain growth
      // render, so that is a pixel diff instead of a thing nobody reports.
      if (strcmp(gr, "roundtrip") == 0) {
        ui8_growth_range(UI8_GR_DAYS);
        ui8_growth_range(UI8_GR_LIVE);
      // UI8_GROWTH=onebucket is where this device starts: a log that does not
      // yet span two of whatever is being bucketed. One point used to draw an
      // EMPTY chart with a caption underneath confidently reporting the value
      // it had not drawn -- LVGL spaces a line series by dividing by
      // (point_cnt - 1). Pinned so it cannot come back.
      } else if (strcmp(gr, "onebucket") == 0) {
        ui8_wlog_clear(); ui8_hist_clear();
        seed_day(4791, "Wed, Apr 22 26", "7:35 PM", 2026, 4, 22);
        seed_day(4844, "Thu, Apr 23 26", "8:02 PM", 2026, 4, 23);
        seed_day(4862, "Fri, Apr 24 26", "1:51 PM", 2026, 4, 24);
        ui8_set_today("Fri, Apr 24 26");
        ui8_hist_done();
        ui8_growth_range(UI8_GR_MONTHS);
      // UI8_GROWTH=win_weeks / win_months exercise the WINDOWS. The 40-day log
      // the other cases use spans six weeks and two months, so neither cap
      // binds and the windowing code is never reached. These seed the same 40
      // rows spread further apart: a WEEK apart for Weeks, which is 40 weeks,
      // so it must stop at 20 buckets; TEN DAYS apart for Months, which is
      // thirteen calendar months, so that one must stop at 12. The caption
      // counts the buckets out loud ("20 weeks ..."), which is what makes this
      // pinnable as a picture at all. "Today" is the newest row either way.
      } else if (strcmp(gr, "win_weeks") == 0 || strcmp(gr, "win_months") == 0) {
        const int mon  = strcmp(gr, "win_months") == 0;
        const int step = mon ? 10 : 7;
        char last[24] = "";
        ui8_wlog_clear(); ui8_hist_clear();
        for (int i = 0; i < 40; i++) {
          struct tm d; memset(&d, 0, sizeof(d));
          d.tm_year = 126; d.tm_mon = 0; d.tm_mday = 5 + i * step;   // 2026-01-05 onward
          d.tm_hour = 9; d.tm_isdst = -1;
          time_t tt = mktime(&d);
          const struct tm lt = *localtime(&tt);
          char key[24]; strftime(key, sizeof(key), "%a, %b %d %y", &lt);
          seed_day(3400 + i * 170 + (i % 5) * 13, key, "9:12 AM",
                   lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday);
          snprintf(last, sizeof(last), "%s", key);
        }
        ui8_set_today(last);
        ui8_hist_done();
        ui8_growth_range(mon ? UI8_GR_MONTHS : UI8_GR_WEEKS);
      } else if (r != UI8_GR_LIVE) {
        ui8_wlog_clear(); ui8_hist_clear();
        for (int i = 0; i < 40; i++) {
          struct tm d; memset(&d, 0, sizeof(d));
          d.tm_year = 126; d.tm_mon = 2; d.tm_mday = 16 + i;   // 2026-03-16 onward
          d.tm_hour = 9; d.tm_isdst = -1;
          time_t tt = mktime(&d);
          const struct tm lt = *localtime(&tt);
          char key[24]; strftime(key, sizeof(key), "%a, %b %d %y", &lt);
          // ~42 g/day, the real rate for a newborn, with a few grams of wobble
          // so the median in each bucket has something to choose between.
          seed_day(3400 + i * 42 + (i % 5) * 11, key, "9:12 AM",
                   lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday);
        }
        ui8_set_today("Fri, Apr 24 26");
        ui8_hist_done();
        if (!restore) ui8_growth_range(r);
      }
    } }

  // UI8_SPLASH=<n> raises the boot splash over whatever tab is captured and
  // walks it through the first n-1 boot milestones the way setup() does, with
  // the same short pump after each so the ring ease has somewhere to land:
  //   1 = just raised, "Display" in progress: the frame the backlight comes
  //       up on, and the only screen drawn before any state exists;
  //   4 = the WiFi milestone;
  //   6 = READY with everything ticked -- the rare boot where the join landed
  //       in time. Ring closed, ripple running; the ripple's phase is fixed by
  //       the deterministic pump below, so it is a golden too.
  //   7 = READY as the device ACTUALLY boots now: setup no longer waits for the
  //       association, so the WiFi row is still live-but-unfinished at
  //       hand-over. This is the common frame -- it needs a golden more than 6
  //       does, because it is the one a cold boot shows.
  // Raised before the UI8_STRESS check so the heap figure can include it: on
  // the device it is up while ui8_build() and the log replay run.
  // UI8_RECCONF puts up the unusual-reading confirmation with the numbers that
  // caused it to exist: 3162 g recorded against the 5237-5872 g
  // band babyband.* had for that day. Pinned because it is a modal that
  // appears at the worst moment --
  // one hand on a baby -- so Cancel has to be where the thumb already is, and
  // the two weights have to be readable without putting the baby down.
  { const char *rc = getenv("UI8_RECCONF");
    if (rc) ui8_record_confirm(3162, 5237, 5872, ui8_tr(UI8_S_ST_NOT_ON));
  }

  // UI8_RENAME puts up the rename sheet for the first tare item. =1 is the
  // Latin keypad, which is what an English UI opens on; =zy is the 注音 one
  // with ㄋㄧㄠㄅㄨ already composed, which is the frame that proves the whole
  // input method -- the strip has to be offering 尿布 as its first candidate,
  // not two pages of characters beginning with ㄋ.
  { const char *rn = getenv("UI8_RENAME");
    if (rn) ui8_rename_open(0, rn[0] == 'z' ? "ㄋㄧㄠㄅㄨ" : NULL);
  }

  // UI8_SCAN=1 opens the scale picker mid-scan with nothing found yet (the
  // frame a first boot shows longest); =2 fills it with results; =4 is the
  // already-connected case, which finds nothing and must not say so. The sheet is
  // the one screen a new owner cannot avoid, so both states get pinned.
  { const char *sn = getenv("UI8_SCAN");
    if (sn) {
      ui8_scan_open(atoi(sn) == 3 ? "" : "c7:84:05:9c:5d:98");
      // == 2, not >= 2: `>=` also matched 3, so the "nothing found" state
      // rendered three devices and the caption "3 found". It would have been
      // pinned as the golden for the empty case.
      if (atoi(sn) == 2) {
        ui8_scan_add("Hatch Baby Grow", "c7:84:05:9c:5d:98", -54);
        ui8_scan_add("Hatch Baby Grow", "d1:22:9f:0e:41:7b", -78);
        ui8_scan_add("", "e9:0b:34:ac:12:55", -91);
        { char b[32]; snprintf(b, sizeof(b), ui8_tr(UI8_S_SC_FOUND), 3);
          ui8_scan_status(b); }
      } else if (atoi(sn) == 3) {
        ui8_scan_status(ui8_tr(UI8_S_SC_NONE));
      } else if (atoi(sn) == 4) {
        // The scale is connected, so it is not advertising and the scan finds
        // nothing. Pinned because the obvious regression is going back to
        // "no scales found - is it awake?" on a working link.
        ui8_scan_status(ui8_tr(UI8_S_SC_LINKED));
      }
      pump(60);
    } }

  // The setup sheets. Each is a full-screen modal a new owner cannot avoid, and
  // between them they are the whole reason anyone but the author can own one of
  // these -- so each state gets pinned.
  //   UI8_WIFI=1 mid-scan  2 networks listed  3 nothing found
  //   UI8_KB=1   the passphrase keyboard, reached by "tapping" the first row
  //   UI8_MQTT=1 the broker form   UI8_BABY=1 birth weight + date
  { const char *wn = getenv("UI8_WIFI");
    const char *kb = getenv("UI8_KB");
    if (wn || kb) {
      ui8_wifi_open("Mezlab-2.4G");
      const int n = wn ? atoi(wn) : 2;
      if (n == 2 || n == 4 || kb) {
        ui8_wifi_add("Mezlab-2.4G",      -47, true);
        ui8_wifi_add("Mezlab-5G",        -61, true);
        ui8_wifi_add("xfinitywifi",      -79, false);
        // A neighbour's router, in a script no font on this device carries.
        // Pinned deliberately: the row must come back as '?' and stay
        // pickable, not as a line of tofu boxes.
        ui8_wifi_add("\xe5\xb0\x8f\xe7\xb1\xb3-5G",    -84, true);
        ui8_wifi_add("TP-Link_Guest_8F2C", -88, true);
        // n == 4: reopened while the cached list is being refreshed underneath.
        // The rows are last scan's; the caption says so.
        { char b[64];
          if (n == 4) snprintf(b, sizeof(b), ui8_tr(UI8_S_WF_AGAIN), 5);
          else        snprintf(b, sizeof(b), ui8_tr(UI8_S_SC_FOUND), 5);
          ui8_wifi_status(b); }
      } else if (n == 3) {
        ui8_wifi_status(ui8_tr(UI8_S_WF_NONE));
      }
      // The keyboard is reached only by picking a secured network, which is
      // also the only path that exists on the device.
      if (kb) ui8_wifi_pick(0);
      pump(60);
    } }
  { const char *mq = getenv("UI8_MQTT");
    if (mq) { ui8_mqtt_open();
              if (mq[0] == '2') ui8_mqtt_status(ui8_tr(UI8_S_MQ_SEARCHING));
              pump(60); } }
  { const char *bb = getenv("UI8_BABY");
    if (bb) { if (bb[0] == '2') ui8_set_baby(0, 1970, 1, 1);   // never configured
              ui8_baby_open(); pump(60); } }

  { const char *sp = getenv("UI8_SPLASH");
    if (sp) {
      ui8_splash("build Oct 24 2026");
      int n = atoi(sp);
      const int wifiJoining = n > UI8_BOOT_READY + 1;  // 7: mirror app8.cpp's READY
      if (wifiJoining) n = UI8_BOOT_READY + 1;
      for (int k = 1; k < n && k <= UI8_BOOT_READY; k++) {
        ui8_splash_step(k);
        if (k == UI8_BOOT_READY && wifiJoining) ui8_splash_pending(UI8_BOOT_WIFI);
        pump(90);
      }
      // UI8_SPLASH_MS=<ms> pumps extra time before capture, to look at the
      // ready pulse at a chosen phase. Not used by the goldens.
      if (getenv("UI8_SPLASH_MS")) pump(atoi(getenv("UI8_SPLASH_MS")));
    } }

  // Worst-case exercise (UI8_STRESS=<rows>): the weigh-in log holds up to
  // WREC_MAX=40 rows on the device, far more than this preview shows. Builds
  // every tab with a full log and reports the heap.
  //
  // The heap FIGURE is a simulator property, not a device one: lvconf8 sets
  // LV_MEM_CUSTOM 1 and allocates from the 8 MB PSRAM. What this still catches
  // is the thing that matters -- a layout that cannot be built at all.
  // UI8_PERF=<rows>: what does one frame cost with the Wi-Fi picker up? The
  // device's top bar carries the live weight, so it redirties every frame no
  // matter what is on top of it -- that is the condition to reproduce, and the
  // number that matters is pixels flushed per frame, not wall time on a PC.
  if (getenv("UI8_PERF")) {
    const int rows = atoi(getenv("UI8_PERF"));
    if (rows > 0) {
      ui8_wifi_open("Mezlab-2.4G");
      ui8_wifi_clear();
      for (int i = 0; i < rows; i++) {
        char nm[40]; snprintf(nm, sizeof(nm), "network-%02d", i);
        ui8_wifi_add(nm, -40 - i * 3, i != 2);
      }
    }
    pump(300);
    for (int warm = 0; warm < 3; warm++) { lv_tick_inc(15); lv_timer_handler(); }
    g_flushPx = 0;
    struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
    const int N = 60;
    for (int i = 0; i < N; i++) {
      ui8_set_weight_g(3200 + (i % 7));      // exactly what the scale does
      lv_tick_inc(15); lv_timer_handler();
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    const double us = ((t1.tv_sec - t0.tv_sec) * 1e6 + (t1.tv_nsec - t0.tv_nsec) / 1e3) / N;
    printf("rows %-3d  %8.1f us/frame  %7lu px/frame  (%.0f%% of the 153600 px panel)\n",
           rows, us, g_flushPx / N, 100.0 * (double)(g_flushPx / N) / 153600.0);
    return 0;
  }
  if (getenv("UI8_STRESS")) {
    int nrows = atoi(getenv("UI8_STRESS"));
    for (int i = 0; i < nrows; i++) ui8_wlog_add(3000 + i, "Mon, Mar 16 26", "11:28 AM");
    pump(400);
    for (unsigned i = 0; i < 7; i++) { ui8_show_tab(i); pump(200); }
    lv_mem_monitor_t m; lv_mem_monitor(&m);
    printf("rows %2d -> LVGL heap: %u/%u bytes used (%u%%), largest free block %u, frag %u%%\n",
           nrows, (unsigned)(m.total_size - m.free_size), (unsigned)m.total_size,
           (unsigned)m.used_pct, (unsigned)m.free_biggest_size, (unsigned)m.frag_pct);
    return 0;
  }

  // UI8_REBUILD rebuilds the screen the way the language / tab / layout pickers
  // do. "bare" rebuilds and pushes NOTHING afterwards, which is what the app
  // effectively did while its change-guards still held the pre-rebuild values:
  // every label sits at its build-time default ("connecting to scale...",
  // "-- g", a dash for the stable tick) with a live weight on the pad. That
  // state is worth pinning, because it is what the bug looked like.
  // Any other value re-pushes the same state afterwards, for eyeballing.
  { const char *rb = getenv("UI8_REBUILD");
    if (rb) { ui8_rebuild(); if (strcmp(rb, "bare") != 0) seed_live(); } }

  // UI8_SCROLL=<px> scrolls each tab's page down before capture. The More tab is
  // now longer than the screen, so without this its lower half is untestable.
  const int scrollPx = getenv("UI8_SCROLL") ? atoi(getenv("UI8_SCROLL")) : 0;

  pump(400);
  if (rules_cross_controls(lv_scr_act())) return 3;
  const char *names[] = {"scale", "log", "growth", "weights", "today", "tare", "more"};
  for (unsigned i = 0; i < 7; i++) {
    ui8_show_tab(i); pump(200);
    if (scrollPx) {
      // More is the exception: it pins a Setup/General switch and scrolls the
      // page under it, so scrolling the tab would just slide the switch off.
      if (i == 6) { ui8_more_page(1); ui8_more_scroll(scrollPx); }
      else {
        lv_obj_t *tv = ui8_tabview();
        lv_obj_t *pg = lv_obj_get_child(lv_tabview_get_content(tv), lv_tabview_get_tab_act(tv));
        if (pg) lv_obj_scroll_by(pg, 0, -scrollPx, LV_ANIM_OFF);
      }
      pump(100);
    }
    snprintf(path, sizeof(path), "%s/%s.ppm", dir, names[i]); save_ppm(path);
  }
  return 0;
}
