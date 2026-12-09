// Host test for daykey.h: reading a weigh-in's stored date key back as a date.
//
// The Growth tab's Days / Weeks / Month buckets are built entirely out of this
// parse. A golden image cannot tell a correct bucket from a wrong one — both
// are a line on a chart — so the arithmetic is tested here instead, against
// the real header the firmware compiles.
//
//   cc -I../src -o test_daykey test_daykey.c && ./test_daykey
#include "daykey.h"
#include <stdio.h>

static int fails = 0;
#define CHECK(cond, ...) do { if (!(cond)) { \
    printf("  FAIL %s:%d  ", __func__, __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

// The one format the firmware ever writes: strftime "%a, %b %d %y".
static void the_real_key_parses(void) {
  int y = 0, m = 0, d = 0;
  CHECK(daykey_parse("Fri, Jul 10 26", &y, &m, &d), "did not parse");
  CHECK(y == 2026 && m == 7 && d == 10, "got %d-%02d-%02d", y, m, d);
  CHECK(daykey_parse("Tue, Oct 27 26", &y, &m, &d) && m == 10 && d == 27, "oct");
  CHECK(daykey_parse("Wed, Jan 01 27", &y, &m, &d) && y == 2027 && m == 1 && d == 1, "new year");
  CHECK(daykey_parse("Mon, Dec 31 26", &y, &m, &d) && m == 12 && d == 31, "dec");
}

// Anything that is not a date is reported as not a date, never guessed at. The
// simulator and the Weights tab both pass plain labels through this field.
static void a_label_is_not_a_date(void) {
  CHECK(!daykey_parse("Today", NULL, NULL, NULL), "Today parsed");
  CHECK(!daykey_parse("", NULL, NULL, NULL), "empty parsed");
  CHECK(!daykey_parse(NULL, NULL, NULL, NULL), "NULL parsed");
  CHECK(!daykey_parse("Fri, Xxx 10 26", NULL, NULL, NULL), "bad month parsed");
  CHECK(!daykey_parse("Fri, Jul xx 26", NULL, NULL, NULL), "bad day parsed");
  CHECK(!daykey_parse("Fri Jul 10 26", NULL, NULL, NULL), "no comma parsed");
  CHECK(daykey_day("Today") == -1 && daykey_month("Today") == -1, "label got a number");
}

// Day numbers have to be continuous, because the week buckets are built by
// SUBTRACTING them. Month ends and year ends are where a naive y*372+m*31+d
// would quietly put two adjacent days a fortnight apart.
static void day_numbers_are_continuous(void) {
  CHECK(daykey_day("Sat, Aug 01 26") - daykey_day("Fri, Jul 31 26") == 1, "jul->aug");
  CHECK(daykey_day("Thu, Oct 01 26") - daykey_day("Wed, Sep 30 26") == 1, "sep->oct");
  CHECK(daykey_day("Fri, Jan 01 27") - daykey_day("Thu, Dec 31 26") == 1, "year end");
  CHECK(daykey_day("Mon, Mar 01 27") - daykey_day("Sun, Feb 28 27") == 1, "non-leap feb");
  CHECK(daykey_day("Sat, Mar 01 28") - daykey_day("Tue, Feb 29 28") == 1, "leap day");
  CHECK(daykey_day("Wed, Feb 29 28") - daykey_day("Tue, Feb 28 28") == 1, "into leap day");
  // The span the device actually holds: 40 daily rows.
  CHECK(daykey_day("Fri, Apr 24 26") - daykey_day("Mon, Mar 16 26") == 39, "40-row span");
}

// Month numbers likewise: December to January is one month, not minus eleven.
static void month_numbers_are_continuous(void) {
  CHECK(daykey_month("Thu, Oct 01 26") - daykey_month("Tue, Sep 01 26") == 1, "sep->oct");
  CHECK(daykey_month("Fri, Jan 01 27") - daykey_month("Thu, Dec 31 26") == 1, "year end");
  CHECK(daykey_month("Tue, Oct 27 26") == daykey_month("Thu, Oct 01 26"), "same month");
  CHECK(daykey_month("Tue, Oct 27 26") != daykey_month("Tue, Sep 01 26"), "different months");
}

int main(void) {
  the_real_key_parses();
  a_label_is_not_a_date();
  day_numbers_are_continuous();
  month_numbers_are_continuous();
  printf(fails ? "daykey: %d CHECK(s) FAILED\n" : "daykey: all checks passed\n", fails);
  return fails ? 1 : 0;
}
