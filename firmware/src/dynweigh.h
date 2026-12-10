// Motion-tolerant ("dynamic") weighing — get a correct weight off a baby who
// will not hold still.
//
// WHY THE OLD RULE FAILS. A load cell under a moving baby does not read weight,
// it reads force:  F(t) = W + (W/g)*a(t)  — the reaction to whatever the baby's
// centre of mass is doing. Kicking swings that by hundreds of grams, so the
// "reading held within +/-3 g for 1.2 s" test simply never fires, and whatever
// number happens to be on screen when Record is pressed is off by a kick.
//
// WHAT WORKS INSTEAD. Over a window in which the baby starts and ends with the
// same vertical momentum, the integral of a(t) is zero, so the *mean* of F over
// that window is exactly W. Averaging, not settling. That is what real dynamic
// scales (and livestock scales) do.
//
// Two things spoil a plain mean, and both are handled here:
//   * A *step* in load — baby set down or lifted, a hand left resting on the
//     pad, someone leaning on the changing table. That is not motion, it is a
//     different weight, so the averaging window is cut at the step.
//   * A window that starts or ends mid-kick, leaving a residual momentum term.
//     So the segment is chopped into overlapping sub-windows, each averaged on
//     its own, and the *median* of those means is the answer — a couple of
//     badly-phased windows then cannot move it.
//
// The estimator also reports how much it trusts itself (`conf_g`), which is what
// lets the UI say "hold on" instead of lying with a confident-looking number.
//
// No Arduino/BLE/LVGL deps, so this also builds on the host — see
// firmware/test/dynweigh_test.cpp for the physics-based regression suite.
#pragma once
#include <stdint.h>
#include <stdbool.h>

// Why the current estimate is not a usable baby weight. A known birth weight and
// birthday bound what the baby CAN weigh today, and that outside information is
// what the raw signal could never supply: a forearm resting on the pad is steady,
// self-consistent, and utterly indistinguishable from a heavier baby until you
// know the baby cannot weigh 4.8 kg yet.
enum { DW_OK = 0,        // inside the expected band
       DW_EMPTY,         // pad is empty
       DW_TOO_LIGHT,     // something on the pad, but far too light — baby not fully on it
       DW_TOO_HEAVY };   // too heavy — a hand, an arm, someone leaning on the table

// How much the baby is moving, from the RMS of the signal about the estimate.
enum { DW_CALM = 0,   // < 15 g  — asleep / still
       DW_WRIGGLE,    // < 60 g  — squirming
       DW_ACTIVE,     // < 200 g — arms and legs going
       DW_WILD };     // >= 200 g — full kicking fit

struct DwResult {
  bool     valid;      // enough contiguous data for an estimate at all
  bool     ready;      // ...and it has converged (conf_g <= DW_TOL_G)
  int      grams;      // the estimate
  int      conf_g;     // estimated error of `grams`, grams (~1 sigma)
  int      spread_g;   // disagreement between the sub-window means (robust sigma)
  int      motion_g;   // RMS of the raw signal about the estimate
  uint8_t  motion;     // DW_CALM .. DW_WILD
  uint16_t window_ms;  // contiguous span the estimate was built from
  uint8_t  subs;       // how many sub-window means went into it
  bool     plausible;  // estimate sits inside the expected-baby band (always true if no band set)
  uint8_t  reason;     // DW_OK .. DW_TOO_HEAVY
};

// Tunables. Grams throughout; times in ms. All overridable at build time so
// the test harness can sweep them (see firmware/test/).
#ifndef DW_CAP
#define DW_CAP           2048   // sample ring capacity (30 s @ 60 Hz)
#endif
#ifndef DW_EVAL_MS
#define DW_EVAL_MS        200   // how often the estimate is recomputed
#endif
#ifndef DW_BUCKET_MS
#define DW_BUCKET_MS      250   // step detector resolution
#endif
#ifndef DW_STEP_G
#define DW_STEP_G         250   // load change that means "something was added/removed"
#endif
#ifndef DW_STEP_HOLD_MS
#define DW_STEP_HOLD_MS   800   // ...and stayed that way this long (else it was a kick)
#endif
#ifndef DW_GAP_MS
#define DW_GAP_MS        1500   // a data gap this long also breaks the window
#endif
#ifndef DW_SUB_CALM_MS
#define DW_SUB_CALM_MS   1500   // sub-window length when still
#endif
#ifndef DW_SUB_BUSY_MS
#define DW_SUB_BUSY_MS   4000   // ...and when thrashing (longer kills momentum residue)
#endif
#ifndef DW_WIN_CALM_MS
#define DW_WIN_CALM_MS   6000   // total averaging window when still
#endif
#ifndef DW_WIN_BUSY_MS
#define DW_WIN_BUSY_MS  20000   // ...and when thrashing
#endif
#ifndef DW_WIN_WILD_MS
#define DW_WIN_WILD_MS  30000   // ...and for a sustained kicking fit (error falls as 1/T)
#endif
#ifndef DW_WIN_MAX_MS
#define DW_WIN_MAX_MS   DW_WIN_WILD_MS
#endif
#ifndef DW_MIN_SUBS
#define DW_MIN_SUBS         4   // sub-windows needed before `ready` can be set
#endif
#ifndef DW_TOL_G
#define DW_TOL_G            5   // convergence target for conf_g
#endif
#ifndef DW_MIN_SEG_MS
#define DW_MIN_SEG_MS     800   // shortest span that yields any estimate
#endif
#ifndef DW_PRESENCE_G
#define DW_PRESENCE_G     500   // below this the pad counts as empty, not "too light"
#endif

class DynWeigh {
 public:
  DynWeigh() { reset(); }

  // Forget everything (scale disconnected, re-tared, baby lifted off).
  void reset();

  // What the baby could plausibly weigh right now, from birth weight + age (see
  // app8.cpp). Outside this band the reading is not the baby, and saying so is
  // worth far more than averaging harder. Passing lo >= hi disables the check.
  void setBand(int lo_g, int hi_g) { loG_ = lo_g; hiG_ = hi_g; }

  // Feed every raw sample: tare applied, calibration applied, NO smoothing.
  // The Kalman-filtered value must not be used here — its lag and its jump
  // detector both distort the very average this relies on.
  void push(uint32_t t_ms, int grams);

  const DwResult &result() const { return r_; }

  // Human-readable motion word for the status line ("calm", "wriggling", ...).
  static const char *motionWord(uint8_t m);

 private:
  struct Sample { uint32_t t; int32_t g; };

  void evaluate(uint32_t now);
  // Index of the first sample after the newest step/gap. Also reports the step
  // threshold it judged by and how long a new level must hold before it can be
  // confirmed -- the newest holdMs of data is a tail it cannot vouch for yet.
  int  segmentStart(uint32_t now, double *thr, uint32_t *holdMs) const;
  bool taperedMean(int from, uint32_t t0, uint32_t len, double *out) const;
  int  at(int i) const { return (head_ + i) % DW_CAP; }
  int  classify(double g) const;              // DW_EMPTY / DW_TOO_LIGHT / DW_OK / DW_TOO_HEAVY

  Sample   buf_[DW_CAP];
  int      head_ = 0, n_ = 0;
  uint32_t lastEval_ = 0;
  uint32_t winMs_ = DW_WIN_CALM_MS;           // adaptive: grows while the baby is busy
  uint32_t subMs_ = DW_SUB_CALM_MS;
  int      loG_ = 0, hiG_ = 0;                // expected-baby band; lo >= hi = disabled
  DwResult r_;
};
