// "Does holding the baby on the scale for longer actually help?"
//
// Same physics simulator as dynweigh_test.cpp, but instead of one answer at the
// end it samples the estimate every second and reports how the error decays with
// time on the pad. Theory says the tapered mean's residual falls as 1/T^2 until
// it hits the configured window cap, after which the buffer just slides and
// waiting buys nothing — this measures where that knee actually is.
//
//   firmware/test/sweep.sh
#include "../src/dynweigh.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

static uint32_t g_seed = 1;
static void srnd(uint32_t s) { g_seed = s ? s : 1; }
static double urnd() { g_seed = g_seed * 1664525u + 1013904223u; return (g_seed >> 8) / 16777216.0; }
static double nrnd() {
  double u1 = urnd() + 1e-12, u2 = urnd();
  return sqrt(-2.0 * log(u1)) * cos(2 * M_PI * u2);
}
static const double G0 = 9.81;
struct Bump { double t0, w, A; };

struct Scene { const char *name; double W, rate_hz, noise_g, kick_hz, kick_A, kick_w; };

// Sample the estimate at 1 s intervals out to `dur_s`; err[] and conf[] accumulate.
static void run(const Scene &s, uint32_t seed, double dur_s, double *err2, double *conf, int *nready,
                double *winsum, int *ninvalid, int nbin) {
  srnd(seed);
  std::vector<Bump> bumps;
  for (double t = 0; t < dur_s; t += 0.05)
    if (urnd() < s.kick_hz * 0.05) {
      Bump b; b.t0 = t; b.w = s.kick_w * (0.5 + urnd());
      b.A = s.kick_A * (0.4 + 1.2 * urnd()) * (urnd() < 0.5 ? -1 : 1);
      bumps.push_back(b);
    }
  DynWeigh dw;
  const double dt = 1.0 / s.rate_hz;
  int bin = 0;
  for (double t = 0; t < dur_s; t += dt) {
    double a = 0;
    for (size_t i = 0; i < bumps.size(); i++) {
      double u = (t - bumps[i].t0) / bumps[i].w;
      if (fabs(u) > 4) continue;
      a += bumps[i].A * (4 * u * u - 2) / (bumps[i].w * bumps[i].w) * exp(-u * u);
    }
    double load = s.W * (1.0 + a / G0) + s.noise_g * nrnd();
    dw.push((uint32_t)lround(t * 1000.0), (int)lround(load));
    while (bin < nbin && t >= bin + 1.0) {            // checkpoint at 1 s, 2 s, ...
      const DwResult &r = dw.result();
      if (r.valid) { double e = r.grams - s.W; err2[bin] += e * e; conf[bin] += r.conf_g; }
      else ninvalid[bin]++;
      winsum[bin] += r.valid ? r.window_ms / 1000.0 : 0;
      if (r.ready) nready[bin]++;
      bin++;
    }
  }
}

int main(int argc, char **argv) {
  const double DUR = argc > 1 ? atof(argv[1]) : 60.0;
  const int NBIN = (int)DUR - 1;
  const int SEEDS = 40;
  Scene scenes[] = {
    {"very active, kicking", 3200, 20, 3.0, 2.0, 0.020, 0.18},
    {"full thrashing fit",   3200, 20, 3.0, 4.0, 0.035, 0.15},
  };

  printf("window cap: calm %d s / busy %d s / wild %d s   buffer %d samples\n\n",
         DW_WIN_CALM_MS / 1000, DW_WIN_BUSY_MS / 1000, DW_WIN_WILD_MS / 1000, DW_CAP);
  for (int i = 0; i < (int)(sizeof(scenes) / sizeof(scenes[0])); i++) {
    std::vector<double> err2(NBIN, 0.0), conf(NBIN, 0.0), winsum(NBIN, 0.0);
    std::vector<int> nready(NBIN, 0), ninvalid(NBIN, 0);
    for (int k = 0; k < SEEDS; k++)
      run(scenes[i], 700 + 13 * k, DUR, err2.data(), conf.data(), nready.data(), winsum.data(), ninvalid.data(), NBIN);
    printf("%s  (%d babies)\n", scenes[i].name, SEEDS);
    printf("  %5s %10s %10s %8s %9s %8s\n", "on pad", "rms error", "claimed +/-", "settled", "avg window", "blank");
    for (int b = 0; b < NBIN; b++) {
      int t = b + 1;
      if (t > 12 && t % 4) continue;                  // thin the tail out
      int ok = SEEDS - ninvalid[b];
      printf("  %4ds %9.0f g %9.0f g %6d%% %8.1fs %6d%%\n", t,
             ok ? sqrt(err2[b] / ok) : 0.0, ok ? conf[b] / ok : 0.0,
             100 * nready[b] / SEEDS, ok ? winsum[b] / ok : 0.0, 100 * ninvalid[b] / SEEDS);
    }
    printf("\n");
  }
  return 0;
}
