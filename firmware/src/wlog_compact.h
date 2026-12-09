// Daily-median compaction for the recorded-weight log.
//
// Lives in its own header, compiled into BOTH the firmware and a host test
// (firmware/sim/test_wlog.c), because it rewrites the baby's growth record in
// place and there is no undo. The LVGL simulator cannot reach it — it does not
// link app8.cpp — so a golden image would say nothing about it.
//
// Pure: no clock, no NVS, no MQTT. The caller decides what "today" is and
// whether the clock is trustworthy enough to ask.
#pragma once
#include <string.h>
#include <stdint.h>
#include <stdlib.h>

// One recorded weigh-in. day is the local date key ("Fri, Jul 10 26"), matched
// against ui8_set_today(); tm is 12-hour local ("7:09 AM").
typedef struct { int grams; char day[24]; char tm[16]; } WRec;

// Collapse every day EXCEPT `today` to a single row holding that day's median.
//
// A wriggling baby gets weighed two or three times in a sitting, and only one
// of those numbers is the day's weight — the rest are noise that turns the
// Weights tab into a scroll instead of a growth record. Today is left alone:
// today is the sitting you are in the middle of, and you want to see what you
// just logged. It also buys back history, since the ring is capped: 40 raw rows
// covered 12 days, 40 daily medians cover 40.
//
// rec is newest-first; rows of one day are contiguous. Compacts in place,
// updates *n, and returns the number of rows removed (0 = nothing to do, so the
// caller can skip the NVS write and the republish). Idempotent.
static inline int wlog_compact(WRec *rec, int *n, int cap, const char *today) {
  WRec *out = (WRec *)malloc((size_t)cap * sizeof(WRec));
  if (!out) return 0;                        // out of memory: leave the log alone
  int m = 0, removed = 0;
  for (int i = 0; i < *n; ) {
    int j = i;                               // [i, j) is one day's contiguous run
    while (j < *n && strcmp(rec[j].day, rec[i].day) == 0) j++;
    const int cnt = j - i;
    if (cnt == 1 || strcmp(rec[i].day, today) == 0) {
      for (int k = i; k < j; k++) out[m++] = rec[k];
    } else {
      int v[64];
      const int c = cnt > 64 ? 64 : cnt;
      for (int k = 0; k < c; k++) v[k] = rec[i + k].grams;
      for (int a = 1; a < c; a++) {          // insertion sort; cnt is 2-5 in practice
        int x = v[a], b = a - 1;
        while (b >= 0 && v[b] > x) { v[b + 1] = v[b]; b--; }
        v[b + 1] = x;
      }
      const int med = (c & 1) ? v[c / 2] : (v[c / 2 - 1] + v[c / 2] + 1) / 2;
      // An even count averages the two middle readings, so no stored row holds
      // exactly that value. Keep the timestamp of the weigh-in nearest it rather
      // than inventing one — the surviving row still points at a real moment.
      int best = i, bd = 0x7FFFFFFF;
      for (int k = i; k < j; k++) {
        int d = rec[k].grams - med; if (d < 0) d = -d;
        if (d < bd) { bd = d; best = k; }
      }
      out[m] = rec[best]; out[m].grams = med; m++;
      removed += cnt - 1;
    }
    i = j;
  }
  if (removed) { memcpy(rec, out, (size_t)m * sizeof(WRec)); *n = m; }
  free(out);
  return removed;
}
