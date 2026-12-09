// What this baby can plausibly weigh today.
//
// The estimator in dynweigh.* can average motion away, but it cannot tell a baby
// from a baby-plus-forearm: a resting arm is steady, self-consistent and reads
// "settled +/-1 g" on a number that is a kilo wrong. Birth weight and age are the
// outside information that settles it — and that information has to keep up as
// the baby grows, or the check quietly turns into either a nuisance or a no-op.
//
// A linear "+N g/day" envelope does exactly that: it looks fine for a newborn and
// silently destroys itself later. At 60 g/day the upper bound reaches 25 kg by
// the first birthday (catching nothing), and a 15 g/day lower bound passes 13 kg
// by the second (rejecting every real weigh-in). Infant growth decelerates hard —
// roughly 30 g/day in the first months, 6 by age two — so the model has to as
// well. Rates below track the WHO weight-for-age medians.
//
// Two sources, intersected:
//   * the ENVELOPE, from birth weight + age. Always available, deliberately wide;
//     it is what catches gross contamination when there is no recent weigh-in.
//   * the ANCHOR, the last trusted weigh-in plus whatever the baby could have
//     gained or lost since. Far tighter, and it grows with the baby for free —
//     every good weigh-in re-anchors it, so percentile drift takes care of itself.
//
// Free of Arduino deps; firmware/test/babyband_test.cpp checks it against WHO
// weight-for-age percentiles from birth to two years.
#pragma once

struct BabyBand {
  int lo, hi;                 // grams; lo >= hi means "no usable band"
};

// Expected weight in grams at `ageDays`, for a baby born at `birthG`.
// Newborns lose then regain, so this holds flat at birth weight for two weeks.
double babyExpected(int birthG, double ageDays);

// Largest sensible gain in g/day at this age (used to age an anchor forward).
double babyGainRate(double ageDays);

// The plausible band. Pass anchorG <= 0 (or a stale/implausible anchor) to get
// the envelope alone.
BabyBand babyBand(int birthG, double ageDays, int anchorG, double anchorAgeDays);

// Tunables.
#define BB_ANCHOR_SLACK_G   300   // diaper, clothes, scale-to-scale variation
#define BB_ANCHOR_MAX_DAYS   45   // older than this and the anchor is not evidence
