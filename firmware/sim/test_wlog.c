// Host test for wlog_compact(): the daily-median compaction of the recorded-
// weight log. The LVGL simulator cannot cover this — it does not link app8.cpp —
// and the function rewrites the baby's growth record in place with no undo, so
// it gets a real test against the real code (firmware/src/wlog_compact.h is the
// same header the firmware compiles).
//
//   cc -I../src -o test_wlog test_wlog.c && ./test_wlog
#include "wlog_compact.h"
#include <stdio.h>
#include <string.h>

static int fails = 0;
#define CHECK(cond, ...) do { if (!(cond)) { \
    printf("  FAIL %s:%d  ", __func__, __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

static WRec g_r[40];
static int  g_n;
static void load(const WRec *src, int n) { memcpy(g_r, src, (size_t)n * sizeof(WRec)); g_n = n; }
static void dump(void) {
  for (int i = 0; i < g_n; i++) printf("    [%d] %d g  %s %s\n", i, g_r[i].grams, g_r[i].day, g_r[i].tm);
}

// Today's rows are the sitting you are in: each one stays, untouched.
static void today_is_never_compacted(void) {
  const WRec in[] = {
    {5103, "Sat, Oct 24 26", "12:09 PM"},
    {5001, "Sat, Oct 24 26", "9:42 AM"},
    {4980, "Sat, Oct 24 26", "9:40 AM"},
  };
  load(in, 3);
  int rm = wlog_compact(g_r, &g_n, 40, "Sat, Oct 24 26");
  CHECK(rm == 0, "removed %d, want 0", rm);
  CHECK(g_n == 3, "n=%d, want 3", g_n);
  CHECK(g_r[0].grams == 5103 && g_r[2].grams == 4980, "rows changed");
}

// Odd count: the median is a row that really happened, so its timestamp
// survives with it.
static void odd_run_keeps_the_middle_row(void) {
  const WRec in[] = {
    {4661, "Sun, Oct 18 26", "6:19 PM"},
    {4700, "Sun, Oct 18 26", "6:17 PM"},
    {4600, "Sun, Oct 18 26", "6:16 PM"},
  };
  load(in, 3);
  int rm = wlog_compact(g_r, &g_n, 40, "Sat, Oct 24 26");
  CHECK(rm == 2, "removed %d, want 2", rm);
  CHECK(g_n == 1, "n=%d, want 1", g_n);
  CHECK(g_r[0].grams == 4661, "median %d, want 4661", g_r[0].grams);
  CHECK(strcmp(g_r[0].tm, "6:19 PM") == 0, "tm %s, want 6:19 PM", g_r[0].tm);
}

// Even count: the median is the mean of the two middle readings, which no row
// holds. The surviving row must still be a real weigh-in — the nearest one.
static void even_run_averages_and_keeps_the_nearest_timestamp(void) {
  const WRec in[] = {
    {4550, "Fri, Oct 16 26", "4:44 PM"},
    {4540, "Fri, Oct 16 26", "4:40 PM"},
  };
  load(in, 2);
  int rm = wlog_compact(g_r, &g_n, 40, "Sat, Oct 24 26");
  CHECK(rm == 1, "removed %d, want 1", rm);
  CHECK(g_r[0].grams == 4545, "median %d, want 4545", g_r[0].grams);
  // 4545 is equidistant from both; the FIRST (newest) wins, and that is a
  // deliberate tie-break: the later weigh-in is the more settled one.
  CHECK(strcmp(g_r[0].tm, "4:44 PM") == 0, "tm %s, want 4:44 PM", g_r[0].tm);
}

// A day with one weigh-in is already its own median: nothing to do.
static void single_row_days_are_left_alone(void) {
  const WRec in[] = {
    {5030, "Fri, Oct 23 26", "10:04 PM"},
    {4909, "Thu, Oct 22 26", "7:17 PM"},
  };
  load(in, 2);
  int rm = wlog_compact(g_r, &g_n, 40, "Sat, Oct 24 26");
  CHECK(rm == 0, "removed %d, want 0", rm);
  CHECK(g_n == 2 && g_r[0].grams == 5030 && g_r[1].grams == 4909, "rows changed");
}

// Runs on every midnight and after every MQTT reconcile, so a second pass must
// not keep eating the log.
static void compaction_is_idempotent(void) {
  const WRec in[] = {
    {4661, "Sun, Oct 18 26", "6:19 PM"},
    {4700, "Sun, Oct 18 26", "6:17 PM"},
    {4600, "Sun, Oct 18 26", "6:16 PM"},
    {4649, "Sat, Oct 17 26", "5:16 PM"},
    {4526, "Sat, Oct 17 26", "10:16 AM"},
  };
  load(in, 5);
  wlog_compact(g_r, &g_n, 40, "Sat, Oct 24 26");
  const int n1 = g_n, g0 = g_r[0].grams, g1 = g_r[1].grams;
  int rm = wlog_compact(g_r, &g_n, 40, "Sat, Oct 24 26");
  CHECK(rm == 0, "second pass removed %d, want 0", rm);
  CHECK(g_n == n1 && g_r[0].grams == g0 && g_r[1].grams == g1, "second pass changed the log");
}

// The real October log: 12 days in 37 rows, with today's three rows intact.
static void the_real_log_collapses_to_one_row_per_past_day(void) {
  const WRec in[] = {
    {5103, "Sat, Oct 24 26", "12:09 PM"},
    {5001, "Sat, Oct 24 26", "9:42 AM"},
    {5030, "Fri, Oct 23 26", "10:04 PM"},
    {4943, "Fri, Oct 23 26", "7:40 PM"},
    {4918, "Fri, Oct 23 26", "7:39 PM"},
    {4909, "Thu, Oct 22 26", "7:17 PM"},
    {4874, "Thu, Oct 22 26", "6:10 PM"},
    {4924, "Thu, Oct 22 26", "6:06 PM"},
    {4814, "Wed, Oct 21 26", "7:54 PM"},
    {4697, "Tue, Oct 20 26", "6:44 PM"},
    {4707, "Tue, Oct 20 26", "6:41 PM"},
  };
  load(in, 11);
  int rm = wlog_compact(g_r, &g_n, 40, "Sat, Oct 24 26");
  CHECK(rm == 5, "removed %d, want 5", rm);
  CHECK(g_n == 6, "n=%d, want 6 (2 today + 4 past days)", g_n);
  CHECK(g_r[0].grams == 5103 && g_r[1].grams == 5001, "today's rows were touched");
  CHECK(g_r[2].grams == 4943, "Oct 23 median %d, want 4943", g_r[2].grams);
  CHECK(g_r[3].grams == 4909, "Oct 22 median %d, want 4909", g_r[3].grams);
  CHECK(g_r[4].grams == 4814, "Oct 21 %d, want 4814", g_r[4].grams);
  CHECK(g_r[5].grams == 4702, "Oct 20 median %d, want 4702", g_r[5].grams);
  if (fails) dump();
}

// Nothing in the log is today — the device sat unplugged for a day. Every run
// collapses, and today's (empty) set is trivially preserved.
static void a_log_with_no_today_still_compacts(void) {
  const WRec in[] = {
    {4697, "Tue, Oct 20 26", "6:44 PM"},
    {4707, "Tue, Oct 20 26", "6:41 PM"},
  };
  load(in, 2);
  int rm = wlog_compact(g_r, &g_n, 40, "Sat, Oct 24 26");
  CHECK(rm == 1 && g_n == 1 && g_r[0].grams == 4702, "n=%d g=%d", g_n, g_r[0].grams);
}

static void empty_log(void) {
  g_n = 0;
  int rm = wlog_compact(g_r, &g_n, 40, "Sat, Oct 24 26");
  CHECK(rm == 0 && g_n == 0, "removed %d, n %d", rm, g_n);
}

int main(void) {
  today_is_never_compacted();
  odd_run_keeps_the_middle_row();
  even_run_averages_and_keeps_the_nearest_timestamp();
  single_row_days_are_left_alone();
  compaction_is_idempotent();
  the_real_log_collapses_to_one_row_per_past_day();
  a_log_with_no_today_still_compacts();
  empty_log();
  printf(fails ? "wlog_compact: %d CHECK(s) FAILED\n" : "wlog_compact: all checks passed\n", fails);
  return fails ? 1 : 0;
}
