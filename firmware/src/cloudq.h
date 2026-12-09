// Pending-cloud queue for recorded weigh-ins.
//
// Lives in its own header, compiled into BOTH the firmware and a host test
// (firmware/sim/test_cloudq.c), because it is the only thing standing between a
// weigh-in and oblivion while the radio is down. The LVGL simulator cannot
// reach it — it does not link app8.cpp — so a golden image says nothing here.
//
// Why it exists. recordNow() used to hand the cloud a single volatile slot:
//
//     g_cloudGrams = grams; g_cloudPending = true;
//
// cloudTask took that one number, tried hatchWeightCreate() ONCE, and on failure
// wrote CLOUD_FAIL and forgot it. A weigh-in taken while WiFi was down never
// reached Hatch, and a reboot took it with it. On a panel whose link drops for
// minutes at a time that is not an edge case, it is Tuesday.
//
// Pure: no clock, no NVS, no HTTP. The caller supplies the timestamp and does
// the persisting, so the replay order and the idempotency key can be tested on
// a host without a radio.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>

// 32 records is four times the most weigh-ins a day has ever held, so the ring
// only starts shedding after about a week with no cloud at all.
#define CQ_MAX 32

// One weigh-in waiting for the cloud. ts is epoch seconds of the MEASUREMENT,
// never of the replay — the whole point is that Hatch records when the baby was
// weighed, not when the radio came back. ts == 0 means the clock was not set
// yet (a cold boot with no NTP); the caller decides what to do about that.
typedef struct { uint32_t ts; int32_t grams; } CQRec;

// The server-side idempotency key, derived from the record rather than random.
//
// hatchWeightCreate() used to build this from esp_random(), which is correct for
// a one-shot create and wrong for a retry: if the POST actually landed and only
// the response was lost, a random key makes the retry a SECOND weigh-in in the
// baby's chart. Deriving it from (ts, grams) means every retry of the same
// record carries the same key, and the server can collapse them.
static inline void cq_key(uint32_t ts, int32_t grams, char *out, size_t n) {
  snprintf(out, n, "ESP-%08lX%08lX", (unsigned long)ts, (unsigned long)(uint32_t)grams);
}

// Append a record. Returns 1 pushed, 0 ignored as a duplicate, -1 pushed after
// evicting the oldest because the ring was full.
//
// Duplicates are dropped only when the clock was set: two weigh-ins cannot share
// a second AND a gram, but two unclocked ones (ts == 0) are genuinely
// indistinguishable, and silently merging them would lose a real weigh-in.
static inline int cq_push(CQRec *q, int *n, int cap, uint32_t ts, int32_t grams) {
  if (cap <= 0) return 0;
  if (ts) {
    for (int i = 0; i < *n; i++)
      if (q[i].ts == ts && q[i].grams == grams) return 0;
  }
  int evicted = 0;
  if (*n >= cap) {                    // shed the oldest: newer weights matter more
    memmove(q, q + 1, (size_t)(cap - 1) * sizeof(CQRec));
    *n = cap - 1;
    evicted = 1;
  }
  q[*n].ts = ts; q[*n].grams = grams; (*n)++;
  return evicted ? -1 : 1;
}

// Remove the oldest record, which is the one the caller just synced.
static inline void cq_drop_front(CQRec *q, int *n) {
  if (*n <= 0) return;
  memmove(q, q + 1, (size_t)(*n - 1) * sizeof(CQRec));
  (*n)--;
}

// Throw out anything that cannot be a weigh-in, after loading from NVS.
//
// This queue is replayed into the baby's permanent chart without anyone looking
// at it, so a corrupt or half-written blob must not become a 2 kg error in the
// growth record. Returns the number of rows dropped. Order is preserved.
static inline int cq_sanitize(CQRec *q, int *n, int cap) {
  if (*n < 0 || *n > cap) { *n = 0; return 0; }     // length itself is nonsense
  int m = 0, dropped = 0;
  for (int i = 0; i < *n; i++) {
    // A newborn is not 0 g and not 60 kg. Timestamps are either unset or after
    // 2023-11-14 (the same floor nowStrLocal() uses to mean "NTP has synced").
    const int ok = q[i].grams > 0 && q[i].grams <= 60000 &&
                   (q[i].ts == 0 || q[i].ts >= 1700000000u);
    if (ok) q[m++] = q[i]; else dropped++;
  }
  *n = m;
  return dropped;
}
