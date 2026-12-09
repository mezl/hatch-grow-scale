// Host unit test for cloudq.h — the queue that holds weigh-ins while the cloud
// is unreachable. Compiles the REAL functions, not a copy.
//
// What this is guarding: every record in this queue is replayed into the baby's
// permanent Hatch chart with nobody looking at it. A bug here either loses a
// weigh-in or invents one.
#include <stdio.h>
#include <string.h>
#include "cloudq.h"

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("  FAIL: "); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

static void test_fifo_order(void) {
  CQRec q[CQ_MAX]; int n = 0;
  CHECK(cq_push(q, &n, CQ_MAX, 1700000100u, 4200) == 1, "first push");
  CHECK(cq_push(q, &n, CQ_MAX, 1700000200u, 4250) == 1, "second push");
  CHECK(cq_push(q, &n, CQ_MAX, 1700000300u, 4300) == 1, "third push");
  CHECK(n == 3, "n==3, got %d", n);
  // Oldest first: replay must hand Hatch the weigh-ins in the order they
  // happened, or the chart grows backwards.
  CHECK(q[0].grams == 4200 && q[2].grams == 4300, "oldest first");
  cq_drop_front(q, &n);
  CHECK(n == 2 && q[0].grams == 4250, "drop_front takes the oldest");
  cq_drop_front(q, &n); cq_drop_front(q, &n);
  CHECK(n == 0, "drains to empty");
  cq_drop_front(q, &n);                      // must not underflow
  CHECK(n == 0, "drop_front on empty is a no-op");
}

static void test_dedupe(void) {
  CQRec q[CQ_MAX]; int n = 0;
  cq_push(q, &n, CQ_MAX, 1700000100u, 4200);
  // A retry path that re-enqueues the same record must not double the baby's
  // weigh-in. Same second AND same gram is the same measurement.
  CHECK(cq_push(q, &n, CQ_MAX, 1700000100u, 4200) == 0, "exact duplicate ignored");
  CHECK(n == 1, "duplicate did not grow the queue, n=%d", n);
  CHECK(cq_push(q, &n, CQ_MAX, 1700000100u, 4201) == 1, "same second, different gram is a real record");
  CHECK(cq_push(q, &n, CQ_MAX, 1700000101u, 4200) == 1, "same gram, different second is a real record");
  CHECK(n == 3, "n==3, got %d", n);
  // Unclocked records are indistinguishable, so they must NOT be merged:
  // two weigh-ins before NTP are still two weigh-ins.
  int m = 0; CQRec p[CQ_MAX];
  CHECK(cq_push(p, &m, CQ_MAX, 0, 4200) == 1, "first unclocked");
  CHECK(cq_push(p, &m, CQ_MAX, 0, 4200) == 1, "second unclocked is kept, not merged");
  CHECK(m == 2, "both unclocked records survive, m=%d", m);
}

static void test_full_ring(void) {
  CQRec q[CQ_MAX]; int n = 0;
  for (int i = 0; i < CQ_MAX; i++) cq_push(q, &n, CQ_MAX, 1700000000u + (uint32_t)i, 4000 + i);
  CHECK(n == CQ_MAX, "ring filled, n=%d", n);
  CHECK(cq_push(q, &n, CQ_MAX, 1700009999u, 5000) == -1, "push on a full ring reports the eviction");
  CHECK(n == CQ_MAX, "still full after eviction, n=%d", n);
  CHECK(q[0].grams == 4001, "the OLDEST was evicted, q[0]=%d", q[0].grams);
  CHECK(q[CQ_MAX - 1].grams == 5000, "the newest is at the back");
}

static void test_key_is_stable(void) {
  char a[32], b[32], c[32];
  cq_key(1700000100u, 4200, a, sizeof(a));
  cq_key(1700000100u, 4200, b, sizeof(b));
  // The whole reason the key is derived instead of random: a retry of a POST
  // that actually landed must carry the SAME key, or it becomes a second
  // weigh-in in the chart.
  CHECK(strcmp(a, b) == 0, "same record -> same key (%s vs %s)", a, b);
  cq_key(1700000101u, 4200, c, sizeof(c));
  CHECK(strcmp(a, c) != 0, "different record -> different key");
  CHECK(strncmp(a, "ESP-", 4) == 0, "keeps the ESP- prefix the server has always seen: %s", a);
  CHECK(strlen(a) == 20, "key length 20, got %zu (%s)", strlen(a), a);
}

static void test_sanitize(void) {
  CQRec q[CQ_MAX]; int n = 4;
  q[0].ts = 1700000100u; q[0].grams = 4200;        // good
  q[1].ts = 1700000200u; q[1].grams = 0;           // 0 g is not a baby
  q[2].ts = 5u;          q[2].grams = 4300;        // pre-NTP junk timestamp
  q[3].ts = 0;           q[3].grams = 4400;        // unclocked but plausible: keep
  CHECK(cq_sanitize(q, &n, CQ_MAX) == 2, "two bad rows dropped");
  CHECK(n == 2, "two rows left, got %d", n);
  CHECK(q[0].grams == 4200 && q[1].grams == 4400, "order preserved, good rows kept");

  int bad = -3;                                     // a half-written NVS length
  CHECK(cq_sanitize(q, &bad, CQ_MAX) == 0, "nonsense length drops everything quietly");
  CHECK(bad == 0, "nonsense length zeroed, got %d", bad);

  int big = CQ_MAX + 9;
  CHECK(cq_sanitize(q, &big, CQ_MAX) == 0 && big == 0, "over-long length zeroed");

  int heavy = 1; q[0].ts = 1700000100u; q[0].grams = 60001;
  CHECK(cq_sanitize(q, &heavy, CQ_MAX) == 1 && heavy == 0, "60 kg is not a baby");
}

int main(void) {
  test_fifo_order();
  test_dedupe();
  test_full_ring();
  test_key_is_stable();
  test_sanitize();
  if (fails) { printf("cloudq: %d check(s) FAILED\n", fails); return 1; }
  printf("cloudq: all checks passed\n");
  return 0;
}
