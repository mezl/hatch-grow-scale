// Regression suite for the motion-tolerant weight estimator (src/dynweigh.cpp).
//
// The load cell is simulated from first principles rather than from a recording,
// so the true weight is known exactly and the error can be asserted. The physics
// lives in babysim.h, shared with the sweep and the documentation figures.
//
// Build + run:  firmware/test/run.sh
#include "../src/dynweigh.h"
#include "babysim.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// One synthetic weigh-in.
struct Scene {
  const char *name;
  double W;                 // true baby weight, grams
  double dur_s;             // how long the pad is occupied
  double rate_hz;
  double noise_g;           // load-cell noise, 1 sigma
  double drift_g_per_s;     // slow thermal/creep drift
  double kick_hz;           // kicks per second
  double kick_A;            // typical CoM excursion, metres
  double kick_w;            // typical kick half-width, seconds
  double onset_s;           // baby placed on the pad at this time (0 = already on)
  double off_s;             // baby lifted off at this time (0 = never)
  double hand_g;            // extra load from a hand resting on the pad (0 = none)
  double hand_from, hand_to;
  double tol_g;             // allowed |estimate - W|
};

struct Outcome {
  bool   valid, ready, plausible;
  uint8_t reason;
  int    est, conf, motion_g, subs;
  uint8_t motion;
  int    instant;           // what the OLD code would have recorded
  bool   old_stable_ever;   // did the old +/-3 g / 1.2 s rule ever fire?
  double t_first_ready;     // when the estimator first said "ready", -1 = never
  // "ready" is a claim about the pad NOW. The longest it went on claiming it
  // with the estimate more than 20 g off the true load, counted from the last
  // genuine load change (0 = never wrong; 1e9 = wrong with no change to blame).
  double wrong_ready_lag;
};

// How long after a real load change "ready" may still describe the old load.
// A step the size of the kicks cannot be told from a kick instantly; past this,
// a wrong "settled" is a bug. (Before the tail check it reached 5 s.)
static const double READY_LAG_MAX_S = 1.0;

static Outcome run(const Scene &s, uint32_t seed, int bandLo = 0, int bandHi = 0) {
  srnd(seed);
  const std::vector<Bump> bumps = make_bumps(s.dur_s, s.kick_hz, s.kick_A, s.kick_w);

  DynWeigh dw;
  dw.setBand(bandLo, bandHi);
  Outcome o; memset(&o, 0, sizeof(o));
  o.t_first_ready = -1;
  const double steps[4] = {s.onset_s, s.off_s, s.hand_g ? s.hand_from : 0, s.hand_g ? s.hand_to : 0};

  // the old firmware's stability rule, replicated for comparison
  int    oldRef = 0; bool oldSeen = false; double oldSince = 0; bool oldStable = false;

  const double dt = 1.0 / s.rate_hz;
  int last = 0;
  for (double t = 0; t < s.dur_s; t += dt) {
    double load;
    if (t < s.onset_s) {
      load = 0;                                          // empty pad
    } else {
      load = s.W * (1.0 + accel_at(bumps, t) / G0);
    }
    if (s.off_s && t >= s.off_s) load = 0;                 // lifted off the pad
    if (s.hand_g && t >= s.hand_from && t < s.hand_to) load += s.hand_g;
    load += s.drift_g_per_s * t + s.noise_g * nrnd();

    int g = (int)lround(load);
    last = g;
    dw.push((uint32_t)lround(t * 1000.0), g);

    if (!oldSeen || abs(g - oldRef) > 3) { oldSeen = true; oldRef = g; oldSince = t; oldStable = false; }
    else if (!oldStable && t - oldSince > 1.2) { oldStable = true; o.old_stable_ever = true; }

    const DwResult &r = dw.result();
    if (r.ready && o.t_first_ready < 0 && t > s.onset_s) o.t_first_ready = t;
    if (r.ready) {
      double truth = (t < s.onset_s || (s.off_s && t >= s.off_s)) ? 0 : s.W;
      if (s.hand_g && t >= s.hand_from && t < s.hand_to) truth += s.hand_g;
      truth += s.drift_g_per_s * t;                      // creep really is on the cell
      if (fabs(r.grams - truth) > 20) {
        double since = 1e9;
        for (double st : steps) if (st > 0 && t >= st && t - st < since) since = t - st;
        if (since > o.wrong_ready_lag) o.wrong_ready_lag = since;
      }
    }
  }

  const DwResult &r = dw.result();
  o.valid = r.valid; o.ready = r.ready; o.est = r.grams; o.conf = r.conf_g;
  o.motion_g = r.motion_g; o.motion = r.motion; o.subs = r.subs;
  o.plausible = r.plausible; o.reason = r.reason;
  o.instant = last;
  return o;
}

int main() {
  Scene scenes[] = {
    // name                       W     dur  rate noise drift kickHz  A     w   onset off hand  from  to   tol
    {"asleep, barely breathing", 3200, 12,  20,  3.0,  0.3,  0.15, 0.002, 0.30, 0, 0,     0,    0,   0,   5},
    {"awake, squirming",         3200, 15,  20,  3.0,  0.3,  0.8,  0.008, 0.25, 0, 0,     0,    0,   0,  12},
    {"very active, kicking",     3200, 20,  20,  3.0,  0.3,  2.0,  0.020, 0.18, 0, 0,     0,    0,   0,  25},
    {"full thrashing fit",       3200, 30,  20,  3.0,  0.5,  4.0,  0.035, 0.15, 0, 0,     0,    0,   0,  40},
    {"placed on pad at t=3s",    3400, 20,  20,  3.0,  0.3,  1.5,  0.015, 0.20, 3.0, 0,   0,    0,   0,  25},
    {"hand on pad, then off",    3400, 24,  20,  3.0,  0.3,  1.5,  0.015, 0.20, 0, 0,     700,  4,   11, 25},
    {"slow BLE stream (10 Hz)",  3400, 20,  10,  3.0,  0.3,  2.0,  0.020, 0.18, 0, 0,     0,    0,   0,  30},
    {"fast BLE stream (50 Hz)",  3400, 20,  50,  3.0,  0.3,  2.0,  0.020, 0.18, 0, 0,     0,    0,   0,  25},
    {"newborn, 2.8 kg, active",  2844, 20,  20,  3.0,  0.3,  2.0,  0.020, 0.18, 0, 0,     0,    0,   0,  25},
    // Creep is a tare problem, not an estimator one: the answer tracks the mean
    // over the window, so a drift D shows up as roughly D*T/2 of lag. 1 g/s is
    // about the worst a warmed-up cell does between tares.
    {"load-cell creep (1 g/s)",  3400, 20,  20,  3.0,  1.0,  1.0,  0.010, 0.22, 0, 0,     0,    0,   0,  25},
    // A step as big as the kicks themselves, both ways: "ready" must let go of
    // the old load within READY_LAG_MAX_S, and the final answer is the baby.
    {"hand lifted mid-fit",      3200, 26,  20,  3.0,  0.5,  4.0,  0.035, 0.15, 0, 0,   900,    4,  14,  40},
  };
  const int N = (int)(sizeof(scenes) / sizeof(scenes[0]));
  const int SEEDS = 12;                                  // average over independent babies

  printf("%-28s %6s %8s %8s %7s %6s %6s %5s %s\n",
         "scenario", "true", "est(avg)", "worst err", "conf", "motion", "ready", "old?", "verdict");
  printf("%s\n", "--------------------------------------------------------------------------------------------------");

  int failures = 0;
  for (int i = 0; i < N; i++) {
    const Scene &s = scenes[i];
    double sumEst = 0, worst = 0, sumConf = 0, sumMotion = 0, sumReadyAt = 0;
    int readyCount = 0, oldStableCount = 0, worstInstant = 0;
    for (int k = 0; k < SEEDS; k++) {
      Outcome o = run(s, 1000 + 77 * k);
      if (!o.valid) { printf("%-28s  NO ESTIMATE\n", s.name); failures++; goto next; }
      sumEst += o.est; sumConf += o.conf; sumMotion += o.motion_g;
      double err = fabs(o.est - s.W);
      if (err > worst) worst = err;
      // The two promises the UI relies on: "ready" means the number is good, and
      // conf_g is never wishful thinking.
      if (o.ready && err > 4 * DW_TOL_G) {
        printf("  !! %s seed %d: ready but off by %.0f g\n", s.name, k, err); failures++;
      }
      if (err > 3 * o.conf + 10) {
        printf("  !! %s seed %d: err %.0f g vs claimed conf %d g\n", s.name, k, err, o.conf); failures++;
      }
      if (o.wrong_ready_lag > READY_LAG_MAX_S) {
        printf("  !! %s seed %d: said ready on a wrong weight %.2f s after the load changed\n",
               s.name, k, o.wrong_ready_lag); failures++;
      }
      if (abs(o.instant - (int)s.W) > abs(worstInstant)) worstInstant = o.instant - (int)s.W;
      if (o.ready) { readyCount++; }
      if (o.t_first_ready >= 0) sumReadyAt += o.t_first_ready;
      if (o.old_stable_ever) oldStableCount++;
    }
    {
      bool pass = worst <= s.tol_g;
      if (!pass) failures++;
      printf("%-28s %6.0f %8.0f %+8.0f %7.0f %6.0f %5d/%-2d %4d %s  (old snapshot err %+d g)\n",
             s.name, s.W, sumEst / SEEDS, worst, sumConf / SEEDS, sumMotion / SEEDS,
             readyCount, SEEDS, oldStableCount, pass ? "PASS" : "**FAIL**", worstInstant);
    }
    next:;
  }

  // --- a real weight change must NOT be averaged away ---
  {
    Scene a = {"swap to a heavier baby", 3400, 24, 20, 3.0, 0.3, 1.5, 0.015, 0.20, 0, 0,   0, 0, 0, 25};
    a.hand_g = 900; a.hand_from = 10; a.hand_to = 99;    // a persistent +900 g step at t=10 s
    Outcome o = run(a, 4242);
    double target = 3400 + 900;
    bool pass = fabs(o.est - target) <= 40;
    if (!pass) failures++;
    printf("%-28s %6.0f %8d %+8.0f %7d %6d %5s %4d %s\n", a.name, target, o.est,
           o.est - target, o.conf, o.motion_g, o.ready ? "yes" : "no", (int)o.old_stable_ever,
           pass ? "PASS" : "**FAIL**");
  }

  // --- baby lifted off mid-weigh: the old reading must not linger ---
  {
    Scene a = {"lifted off at t=12s", 3400, 20, 20, 3.0, 0.3, 1.5, 0.015, 0.20, 0, 12.0, 0, 0, 0, 25};
    Outcome o = run(a, 909);
    bool pass = abs(o.est) <= 40;
    if (!pass) failures++;
    printf("%-28s %6d %8d %+8d %7d %6d %5s %4d %s\n", a.name, 0, o.est, o.est, o.conf,
           o.motion_g, o.ready ? "yes" : "no", (int)o.old_stable_ever, pass ? "PASS" : "**FAIL**");
  }

  // --- a hand joins the pad DURING a kicking fit ---
  // The step is buried in motion far bigger than itself, so the detector can
  // legitimately miss it. What must never happen is a confident wrong number:
  // either the answer is right, or the estimator refuses to call itself ready.
  {
    Scene a = {"hand added mid-fit", 3200, 26, 20, 3.0, 0.5, 4.0, 0.035, 0.15, 0, 0, 900, 8, 99, 40};
    int bad = 0;
    for (int k = 0; k < 8; k++) {
      Outcome o = run(a, 5000 + 31 * k);
      bool near_true = abs(o.est - 3200) <= 60, near_both = abs(o.est - 4100) <= 60;
      if (o.ready && !near_true && !near_both) bad++;
    }
    if (bad) failures++;
    printf("%-28s %6s %8s %8s %7s %6s %5s %4s %s (%d/8 confidently wrong)\n",
           a.name, "-", "-", "-", "-", "-", "-", "-", bad ? "**FAIL**" : "PASS", bad);
  }

  // --- the real-world failure: a forearm lands mid-kicking-fit ------------
  // Replays a real failed weigh-in. A ~900 g hand joins a 3.2 kg baby who
  // is thrashing, so the relative step test cannot see it (thr is already ~1 kg)
  // and the average is quietly poisoned. The band is the only thing that knows a
  // baby of this age cannot weigh 4.1 kg.
  {
    const int LO = 2644, HI = 3986;             // band for a ~2-week-old at this birth weight
    const int N = 10;
    // (a) the hand never comes off. The dangerous case, precisely because the
    //     contaminated level is perfectly steady and so looks beautifully settled.
    Scene stay = {"forearm stays on pad", 3200, 30, 20, 3.0, 0.5, 4.0, 0.035, 0.15, 0, 0, 900, 6, 99, 0};
    int offWrong = 0, onWrong = 0, onFlagged = 0;
    for (int k = 0; k < N; k++) {
      Outcome off = run(stay, 8000 + 37 * k);
      Outcome on  = run(stay, 8000 + 37 * k, LO, HI);
      if (off.ready && abs(off.est - 3200) > 60) offWrong++;
      if (on.ready  && abs(on.est  - 3200) > 60) onWrong++;
      if (on.reason == DW_TOO_HEAVY) onFlagged++;
    }
    bool pass = (onWrong == 0 && onFlagged == N);
    printf("%-28s  band OFF: %d/%d settled-but-wrong   band ON: %d/%d wrong, %d/%d flagged too heavy  %s\n",
           stay.name, offWrong, N, onWrong, N, onFlagged, N, pass ? "PASS" : "**FAIL**");
    if (!pass) failures++;

    // (b) hands come off at 14 s; 8 s later, is a clean weight back?
    Scene off14 = {"hands off at 14s", 3200, 22, 20, 3.0, 0.5, 4.0, 0.035, 0.15, 0, 0, 900, 4, 14, 0};
    int okOff = 0, okOn = 0;
    for (int k = 0; k < N; k++) {
      if (abs(run(off14, 9000 + 41 * k).est - 3200) <= 40) okOff++;
      if (abs(run(off14, 9000 + 41 * k, LO, HI).est - 3200) <= 40) okOn++;
    }
    printf("%-28s  band OFF: %d/%d within 40 g   band ON: %d/%d   %s\n",
           off14.name, okOff, N, okOn, N, okOn >= okOff ? "PASS" : "**FAIL**");
    if (okOn < okOff) failures++;
  }

  printf("\n%s\n", failures ? "FAILED" : "all scenarios within tolerance");
  return failures ? 1 : 0;
}
