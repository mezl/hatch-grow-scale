// Host test for dayhist.h -- the growth record's storage.
//
// This is the file the Growth tab's twenty weeks and twelve months are read
// out of, and it is the only copy of weights older than the last forty
// weigh-ins. A golden image cannot tell a correct day from a wrong one, and
// the LVGL simulator never links app8.cpp, so the ordering, the replace and
// the drop-the-oldest path are checked here instead.
#include <stdio.h>
#include <string.h>
#include "../src/dayhist.h"
#include "../src/daykey.h"

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("  FAIL "); printf(__VA_ARGS__); \
                                       printf("  (%s:%d)\n", __FILE__, __LINE__); fails++; } } while (0)

static long D(int y, int m, int d) { return daykey_civil_day(y, m, d); }

static void t_order_and_replace(void) {
  DHRec h[8]; int n = 0;
  // Out of order on purpose: a backfill arrives oldest-last as easily as
  // oldest-first, and the chart reads the array straight through.
  CHECK(dayhist_put(h, &n, 8, D(2026, 10, 20), 4800) == 1, "first put");
  CHECK(dayhist_put(h, &n, 8, D(2026, 10, 18), 4700) == 1, "earlier put");
  CHECK(dayhist_put(h, &n, 8, D(2026, 10, 25), 4900) == 1, "later put");
  CHECK(n == 3, "three days, got %d", n);
  CHECK(dayhist_day(h, 0) == D(2026, 10, 18), "oldest first");
  CHECK(dayhist_day(h, 1) == D(2026, 10, 20), "middle");
  CHECK(dayhist_day(h, 2) == D(2026, 10, 25), "newest last");

  // Re-recording a day replaces it and does not grow the store. Same value
  // twice reports "nothing changed", which is what spares the NVS write on
  // every weigh-in that confirms the day's median rather than moving it.
  CHECK(dayhist_put(h, &n, 8, D(2026, 10, 20), 4855) == 1, "replace reports a change");
  CHECK(n == 3, "replace did not grow the store, got %d", n);
  CHECK(dayhist_get(h, n, D(2026, 10, 20)) == 4855, "replaced value");
  CHECK(dayhist_put(h, &n, 8, D(2026, 10, 20), 4855) == 0, "identical put is a no-op");
  CHECK(dayhist_get(h, n, D(2026, 10, 19)) == -1, "a day nobody weighed on is absent");
}

static void t_drop_oldest_when_full(void) {
  DHRec h[4]; int n = 0;
  for (int i = 0; i < 4; i++) dayhist_put(h, &n, 4, D(2026, 10, 1) + i, 4000 + i);
  CHECK(n == 4, "full, got %d", n);
  CHECK(dayhist_put(h, &n, 4, D(2026, 10, 5), 4444) == 1, "put into a full store");
  CHECK(n == 4, "still full, got %d", n);
  CHECK(dayhist_day(h, 0) == D(2026, 10, 2), "10/1 was dropped");
  CHECK(dayhist_get(h, n, D(2026, 10, 1)) == -1, "10/1 is gone");
  CHECK(dayhist_get(h, n, D(2026, 10, 5)) == 4444, "10/5 landed");
  // ...and the survivors kept their order and their values.
  for (int i = 0; i < 3; i++)
    CHECK(dayhist_get(h, n, D(2026, 10, 2) + i) == 4001 + i, "survivor %d", i);

  // A day older than everything held, with no room for it, is refused rather
  // than dropped straight back out -- which would have thrown away a real day
  // to make room for one that cannot be kept.
  CHECK(dayhist_put(h, &n, 4, D(2026, 9, 1), 3900) == 0, "too old for a full store");
  CHECK(n == 4 && dayhist_day(h, 0) == D(2026, 10, 2), "...and nothing was lost");

  // Replacing a day in a FULL store must still replace, never evict.
  CHECK(dayhist_put(h, &n, 4, D(2026, 10, 3), 4321) == 1, "replace while full");
  CHECK(n == 4 && dayhist_get(h, n, D(2026, 10, 3)) == 4321, "...in place");
  CHECK(dayhist_day(h, 0) == D(2026, 10, 2), "...and the oldest survived");
}

// Removing a day. This is the other half of wlogdel: a bad weigh-in that was
// the only row for its day leaves the log with nothing to resync from, so the
// record has to be able to drop the day outright.
static void t_delete(void) {
  printf("-- delete --\n");
  DHRec h[8]; int n = 0;
  dayhist_put(h, &n, 8, D(2026, 11, 7), 5336);
  dayhist_put(h, &n, 8, D(2026, 11, 8), 3162);    // the misreading
  dayhist_put(h, &n, 8, D(2026, 11, 9), 5476);

  CHECK(dayhist_del(h, &n, D(2026, 11, 8)) == 1, "delete reports the change");
  CHECK(n == 2, "two days left, got %d", n);
  CHECK(dayhist_get(h, n, D(2026, 11, 8)) == -1, "the day is gone");
  CHECK(dayhist_day(h, 0) == D(2026, 11, 7), "neighbours keep their order (oldest)");
  CHECK(dayhist_day(h, 1) == D(2026, 11, 9), "neighbours keep their order (newest)");
  CHECK(dayhist_get(h, n, D(2026, 11, 7)) == 5336, "neighbour's value untouched");
  CHECK(dayhist_get(h, n, D(2026, 11, 9)) == 5476, "neighbour's value untouched");

  CHECK(dayhist_del(h, &n, D(2026, 11, 8)) == 0, "deleting it twice is a no-op");
  CHECK(dayhist_del(h, &n, D(2026, 11, 20)) == 0, "deleting a day nobody weighed on");
  CHECK(n == 2, "no-ops did not change the count, got %d", n);

  // The ends, where a memmove is easiest to get wrong.
  CHECK(dayhist_del(h, &n, D(2026, 11, 9)) == 1, "delete the newest");
  CHECK(n == 1 && dayhist_day(h, 0) == D(2026, 11, 7), "only the oldest is left");
  CHECK(dayhist_del(h, &n, D(2026, 11, 7)) == 1, "delete the last one");
  CHECK(n == 0, "the store is empty, got %d", n);
  CHECK(dayhist_del(h, &n, D(2026, 11, 7)) == 0, "delete from an empty store");

  // And it is still a usable store afterwards.
  CHECK(dayhist_put(h, &n, 8, D(2026, 11, 9), 5476) == 1, "put after emptying");
  CHECK(n == 1 && dayhist_get(h, n, D(2026, 11, 9)) == 5476, "and it reads back");
  CHECK(dayhist_del(h, &n, DH_EPOCH - 1) == 0, "a day before the epoch is refused");
}

static void t_a_full_year(void) {
  // The point of the whole file: four hundred days, inserted one a day the
  // way the device will, and the twenty-week and twelve-month windows still
  // find data at the far end of themselves.
  static DHRec h[400]; int n = 0;
  const long start = D(2026, 1, 1);
  for (int i = 0; i < 400; i++) dayhist_put(h, &n, 400, start + i, 3400 + i * 10);
  CHECK(n == 400, "a full year, got %d", n);
  CHECK(dayhist_day(h, 0) == start, "oldest is day 0");
  CHECK(dayhist_day(h, 399) == start + 399, "newest is day 399");
  const long newest = dayhist_day(h, n - 1);
  CHECK(dayhist_get(h, n, newest - 139) > 0, "twenty weeks back is still held");
  CHECK(dayhist_get(h, n, newest - 364) > 0, "twelve months back is still held");
  // Day 401 pushes day 0 out, and nothing else moves.
  dayhist_put(h, &n, 400, start + 400, 9999);
  CHECK(n == 400 && dayhist_day(h, 0) == start + 1, "the year rolls");
  CHECK(dayhist_get(h, n, start + 400) == 9999, "the new day landed");
  CHECK(dayhist_get(h, n, start + 1) == 3410, "its neighbour is intact");
}

static void t_epoch_edges(void) {
  DHRec h[4]; int n = 0;
  CHECK(dayhist_put(h, &n, 4, DH_EPOCH - 1, 4000) == 0, "before the epoch is refused");
  CHECK(n == 0, "...and stored nothing");
  CHECK(dayhist_put(h, &n, 4, DH_EPOCH, 4000) == 1, "the epoch itself is fine");
  CHECK(dayhist_day(h, 0) == DH_EPOCH, "round trip through the uint16");
  CHECK(dayhist_get(h, n, DH_EPOCH - 1) == -1, "get before the epoch");
  // A negative weight is refused: the boot tare can produce one, and it is
  // not a growth record, it is a broken zero.
  CHECK(dayhist_put(h, &n, 4, DH_EPOCH + 1, -5462) == 0, "negative grams refused");
}

static void t_civil_round_trip(void) {
  // daykey_civil() is what turns a stored day number back into "10/18" on the
  // axis. Walk four years, month ends and a leap day included.
  for (long z = D(2025, 1, 1); z <= D(2028, 12, 31); z++) {
    int y, m, d;
    daykey_civil(z, &y, &m, &d);
    CHECK(daykey_civil_day(y, m, d) == z, "round trip at %ld -> %04d-%02d-%02d", z, y, m, d);
    if (fails) return;                           // one is enough; do not print 1400
  }
  int y, m, d;
  daykey_civil(D(2028, 2, 29), &y, &m, &d);
  CHECK(y == 2028 && m == 2 && d == 29, "leap day, got %04d-%02d-%02d", y, m, d);
}

int main(void) {
  t_order_and_replace();
  t_drop_oldest_when_full();
  t_delete();
  t_a_full_year();
  t_epoch_edges();
  t_civil_round_trip();
  if (fails) { printf("dayhist: %d check(s) FAILED\n", fails); return 1; }
  printf("dayhist: all checks passed\n");
  return 0;
}
