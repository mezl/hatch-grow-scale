#include "babyband.h"

// Median daily gain by age, tracking the WHO weight-for-age medians. The first
// fortnight is flat: newborns shed up to ~10% and are only back to birth weight
// somewhere around day 10-14, so crediting them growth over that window would
// push the floor above a perfectly healthy baby.
struct Seg { double untilDay, gPerDay; };
static const Seg SEGS[] = {
  {  90.0, 30.0 },      // 0-3 months
  { 180.0, 20.0 },      // 3-6
  { 365.0, 11.0 },      // 6-12
  { 1e9,    6.0 },      // beyond a year
};
static const double REGAIN_DAYS = 14.0;

double babyGainRate(double ageDays) {
  if (ageDays < REGAIN_DAYS) return 0.0;
  for (unsigned i = 0; i < sizeof(SEGS) / sizeof(SEGS[0]); i++)
    if (ageDays < SEGS[i].untilDay) return SEGS[i].gPerDay;
  return SEGS[sizeof(SEGS) / sizeof(SEGS[0]) - 1].gPerDay;
}

double babyExpected(int birthG, double ageDays) {
  if (ageDays < REGAIN_DAYS) return birthG;
  double gained = 0.0, from = REGAIN_DAYS;
  for (unsigned i = 0; i < sizeof(SEGS) / sizeof(SEGS[0]); i++) {
    double to = ageDays < SEGS[i].untilDay ? ageDays : SEGS[i].untilDay;
    if (to > from) gained += (to - from) * SEGS[i].gPerDay;
    from = SEGS[i].untilDay;
    if (ageDays <= SEGS[i].untilDay) break;
  }
  return birthG + gained;
}

BabyBand babyBand(int birthG, double ageDays, int anchorG, double anchorAgeDays) {
  BabyBand b = {0, 0};
  if (birthG <= 0) return b;                 // not configured -> no band
  if (ageDays < 0) ageDays = 0;

  // --- envelope ---
  // Tight while the baby is still near a known birth weight, widening over the
  // first couple of months as real percentile spread opens up. The wide end has
  // to cover a baby tracking anywhere from about the 3rd to the 97th centile,
  // because this is the only check running when no recent weigh-in exists.
  // A real baby tracks its own percentile, which is rarely the one a birth weight
  // alone predicts. When we have a recent weigh-in, use it to re-centre the whole
  // curve on the baby we actually have — otherwise the envelope slowly clips the
  // top off a baby who is simply growing faster than the median, and starts
  // calling honest weigh-ins "too heavy".
  double scale = 1.0;
  const bool anchorUsable = anchorG > 0 && anchorAgeDays >= 0 &&
                            ageDays - anchorAgeDays >= 0 &&
                            ageDays - anchorAgeDays <= BB_ANCHOR_MAX_DAYS;
  if (anchorUsable) {
    const double eAnchor = babyExpected(birthG, anchorAgeDays);
    if (eAnchor > 0) {
      scale = anchorG / eAnchor;
      if (scale < 0.6) scale = 0.6;          // a wild anchor must not wreck the model
      if (scale > 1.6) scale = 1.6;
    }
  }

  double t = (ageDays - 21.0) / 60.0;
  if (t < 0) t = 0;
  if (t > 1) t = 1;
  // Birth weight is known exactly, so day zero is tight; the spread then opens
  // up because a real baby drifts across percentiles. Calibrated to hold any
  // trajectory growing at 0.6x to 1.5x the median rate, which is wider than the
  // WHO P3..P97 spread for a baby starting from this birth weight.
  const double loF = 0.85 - 0.15 * t;        // 0.85 -> 0.70
  const double hiF = 1.15 + 0.25 * t;        // 1.15 -> 1.40
  const double e = scale * babyExpected(birthG, ageDays);
  double lo = loF * e, hi = hiF * e;

  // --- anchor ---
  // The last weigh-in we trusted, aged forward by what the baby could have done
  // since. Gains are capped generously (1.6x the median rate); losses are allowed
  // more slowly, since a baby that is really losing weight is a medical matter
  // and the band should not quietly normalise it.
  if (anchorUsable) {
    {
      const double elapsed = ageDays - anchorAgeDays;
      const double rate = scale * babyGainRate(ageDays);
      const double aLo = anchorG - BB_ANCHOR_SLACK_G - 0.8 * rate * elapsed;
      const double aHi = anchorG + BB_ANCHOR_SLACK_G + 1.6 * rate * elapsed;
      double iLo = aLo > lo ? aLo : lo;
      double iHi = aHi < hi ? aHi : hi;
      if (iHi - iLo < 200.0) {
        // The two disagree — this baby is not tracking the model's idea of its
        // growth. The anchor is a measurement and the envelope is a guess, so the
        // measurement wins; otherwise a chunky (or petite) baby would slowly
        // squeeze the band to nothing and lose the check altogether.
        lo = aLo; hi = aHi;
      } else {
        lo = iLo; hi = iHi;
      }
    }
  }

  if (hi - lo < 200.0) return b;             // degenerate -> rather no band than a wrong one
  b.lo = (int)lo; b.hi = (int)hi;
  return b;
}
