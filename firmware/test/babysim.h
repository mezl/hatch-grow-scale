// The synthetic baby every host-side weighing tool shares: the regression suite
// (dynweigh_test.cpp), the time-on-pad sweep (dynweigh_sweep.cpp) and the
// figures in docs/DYNAMIC_WEIGHING.md (dynweigh_plotdata.cpp). One copy, so a
// figure can never be drawn from a different baby than the one the tests pass on.
//
// The load cell reads force, not weight:
//
//     F(t) = W * (1 + a(t)/g)        a(t) = d2/dt2 of the baby's CoM height
//
// Each kick/squirm is a smooth displacement bump  x(t) = A*exp(-((t-t0)/w)^2),
// so its acceleration  x'' = A*(4u^2-2)/w^2 * exp(-u^2)  integrates to zero over
// the bump — exactly the property the estimator leans on, and exactly what makes
// a "hold still for 1.2 s" rule hopeless (the force never stops moving).
#pragma once
#include <math.h>
#include <stdint.h>
#include <vector>

// ---- deterministic RNG (same numbers on every machine) -------------------
static uint32_t g_seed = 1;
static inline void srnd(uint32_t s) { g_seed = s ? s : 1; }
static inline double urnd() { g_seed = g_seed * 1664525u + 1013904223u; return (g_seed >> 8) / 16777216.0; }
static inline double nrnd() {                           // Box-Muller
  double u1 = urnd() + 1e-12, u2 = urnd();
  return sqrt(-2.0 * log(u1)) * cos(2 * M_PI * u2);
}

static const double G0 = 9.81;

struct Bump { double t0, w, A; };                       // CoM displacement bump, metres

// Pre-roll the kick schedule so the signal is reproducible. Draws from the RNG,
// so call it right after srnd() and before any noise is drawn.
static inline std::vector<Bump> make_bumps(double dur_s, double kick_hz, double kick_A, double kick_w) {
  std::vector<Bump> bumps;
  for (double t = 0; t < dur_s; t += 0.05) {
    if (urnd() < kick_hz * 0.05) {
      Bump b;
      b.t0 = t;
      b.w  = kick_w * (0.5 + urnd());
      b.A  = kick_A * (0.4 + 1.2 * urnd()) * (urnd() < 0.5 ? -1 : 1);
      bumps.push_back(b);
    }
  }
  return bumps;
}

// CoM acceleration at time t, m/s^2.
static inline double accel_at(const std::vector<Bump> &bumps, double t) {
  double a = 0;
  for (size_t i = 0; i < bumps.size(); i++) {
    double u = (t - bumps[i].t0) / bumps[i].w;
    if (fabs(u) > 4) continue;                          // bump is over
    a += bumps[i].A * (4 * u * u - 2) / (bumps[i].w * bumps[i].w) * exp(-u * u);
  }
  return a;
}
