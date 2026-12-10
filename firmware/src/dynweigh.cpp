#include "dynweigh.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

// ---- small helpers -------------------------------------------------------
static int cmp_d(const void *a, const void *b) {
  double x = *(const double *)a, y = *(const double *)b;
  return x < y ? -1 : x > y ? 1 : 0;
}
static double median_of(double *v, int n) {          // sorts v in place
  if (n <= 0) return 0.0;
  qsort(v, n, sizeof(double), cmp_d);
  return (n & 1) ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}

void DynWeigh::reset() {
  head_ = 0; n_ = 0; lastEval_ = 0;
  winMs_ = DW_WIN_CALM_MS; subMs_ = DW_SUB_CALM_MS;
  memset(&r_, 0, sizeof(r_));
}

const char *DynWeigh::motionWord(uint8_t m) {
  switch (m) {
    case DW_CALM:    return "calm";
    case DW_WRIGGLE: return "wriggling";
    case DW_ACTIVE:  return "active";
    default:         return "kicking";
  }
}

int DynWeigh::classify(double g) const {
  if (g < DW_PRESENCE_G) return DW_EMPTY;
  if (loG_ >= hiG_)      return DW_OK;          // no band configured -> never reject
  if (g < loG_)          return DW_TOO_LIGHT;
  if (g > hiG_)          return DW_TOO_HEAVY;
  return DW_OK;
}

void DynWeigh::push(uint32_t t_ms, int grams) {
  // A clock that went backwards (millis() wrap, or a replayed log) invalidates
  // every time span we hold — start over rather than compute nonsense.
  if (n_ && t_ms < buf_[at(n_ - 1)].t) { reset(); }

  if (n_ == DW_CAP) { head_ = (head_ + 1) % DW_CAP; n_--; }   // drop oldest
  int idx = (head_ + n_) % DW_CAP;
  buf_[idx].t = t_ms; buf_[idx].g = grams; n_++;

  // Keep only the adaptive window; it grows while the baby is busy.
  while (n_ > 2 && t_ms - buf_[head_].t > winMs_) { head_ = (head_ + 1) % DW_CAP; n_--; }

  if (t_ms - lastEval_ >= DW_EVAL_MS || lastEval_ == 0) { lastEval_ = t_ms; evaluate(t_ms); }
}

// Index of the first sample of the current load segment: everything after the
// most recent data gap or genuine step in load. Kicks must NOT cut the window
// (their impulse is what averages out), so a step only counts when the new level
// is still there DW_STEP_HOLD_MS later.
int DynWeigh::segmentStart(uint32_t now, double *thrOut, uint32_t *holdMsOut) const {
  int start = 0;
  for (int i = n_ - 1; i > 0; i--) {                      // newest gap wins
    if (buf_[at(i)].t - buf_[at(i - 1)].t > DW_GAP_MS) { start = i; break; }
  }

  // Bucket the candidate span so the step scan is independent of sample rate.
  // The comparison blocks grow with the motion (they track the sub-window length,
  // which is already motion-adaptive): under a thrashing baby a 1 s block mean is
  // itself so noisy that pairs of them disagree by hundreds of grams, and every
  // such disagreement used to restart the averaging window. Wider blocks average
  // that away, so the window actually gets to grow to its cap — which is where
  // the accuracy comes from. It costs a slower reaction to a genuine step.
  int NB = (int)(subMs_ / 2 / DW_BUCKET_MS);
  if (NB < 4) NB = 4;
  const int HOLDB = NB;
  *thrOut = DW_STEP_G;
  *holdMsOut = (uint32_t)HOLDB * DW_BUCKET_MS;
  const int MAXB = DW_WIN_MAX_MS / DW_BUCKET_MS + 4;
  // These scratch arrays are ~2.5 KB together. On the stack they would eat a
  // third of the Arduino loop task's 8 KB — which this runs on, alongside LVGL
  // rendering. DynWeigh is owned by that one task (see dynweigh.h), so file
  // statics are safe and keep the frame small.
  static double sum[MAXB]; static int cnt[MAXB];
  uint32_t t0 = buf_[at(start)].t;
  int nb = (int)((now - t0) / DW_BUCKET_MS) + 1;
  if (nb > MAXB) nb = MAXB;
  if (nb < NB + HOLDB) return start;                      // too little to judge
  for (int b = 0; b < nb; b++) { sum[b] = 0; cnt[b] = 0; }
  for (int i = start; i < n_; i++) {
    int b = (int)((buf_[at(i)].t - t0) / DW_BUCKET_MS);
    if (b >= 0 && b < nb) { sum[b] += buf_[at(i)].g; cnt[b]++; }
  }
  // mean over a bucket range; false if the range holds no samples at all
  auto blockMean = [&](int a, int b, double *out) -> bool {
    double s = 0; int c = 0;
    for (int k = a; k < b; k++) { s += sum[k]; c += cnt[k]; }
    if (!c) return false;
    *out = s / c; return true;
  };

  // A fixed 250 g threshold is meaningless under a baby who swings the reading
  // by a kilo: every kick would look like a step and chop the window to pieces
  // (which is exactly what wrecks the estimate when it is needed most). So scale
  // the threshold by how far adjacent blocks normally wander for THIS baby — a
  // real step still stands far above that, and it barely shifts the median.
  static double diffs[MAXB];
  int nd = 0;
  for (int k = NB; k + NB <= nb; k++) {
    double a0, b0;
    if (blockMean(k - NB, k, &a0) && blockMean(k, k + NB, &b0)) diffs[nd++] = fabs(b0 - a0);
  }
  double thr = DW_STEP_G;
  if (nd >= 3) {
    double wobble = median_of(diffs, nd);                 // typical block-to-block swing
    if (5.0 * wobble > thr) thr = 5.0 * wobble;
  }
  *thrOut = thr;

  int cut = -1;                                           // bucket index of the newest boundary
  for (int k = nb - HOLDB; k >= NB; k--) {                // newest step first
    double before, after, rest;                           // rest = did the new level stick?
    if (!blockMean(k - NB, k, &before) || !blockMean(k, k + HOLDB, &after) ||
        !blockMean(k, nb, &rest)) continue;
    if (fabs(after - before) > thr && fabs(rest - before) > thr / 2.0) { cut = k; break; }
  }

  // A boundary the relative test above can never find. Under heavy kicking `thr`
  // grows to a kilo or more (it has to, or every kick would cut the window), so a
  // forearm landing on the pad slips through and quietly poisons the average —
  // which is exactly how a real 7-minute weigh-in failed to converge. The band
  // catches it from the other side: a level outside what the baby could possibly
  // weigh is not motion, whatever its size relative to the wobble. Classified
  // over 2*NB buckets so a single kick peak cannot trip it.
  if (loG_ < hiG_) {
    const int CB = 2 * NB;
    int clsNow = -1;
    for (int k = nb - CB; k >= 0; k--) {
      double m;
      if (!blockMean(k, k + CB, &m)) continue;
      int cl = classify(m);
      if (clsNow < 0) { clsNow = cl; continue; }
      if (cl != clsNow) { if (k + CB > cut) cut = k + CB; break; }
    }
  }

  if (cut >= 0) {
    uint32_t tk = t0 + (uint32_t)cut * DW_BUCKET_MS;      // first sample at/after the boundary
    for (int i = start; i < n_; i++) if (buf_[at(i)].t >= tk) return i;
  }
  return start;
}

// Hann-weighted mean of the samples in [t0, t0+len]. `from` is a hint index at
// or before the first sample in range. False when the window is too thinly
// sampled to mean anything.
bool DynWeigh::taperedMean(int from, uint32_t t0, uint32_t len, double *out) const {
  if (!len) return false;
  const double TWO_PI = 6.283185307179586;
  double sw = 0, swg = 0; int c = 0;
  if (from < 0) from = 0;
  for (int i = from; i < n_; i++) {
    uint32_t t = buf_[at(i)].t;
    if (t < t0) continue;
    if (t > t0 + len) break;
    double w = 0.5 * (1.0 - cos(TWO_PI * (double)(t - t0) / (double)len));
    sw += w; swg += w * buf_[at(i)].g; c++;
  }
  if (c < 4 || sw <= 1e-9) return false;
  *out = swg / sw;
  return true;
}

void DynWeigh::evaluate(uint32_t now) {
  DwResult r; memset(&r, 0, sizeof(r));
  if (n_ < 8) { r_ = r; return; }

  double stepThr; uint32_t holdMs;
  const int seg = segmentStart(now, &stepThr, &holdMs);
  const uint32_t segT0 = buf_[at(seg)].t;
  const uint32_t span  = now - segT0;
  const int segN = n_ - seg;
  if (span < DW_MIN_SEG_MS || segN < 8) { r_ = r; return; }

  // --- sub-window means (each one is an unbiased estimate of W on its own) ---
  // Each window is Hann-tapered rather than flat. A flat average over [0,T]
  // leaves the term (W/g)*(v(T)-v(0))/T — whatever vertical speed the baby
  // happened to have at the two edges. Taper the weights smoothly to zero and
  // two integrations by parts turn that into (W/g)*integral(w''*x), i.e. it
  // depends on CoM *displacement* over T^2 instead of velocity over T. One whole
  // order of T better, which is what makes a thrashing baby measurable at all.
  uint32_t sub = subMs_;
  if (sub > span) sub = span;                 // short segment: one window over all of it
  const uint32_t step = sub / 4 ? sub / 4 : 1;
  static double means[40];                    // static: see segmentStart() on stack budget
  int nm = 0;
  int lo = seg;                               // two pointers, both monotonic
  for (uint32_t s = segT0; s + sub <= now && nm < 40; s += step) {
    while (lo < n_ && buf_[at(lo)].t < s) lo++;
    double m;
    if (taperedMean(lo, s, sub, &m)) means[nm++] = m;
  }
  if (nm == 0) {                              // span >= MIN_SEG but < one sub-window
    double m;
    if (!taperedMean(seg, segT0, span, &m)) { r_ = r; return; }
    means[nm++] = m;
  }

  // --- the robust candidate: median of those means ---
  static double sorted[40];
  memcpy(sorted, means, sizeof(double) * nm);
  const double med = median_of(sorted, nm);

  // --- disagreement between windows -> robust sigma ---
  double spread = 0.0;
  if (nm >= 3) {
    static double dev[40];
    for (int i = 0; i < nm; i++) dev[i] = fabs(means[i] - med);
    spread = 1.4826 * median_of(dev, nm);     // MAD, scaled to a sigma
  }

  // --- error of the final number ---
  // Overlapping windows are correlated, so credit only the independent ones.
  const double kEff = (double)span / (double)sub;

  // --- the efficient candidate: one tapered mean over the whole segment ---
  // The residual falls as 1/T^2, so the full span beats the median of short
  // windows badly. Prefer it — but only while the median agrees, because a
  // single long window has no defence against a contaminated segment (an
  // undetected step, one huge outlier).
  const int cf = n_ - seg;
  double full;
  if (!taperedMean(seg, segT0, span, &full)) full = med;

  double conf;
  if (nm >= 3) conf = spread / sqrt(kEff > 1.0 ? kEff : 1.0);
  else {
    // Only one window: fall back to the motion itself, de-rated by the number of
    // independent motion cycles in it (~0.5 s of correlation per cycle).
    double nInd = (double)span / 500.0;
    double ss0 = 0; for (int i = seg; i < n_; i++) { double d = buf_[at(i)].g - med; ss0 += d * d; }
    conf = sqrt(ss0 / cf) / sqrt(nInd > 1.0 ? nInd : 1.0);
  }
  if (conf < 1.0) conf = 1.0;

  double guard = 3.0 * conf; if (guard < 15.0) guard = 15.0;
  const double est = (nm >= 3 && fabs(full - med) <= guard) ? full : med;

  // --- has the load changed in the tail the step detector cannot see yet? ---
  // A new level is only confirmed as a step once it has held for holdMs, and
  // both candidates above are Hann-tapered, so they weight the newest samples
  // toward zero. Between the two, for up to ~2 s after a load change under an
  // active baby, the estimate is still the OLD level, the sub-windows agree
  // with each other, and conf reads 1 g. (Found by plotting a hand lifted off
  // the pad: "settled, 4098 g +/-1 g" with 3400 g on it, in 99 of 100 runs.)
  // So hold the claim back on the detector's own test, applied early: a flat
  // mean of that unconfirmed tail more than half a step away from the estimate.
  // A fresh step is diluted in a long tail, so try shorter ones too; a mean over
  // L ms is noisier by ~sqrt(holdMs/L), and the bar rises with it. Not below
  // 1 s: kicks are correlated over ~0.5 s, so shorter means are noisier than
  // sqrt predicts and trip on the kicks themselves. Measured (firmware/test,
  // 200 babies): a wrong "settled" now lasts at most 1.0 s after a load change,
  // was 5.0 s; the share of time a full kicking fit reads settled goes from
  // 90.6% to 86.1%; calmer babies are unaffected.
  bool tailMoved = false;
  for (uint32_t L = holdMs; !tailMoved && L >= 1000; L /= 2) {
    const uint32_t from = now > L ? now - L : 0;
    double s = 0; int c = 0;
    for (int i = n_ - 1; i >= seg && buf_[at(i)].t >= from; i--) { s += buf_[at(i)].g; c++; }
    if (c >= 3) tailMoved = fabs(s / c - est) > stepThr / 2.0 * sqrt((double)holdMs / L);
  }

  // --- how hard the baby is working, as RMS about the estimate ---
  double ss = 0; int c = 0;
  for (int i = seg; i < n_; i++) { double d = buf_[at(i)].g - est; ss += d * d; c++; }
  const double rms = c ? sqrt(ss / c) : 0.0;

  r.valid     = true;
  r.grams     = (int)lround(est);
  r.conf_g    = (int)lround(conf);
  r.spread_g  = (int)lround(nm >= 3 ? spread : rms);
  r.motion_g  = (int)lround(rms);
  r.motion    = rms < 15 ? DW_CALM : rms < 60 ? DW_WRIGGLE : rms < 200 ? DW_ACTIVE : DW_WILD;
  r.window_ms = (uint16_t)(span > 65535 ? 65535 : span);
  r.subs      = (uint8_t)(nm > 255 ? 255 : nm);
  r.reason    = (uint8_t)classify(est);
  r.plausible = (r.reason == DW_OK);
  // A steady forearm is self-consistent, so conf alone would happily call it
  // settled. It is only a usable baby weight if it is also a possible one.
  r.ready     = nm >= DW_MIN_SUBS && conf <= DW_TOL_G && r.plausible && !tailMoved;
  r_ = r;

  // Adapt for the next round: a busy baby needs longer windows, a still one
  // should not be made to wait 20 s for a number it already has.
  if (r.motion == DW_WILD)        { winMs_ = DW_WIN_WILD_MS;  subMs_ = DW_SUB_BUSY_MS; }
  else if (r.motion == DW_ACTIVE) { winMs_ = DW_WIN_BUSY_MS;  subMs_ = DW_SUB_BUSY_MS; }
  else if (r.motion == DW_WRIGGLE){ winMs_ = 10000;           subMs_ = 2500; }
  else                            { winMs_ = DW_WIN_CALM_MS;  subMs_ = DW_SUB_CALM_MS; }
}
