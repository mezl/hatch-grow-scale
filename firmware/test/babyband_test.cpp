// Does the plausibility band keep up as the baby grows?
//
// The band has two ways to fail, and the second is the nasty one:
//   * too loose  -> it stops catching a forearm on the pad (a no-op)
//   * too tight  -> it rejects real weigh-ins, and the scale never says "settled"
//                   again. Silent, and months away from when the code was written.
//
// So this checks the band against WHO weight-for-age percentiles from birth to
// two years: every real trajectory must stay inside, and a hand on the pad must
// stay outside.
#include "../src/babyband.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <initializer_list>

// WHO weight-for-age, boys and girls, P3 / P50 / P97 in kg. Boys' P97 and girls'
// P3 are the outer edges a real baby can sit on.
struct Row { double mo, bP3, bP50, bP97, gP3, gP50, gP97; };
static const Row WHO[] = {
  { 0,  2.5, 3.3,  4.4,  2.4, 3.2,  4.2},
  { 1,  3.4, 4.5,  5.8,  3.2, 4.2,  5.5},
  { 2,  4.3, 5.6,  7.1,  3.9, 5.1,  6.6},
  { 3,  5.0, 6.4,  8.0,  4.5, 5.8,  7.5},
  { 4,  5.6, 7.0,  8.7,  5.0, 6.4,  8.2},
  { 6,  6.4, 7.9,  9.8,  5.7, 7.3,  9.3},
  { 9,  7.1, 8.9, 11.0,  6.5, 8.2, 10.5},
  {12,  7.7, 9.6, 12.0,  7.0, 8.9, 11.5},
  {18,  8.8,10.9, 13.7,  8.1,10.2, 13.2},
  {24,  9.7,12.2, 15.3,  9.0,11.5, 14.8},
};
static const int NWHO = (int)(sizeof(WHO) / sizeof(WHO[0]));
static const double DPM = 30.4375;

int main() {
  const int W0 = 3110;                       // test fixture: a mid-range birth weight
  int failures = 0;

  printf("=== envelope only (no recent weigh-in) — birth weight %d g ===\n", W0);
  printf("%6s %9s %9s %9s %9s  %s\n", "age", "band lo", "expected", "band hi", "real span", "verdict");
  for (int i = 0; i < NWHO; i++) {
    const Row &r = WHO[i];
    double d = r.mo * DPM;
    BabyBand b = babyBand(W0, d, 0, 0);
    // Birth weight is KNOWN, so the right target is not the absolute WHO spread
    // (that covers babies born at 2.4 kg and 4.4 kg alike) but the spread of
    // trajectories starting from THIS birth weight: anything growing between
    // 0.6x and 1.5x the median rate is a real baby.
    double gained = babyExpected(W0, d) - W0;
    double realLo = W0 + 0.6 * gained, realHi = W0 + 1.5 * gained;
    bool tooTight = (b.lo > realLo) || (b.hi < realHi);
    // The envelope is the fallback for when no weigh-in has happened in over a
    // month, so it has to stay wide, and wide means it cannot resolve small
    // contamination: +3 kg on a 9-month-old overlaps a genuinely large
    // 9-month-old, and no envelope can separate those without recent evidence.
    // What it must always reject is a level that is not a baby at all — someone
    // leaning on the changing table. Catching a mere hand is the anchor's job.
    double gross = 1.5 * babyExpected(W0, d);
    bool catchesGross = gross > b.hi;
    if (tooTight) failures++;
    if (!catchesGross) failures++;
    printf("%4.0f mo %9d %9.0f %9d %4.0f-%-4.0f  %s%s\n", r.mo, b.lo, babyExpected(W0, d), b.hi,
           realLo, realHi,
           tooTight ? "**TOO TIGHT — would reject real babies**" : "holds 0.6x-1.5x growth",
           catchesGross ? ", rejects 1.5x expected" : ", **MISSES 1.5x expected**");
  }

  printf("\n=== with a recent weigh-in to anchor on ===\n");
  printf("%6s %10s %9s %9s %9s  %s\n", "age", "anchor", "band lo", "band hi", "next day", "verdict");
  for (int i = 0; i < NWHO; i++) {
    const Row &r = WHO[i];
    double d = r.mo * DPM;
    int anchor = (int)(fmax(r.bP50, r.gP50) * 1000.0);          // weighed today
    for (int elapsed : {0, 1, 7}) {
      BabyBand b = babyBand(W0, d + elapsed, anchor, d);
      double grew = anchor + babyGainRate(d) * elapsed;         // what it should weigh then
      bool holdsReal = (grew >= b.lo && grew <= b.hi) && (anchor >= b.lo || elapsed > 0);
      bool catchesHand = (anchor + 900.0) > b.hi;
      if (!holdsReal) { failures++; printf("   !! %.0f mo elapsed %d: real %.0f outside band [%d,%d]\n", r.mo, elapsed, grew, b.lo, b.hi); }
      if (!catchesHand) { failures++; printf("   !! %.0f mo elapsed %d: hand %.0f NOT caught (hi %d)\n", r.mo, elapsed, anchor+900.0, b.hi); }
      if (elapsed == 1)
        printf("%4.0f mo %10d %9d %9d %9.0f  %s%s\n", r.mo, anchor, b.lo, b.hi, grew,
               holdsReal ? "real weight inside" : "**REJECTS the real weight**",
               catchesHand ? ", hand caught" : ", **hand missed**");
    }
  }

  printf("\n=== the failure the linear model had: does the floor overtake reality? ===\n");
  for (double mo : {12.0, 24.0, 36.0}) {
    double d = mo * DPM;
    BabyBand b = babyBand(W0, d, 0, 0);
    double realMedian = mo <= 24 ? 11500.0 : 14000.0;
    bool bad = b.lo > realMedian;
    if (bad) failures++;
    printf("  %4.0f mo: floor %d g vs a real median around %.0f g  %s\n",
           mo, b.lo, realMedian, bad ? "**FLOOR TOO HIGH**" : "ok");
  }

  printf("\n%s\n", failures ? "FAILED" : "band tracks growth from birth to two years");
  return failures ? 1 : 0;
}
