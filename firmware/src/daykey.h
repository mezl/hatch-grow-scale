// Reading the weight log's date key back as a date.
//
// A recorded weigh-in stores its date as the already-formatted string the
// Weights tab prints -- "Fri, Jul 10 26", strftime "%a, %b %d %y" -- and
// nothing else. There is no epoch in the record, and adding one would change
// the size of the NVS blob, which wlogLoad() reads as corruption and answers
// by dropping the whole log. That is the baby's growth record, deleted to make
// room for a field. So the Growth tab's day / week / month buckets parse the
// string back instead.
//
// Pure: no clock, no locale, no allocation. In its own header so that
// firmware/sim/test_daykey.c compiles the REAL function rather than a copy of
// it -- a golden image cannot tell a correct bucket from a wrong one, and the
// simulator never sees the firmware's clock.
#pragma once
#include <stddef.h>

// "Fri, Jul 10 26" -> y 2026, m 7, d 10. Returns 1 on success.
// Returns 0 for anything else, which includes the empty string and the plain
// labels some callers pass ("Today"): a record whose date cannot be read is
// not guessed at, it is left out of the buckets.
static inline int daykey_parse(const char *s, int *y, int *m, int *d) {
  static const char MON[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
  if (!s) return 0;
  const char *p = s;
  while (*p && *p != ',') p++;              // skip the weekday, whatever its length
  if (*p != ',') return 0;
  p++;
  while (*p == ' ') p++;
  if (!p[0] || !p[1] || !p[2]) return 0;
  int mon = -1;
  for (int i = 0; i < 12; i++)
    if (MON[i * 3] == p[0] && MON[i * 3 + 1] == p[1] && MON[i * 3 + 2] == p[2]) { mon = i + 1; break; }
  if (mon < 0) return 0;
  p += 3;
  while (*p == ' ') p++;
  if (p[0] < '0' || p[0] > '9' || p[1] < '0' || p[1] > '9') return 0;
  const int day = (p[0] - '0') * 10 + (p[1] - '0');
  if (day < 1 || day > 31) return 0;
  p += 2;
  while (*p == ' ') p++;
  if (p[0] < '0' || p[0] > '9' || p[1] < '0' || p[1] > '9') return 0;
  // Two-digit year, as strftime %y wrote it. This device was built in 2026 and
  // its records are all "26"; the century is simply assumed, the same
  // assumption the format itself already made when it dropped the digits.
  const int year = 2000 + (p[0] - '0') * 10 + (p[1] - '0');
  if (y) *y = year;
  if (m) *m = mon;
  if (d) *d = day;
  return 1;
}

// Days since 1970-01-01 for a proleptic Gregorian date (Howard Hinnant's
// days_from_civil). Only ever used for differences and ordering, so the epoch
// it counts from does not matter -- that it is continuous across month and
// year ends does.
static inline long daykey_civil_day(int y, int m, int d) {
  y -= m <= 2;
  const long era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - (int)(era * 400));
  const unsigned doy = (unsigned)((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1);
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097L + (long)doe - 719468L;
}

// The record's day as a continuous day number, or -1 if the key will not parse.
static inline long daykey_day(const char *s) {
  int y, m, d;
  if (!daykey_parse(s, &y, &m, &d)) return -1;
  return daykey_civil_day(y, m, d);
}

// The record's calendar month as a continuous month number, or -1.
static inline long daykey_month(const char *s) {
  int y, m, d;
  if (!daykey_parse(s, &y, &m, &d)) return -1;
  return (long)y * 12 + (m - 1);
}

// The inverse of daykey_civil_day: a continuous day number back to a date.
// (Howard Hinnant's civil_from_days.) The Growth tab needs it because the
// daily history stores day NUMBERS, not the formatted key strings the log
// keeps -- a year of those would not fit anywhere -- and the axis still has
// to print "10/18".
static inline void daykey_civil(long z, int *y, int *m, int *d) {
  z += 719468L;
  const long era = (z >= 0 ? z : z - 146096L) / 146097L;
  const unsigned doe = (unsigned)(z - era * 146097L);
  const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const long yy = (long)yoe + era * 400;
  const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const unsigned mp = (5 * doy + 2) / 153;
  const unsigned dd = doy - (153 * mp + 2) / 5 + 1;
  const unsigned mm = mp + (mp < 10 ? 3 : -9);
  if (y) *y = (int)(yy + (mm <= 2));
  if (m) *m = (int)mm;
  if (d) *d = (int)dd;
}
