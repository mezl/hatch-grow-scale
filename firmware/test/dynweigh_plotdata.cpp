// Data behind the figures in docs/DYNAMIC_WEIGHING.md.
//
// Every curve is the shipped estimator (src/dynweigh.cpp) or band model
// (src/babyband.cpp) run on the same synthetic baby the regression suite passes
// on (babysim.h) — the figures are measurements, not illustrations. Writes one
// CSV per figure into the directory given; tools/plot_dynweigh.py draws them.
//
//   firmware/test/plots.sh          (builds this, runs it, renders the SVGs)
#include "../src/babyband.h"
#include "../src/dynweigh.h"
#include "babysim.h"
#include "who_weight.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>

static std::string g_dir;
static FILE *open_csv(const char *name, const char *header) {
  std::string path = g_dir + "/" + name;
  FILE *f = fopen(path.c_str(), "w");
  if (!f) { perror(path.c_str()); exit(1); }
  fprintf(f, "%s\n", header);
  return f;
}

struct Motion { double rate_hz, noise_g, drift_g_per_s, kick_hz, kick_A, kick_w; };
// The regression suite's scenes, verbatim (dynweigh_test.cpp).
static const Motion ACTIVE = {20, 3.0, 0.3, 2.0, 0.020, 0.18};   // "very active, kicking"
static const Motion FIT    = {20, 3.0, 0.5, 4.0, 0.035, 0.15};   // "full thrashing fit"

// One pass over a synthetic weigh-in. `extra(t)` is any load that is not the
// baby (a hand), `onPad(t)` whether the baby is there at all.
template <class Extra>
static void simulate(double W, double dur, const Motion &m, uint32_t seed, Extra extra,
                     void (*each)(double t, int g, void *ctx), void *ctx) {
  srnd(seed);
  const std::vector<Bump> bumps = make_bumps(dur, m.kick_hz, m.kick_A, m.kick_w);
  const double dt = 1.0 / m.rate_hz;
  for (double t = 0; t < dur; t += dt) {
    double load = W * (1.0 + accel_at(bumps, t) / G0) + extra(t);
    load += m.drift_g_per_s * t + m.noise_g * nrnd();
    each(t, (int)lround(load), ctx);
  }
}

// ---- 1. trace: the raw force, the old rule, the estimate ------------------
struct TraceCtx { DynWeigh dw; FILE *f; int oldRef; bool oldSeen; double oldSince; };
static void trace_each(double t, int g, void *p) {
  TraceCtx &c = *(TraceCtx *)p;
  c.dw.push((uint32_t)lround(t * 1000.0), g);
  // the previous firmware's rule: the reading held within +/-3 g for 1.2 s
  bool oldStable = false;
  if (!c.oldSeen || abs(g - c.oldRef) > 3) { c.oldSeen = true; c.oldRef = g; c.oldSince = t; }
  else if (t - c.oldSince > 1.2) oldStable = true;
  const DwResult &r = c.dw.result();
  fprintf(c.f, "%.3f,%d,%d,%d,%d,%d,%.3f,%d,%d\n", t, g, r.valid, r.grams, r.conf_g, r.ready,
          r.window_ms / 1000.0, oldStable, r.motion_g);
}
static void fig_trace() {
  TraceCtx c; c.f = open_csv("trace.csv", "t,raw,valid,est,conf,ready,window_s,old_stable,motion_g");
  c.oldRef = 0; c.oldSeen = false; c.oldSince = 0;
  simulate(3200, 20, ACTIVE, 1000, [](double) { return 0.0; }, trace_each, &c);
  fclose(c.f);
}

// ---- 2. taper: flat vs Hann mean, error against window length -------------
// One long kicking session; many windows of each length dropped on it at random.
// Drift off, so the residual is the motion term alone (plus load-cell noise).
static void fig_taper() {
  const double W = 3200, DUR = 1800;
  Motion m = ACTIVE; m.drift_g_per_s = 0;
  std::vector<double> ts, gs;
  struct C { std::vector<double> *ts, *gs; } c = {&ts, &gs};
  simulate(W, DUR, m, 77, [](double) { return 0.0; },
           [](double t, int g, void *p) { C &c = *(C *)p; c.ts->push_back(t); c.gs->push_back(g); }, &c);
  FILE *f = open_csv("taper.csv", "T,rms_flat,rms_hann,windows");
  srnd(4242);
  const int NWIN = 600;
  for (int k = 0; k <= 24; k++) {
    const double T = 0.25 * pow(2.0, k / 4.0);           // 0.25 s .. 16 s, 4 per octave
    double se_f = 0, se_h = 0;
    for (int n = 0; n < NWIN; n++) {
      const double t0 = 1.0 + urnd() * (DUR - T - 2.0);
      size_t i = (size_t)(t0 * m.rate_hz);
      double sf = 0, cf = 0, sw = 0, swg = 0;
      for (; i < ts.size() && ts[i] <= t0 + T; i++) {
        if (ts[i] < t0) continue;
        const double w = 0.5 * (1.0 - cos(2 * M_PI * (ts[i] - t0) / T));   // as dynweigh.cpp
        sf += gs[i]; cf += 1; sw += w; swg += w * gs[i];
      }
      se_f += (sf / cf - W) * (sf / cf - W);
      se_h += (swg / sw - W) * (swg / sw - W);
    }
    fprintf(f, "%.4f,%.4f,%.4f,%d\n", T, sqrt(se_f / NWIN), sqrt(se_h / NWIN), NWIN);
  }
  fclose(f);
}

// ---- 3. a load step: a hand rests on the pad from 4 s to 11 s -------------
struct StepCtx { DynWeigh dw; FILE *f; };
static void step_each(double t, int g, void *p) {
  StepCtx &c = *(StepCtx *)p;
  c.dw.push((uint32_t)lround(t * 1000.0), g);
  const DwResult &r = c.dw.result();
  fprintf(c.f, "%.3f,%d,%d,%d,%d,%d,%.3f\n", t, g, r.valid, r.grams, r.conf_g, r.ready, r.window_ms / 1000.0);
}
static void fig_step() {
  StepCtx c; c.f = open_csv("step.csv", "t,raw,valid,est,conf,ready,window_s");
  const Motion m = {20, 3.0, 0.3, 1.5, 0.015, 0.20};    // the suite's "hand on pad, then off"
  simulate(3400, 24, m, 1000, [](double t) { return (t >= 4 && t < 11) ? 700.0 : 0.0; }, step_each, &c);
  fclose(c.f);
}

// ---- 4. a forearm lands mid-kicking-fit, band off vs on -------------------
struct ArmCtx { DynWeigh off, on; FILE *f; };
static const int ARM_LO = 2644, ARM_HI = 3986;           // the suite's band for a ~2-week-old
static void arm_each(double t, int g, void *p) {
  ArmCtx &c = *(ArmCtx *)p;
  const uint32_t ms = (uint32_t)lround(t * 1000.0);
  c.off.push(ms, g); c.on.push(ms, g);
  const DwResult &a = c.off.result(), &b = c.on.result();
  fprintf(c.f, "%.3f,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d\n", t, g, a.valid, a.grams, a.conf_g, a.ready,
          b.valid, b.grams, b.conf_g, b.ready, b.reason);
}
static void fig_forearm() {
  ArmCtx c; c.on.setBand(ARM_LO, ARM_HI);
  c.f = open_csv("forearm.csv", "t,raw,off_valid,off_est,off_conf,off_ready,on_valid,on_est,on_conf,on_ready,on_reason");
  simulate(3200, 30, FIT, 8000, [](double t) { return t >= 6 ? 900.0 : 0.0; }, arm_each, &c);
  fclose(c.f);
  FILE *b = open_csv("forearm_band.csv", "lo,hi"); fprintf(b, "%d,%d\n", ARM_LO, ARM_HI); fclose(b);
}

// ---- 5. how long is it worth holding the baby there? ----------------------
struct SweepCtx { DynWeigh dw; double W; int bin, nbin; double *err2, *conf; int *nready, *nvalid; };
static void sweep_each(double t, int g, void *p) {
  SweepCtx &c = *(SweepCtx *)p;
  c.dw.push((uint32_t)lround(t * 1000.0), g);
  while (c.bin < c.nbin && t >= 0.5 * (c.bin + 1)) {       // checkpoint every 0.5 s
    const DwResult &r = c.dw.result();
    if (r.valid) { double e = r.grams - c.W; c.err2[c.bin] += e * e; c.conf[c.bin] += r.conf_g; c.nvalid[c.bin]++; }
    if (r.ready) c.nready[c.bin]++;
    c.bin++;
  }
}
static void fig_sweep() {
  FILE *f = open_csv("sweep.csv", "scene,t,rms_err,mean_conf,ready_pct,valid_pct");
  const struct { const char *name; Motion m; } S[] = {{"very active", ACTIVE}, {"kicking fit", FIT}};
  const double DUR = 60; const int NBIN = 60, SEEDS = 40;   // 60 s: same noise draws as sweep.sh
  for (auto &s : S) {
    Motion m = s.m; m.drift_g_per_s = 0;                    // as dynweigh_sweep.cpp
    std::vector<double> err2(NBIN), conf(NBIN); std::vector<int> nready(NBIN), nvalid(NBIN);
    for (int k = 0; k < SEEDS; k++) {
      SweepCtx c; c.W = 3200; c.bin = 0; c.nbin = NBIN;
      c.err2 = err2.data(); c.conf = conf.data(); c.nready = nready.data(); c.nvalid = nvalid.data();
      simulate(3200, DUR, m, 700 + 13 * k, [](double) { return 0.0; }, sweep_each, &c);
    }
    for (int b = 0; b < NBIN; b++)
      fprintf(f, "%s,%.1f,%.3f,%.3f,%.1f,%.1f\n", s.name, 0.5 * (b + 1),
              nvalid[b] ? sqrt(err2[b] / nvalid[b]) : NAN, nvalid[b] ? conf[b] / nvalid[b] : NAN,
              100.0 * nready[b] / SEEDS, 100.0 * nvalid[b] / SEEDS);
  }
  fclose(f);
}

// ---- 6. the plausibility band against real growth --------------------------
static void fig_band() {
  const int W0 = 3110;                                     // babyband_test.cpp's fixture
  FILE *f = open_csv("band.csv", "day,expected,env_lo,env_hi,anc_lo,anc_hi,old_lo,old_hi");
  for (int d = 0; d <= 730; d++) {
    const BabyBand e = babyBand(W0, d, 0, 0);
    // A baby on the 1.1x track, last weighed 3 days ago: what the anchor buys.
    const double ad = d - 3.0;
    BabyBand a = {0, 0};
    if (ad >= 0) a = babyBand(W0, d, (int)lround(1.1 * babyExpected(W0, ad)), ad);
    // The first, linear model: +15 g/day floor, +60 g/day ceiling. It was never
    // committed; these intercepts reproduce both rows of the table in
    // DYNAMIC_WEIGHING.md exactly (12 and 24 months).
    const double oldLo = 2329.5 + 15.0 * d, oldHi = 3268.0 + 60.0 * d;
    fprintf(f, "%d,%.1f,%d,%d,%d,%d,%.1f,%.1f\n", d, babyExpected(W0, d), e.lo, e.hi, a.lo, a.hi, oldLo, oldHi);
  }
  fclose(f);
  FILE *w = open_csv("who.csv", "month,boys_p3,boys_p50,boys_p97,girls_p3,girls_p50,girls_p97");
  for (int i = 0; i < NWHO; i++)
    fprintf(w, "%g,%g,%g,%g,%g,%g,%g\n", WHO[i].mo, WHO[i].bP3, WHO[i].bP50, WHO[i].bP97,
            WHO[i].gP3, WHO[i].gP50, WHO[i].gP97);
  fclose(w);
}

int main(int argc, char **argv) {
  if (argc < 2) { fprintf(stderr, "usage: %s <out-dir>\n", argv[0]); return 2; }
  g_dir = argv[1];
  fig_trace(); fig_taper(); fig_step(); fig_forearm(); fig_sweep(); fig_band();
  return 0;
}
