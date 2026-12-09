// The growth record: one weight a day, kept for more than a year.
//
// The weigh-in log (WRec, wlog_compact.h) cannot be the growth record. It is
// 44 bytes a row because it carries the formatted date and time the Weights
// tab prints, and the WHOLE log is serialised into one MQTT payload on every
// change -- so it is capped at 40 rows, which after daily compaction is 40
// days. The Growth tab's windows ask for twenty weeks and twelve months.
// Forty days cannot answer that: the tab was showing three weekly buckets and
// two monthly ones no matter how long the device had been running.
//
// So the growth record gets its own store: a day number and a weight, four
// bytes, four hundred of them. 1600 bytes of NVS buys thirteen months, which
// is one more than the longest window asks for. It holds a DERIVED value --
// the day's median, the same number the Weights tab shows once that day has
// been compacted -- so the weigh-in log stays the thing you scroll and edit,
// and this stays the thing the chart reads.
//
// Pure: no clock, no NVS, no MQTT, no allocation. In its own header so that
// firmware/sim/test_dayhist.c compiles the REAL functions rather than a copy.
#pragma once
#include <stdint.h>
#include <string.h>

// Days since 1970-01-01, the epoch daykey_civil_day() counts from, are about
// 20 700 today and grow by 365 a year, so they do not fit a uint16_t for very
// long. Stored relative to this instead: 2024-10-04, comfortably before the
// device existed, which leaves room until the year 2203.
#define DH_EPOCH 20000L

// How many days both the firmware and the UI keep. Thirteen months: one more
// than the longest window asks for, so the 12-month range is always drawn
// from a record that reaches past its own far end.
#define DH_DAYS 400

// One day of the record. grams is a uint16_t: the pad reads to 8 kg and the
// field holds 65, so the headroom is the scale's, not the format's.
typedef struct { uint16_t day; uint16_t grams; } DHRec;

// Kept ascending by day, oldest first, one entry per day, no gaps stored for
// the days nobody weighed on -- a day with no weigh-in simply is not here,
// which is what lets the chart draw the gaps in the data honestly.

// Where `day` sits, or where it would be inserted: the first index whose day
// is >= the one asked for. Linear from the END, because every real insert is
// today's and today is the last entry; a scan from the front would walk a
// year of history to add one row.
static inline int dayhist_pos(const DHRec *h, int n, long day) {
  if (day < DH_EPOCH) return -1;                 // before the epoch: not representable
  const uint16_t k = (uint16_t)(day - DH_EPOCH);
  int i = n;
  while (i > 0 && h[i - 1].day >= k) i--;        // >=, so an existing day lands ON itself
  return i;
}

// Record `grams` as the weight for `day`, replacing that day if it is already
// here. Returns 1 if anything changed, so the caller can skip the NVS write
// and the repaint -- which matters, because this is called on every weigh-in
// and most of them land on a day that already holds the same median.
//
// When the store is full the OLDEST day is dropped, which is the same way the
// weigh-in log makes room. A day older than everything held, arriving at a
// full store, is refused rather than dropped straight back out again.
static inline int dayhist_put(DHRec *h, int *n, int cap, long day, int grams) {
  if (day < DH_EPOCH || grams < 0 || cap <= 0) return 0;
  if (grams > 65535) grams = 65535;
  const uint16_t k = (uint16_t)(day - DH_EPOCH);
  int i = dayhist_pos(h, *n, day);
  if (i < *n && h[i].day == k) {                 // this day is already recorded
    if (h[i].grams == (uint16_t)grams) return 0;
    h[i].grams = (uint16_t)grams;
    return 1;
  }
  if (*n >= cap) {
    if (i == 0) return 0;                        // older than everything, and no room
    memmove(&h[0], &h[1], (size_t)(*n - 1) * sizeof(DHRec));   // drop the oldest day
    (*n)--; i--;
  }
  memmove(&h[i + 1], &h[i], (size_t)(*n - i) * sizeof(DHRec));
  h[i].day = k; h[i].grams = (uint16_t)grams;
  (*n)++;
  return 1;
}

// The weight recorded for `day`, or -1 if that day holds none.
static inline int dayhist_get(const DHRec *h, int n, long day) {
  const int i = dayhist_pos(h, n, day);
  if (i < 0 || i >= n) return -1;
  return h[i].day == (uint16_t)(day - DH_EPOCH) ? (int)h[i].grams : -1;
}

// Take a day out of the record. Returns 1 if it was there and is now gone.
//
// A bad weigh-in is deleted from the LOG with wlogdel, and dhSyncFromLog()
// then recomputes that day from the rows that are left. But if the bad row
// was the day's only one, the log no longer covers that day at all, and the
// sync deliberately never touches a day the log does not hold -- that is what
// lets the record outlive the log. So the record would keep the bad number
// for good. This is the other half of that deletion.
static inline int dayhist_del(DHRec *h, int *n, long day) {
  if (day < DH_EPOCH) return 0;
  const uint16_t k = (uint16_t)(day - DH_EPOCH);
  const int i = dayhist_pos(h, *n, day);
  if (i < 0 || i >= *n || h[i].day != k) return 0;
  memmove(&h[i], &h[i + 1], (size_t)(*n - i - 1) * sizeof(DHRec));
  (*n)--;
  return 1;
}

// Entry i's day, back as the continuous day number the rest of the code uses.
static inline long dayhist_day(const DHRec *h, int i) {
  return (long)h[i].day + DH_EPOCH;
}
