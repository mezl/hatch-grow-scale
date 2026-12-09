# Weighing a baby who won't hold still

The scale reads a **force**, not a weight:

```
F(t) = W + (W/g)·a(t)
```

`a(t)` is whatever the baby's centre of mass is doing. A newborn kicking swings
that by ±1 kg on a 3.2 kg baby, so the original firmware rule — *reading held
within ±3 g for 1.2 s* — never fires, and whatever number happens to be on the
LCD when **Record** is pressed can be a kilo out.

There is no settling to wait for. The fix is to **average**, which is what
industrial dynamic scales (and livestock scales) do, for a reason worth stating
precisely: over a window in which the baby starts and ends with the same
vertical momentum, `∫a dt = 0`, so the mean of `F` over that window **is** `W`.

Implemented in [`firmware/src/dynweigh.h`](../firmware/src/dynweigh.h) /
[`dynweigh.cpp`](../firmware/src/dynweigh.cpp); regression suite in
[`firmware/test/`](../firmware/test/).

## The four pieces

**1. Raw samples, not the Kalman output.** The existing 1-D Kalman filter stays,
but only to make the on-screen number pleasant to look at. Smoothing a signal
that swings ±1 kg just yields a smooth wrong number, and its jump detector
(`KF_JUMP`, ~30 g) deliberately snaps to large excursions — exactly the motion
that has to be averaged, not tracked. `DynWeigh` is fed `rawGrams()`.

**2. Cut the window at real load steps, not at kicks.** A baby being set down, a
hand left resting on the pad, someone leaning on the changing table — those are
a different weight, and averaging across them is meaningless. A kick is *not*:
its impulse is precisely what cancels. So a step counts only when the new level
is still there a comparison block later.

Both the **threshold** and the **block width** scale with how much this baby is
already moving — the threshold to 5× the median block-to-block swing (floored at
250 g), the blocks to half the sub-window length (1 s calm, 2 s thrashing). Each
was a real bug found by measurement, and both bite hardest exactly when the
algorithm matters most:

- A *fixed threshold* meant every kick looked like a step: the window got chopped
  to two seconds and the error blew up to 295 g.
- *Fixed 1 s blocks* were the subtler one. A 1 s mean under a thrashing baby is
  itself noisy to hundreds of grams, so pairs of them kept disagreeing, and each
  disagreement restarted the average. The window never reached its 30 s cap —
  it stalled around 17 s after 20 s on the pad — and the error bounced between
  1 g and 53 g instead of decaying. Widening the blocks fixed both: the window
  now tracks the cap, and `conf_g` dropped from 166 g to 45 g.

**3. Hann-tapered means, not flat ones.** A flat average over `[0,T]` leaves the
term `(W/g)·(v(T) − v(0))/T` — the baby's vertical speed at the two edges. Taper
the weights smoothly to zero and two integrations by parts turn that into
`(W/g)·∫w''·x dt`: it now depends on CoM *displacement* over `T²` instead of
velocity over `T`. A whole order of `T` better, for about 1.5× the noise
variance. This alone took the "very active" case from ±6 g to ±3 g and the
thrashing case from ±295 g to ±193 g.

**4. Median of overlapping windows, cross-checked against one long one.** The
segment is cut into overlapping sub-windows (1.5 s when calm, 4 s when busy),
each tapered-averaged. Their **median** is robust to a couple of contaminated
windows; the **single tapered mean over the whole segment** is far more
efficient (1/T² vs 1/T_sub²). The full-span mean is used while the median agrees
with it, and the median takes over when they diverge — so an undetected step or
a freak outlier degrades the answer instead of destroying it.

Window length and sub-window length both adapt to the measured motion: 6 s when
the baby is asleep, out to 30 s during a kicking fit.

## The plausibility band — what motion-averaging cannot fix

Averaging solves motion. It cannot solve *contamination*, and the difference
matters: a forearm resting on the pad is steady, self-consistent and therefore
looks **beautifully converged**. `conf_g` measures repeatability, not accuracy,
so it happily reports ±1 g on a number that is 900 g wrong. Nothing in the
signal can say otherwise.

Birth weight and age are the outside information that can — provided the band
keeps up as the baby grows. Model in [`babyband.h`](../firmware/src/babyband.h) /
[`babyband.cpp`](../firmware/src/babyband.cpp), configured in the gitignored
`firmware/include/secrets.h` (`BABY_BIRTH_G`, `BABY_BIRTH_Y/MON/DAY`; set
`BABY_BIRTH_G 0` to disable).

### Growth has to decelerate, or the check destroys itself

The first version used a flat `+60 g/day` ceiling and `+15 g/day` floor. It looked
fine on a newborn and was quietly broken:

| age | floor | ceiling | reality |
|---|---|---|---|
| 12 mo | 7808 g | 25182 g | a real 1-year-old is ~9.6 kg |
| 24 mo | **13287 g** | 47099 g | a real 2-year-old is ~12.2 kg |

By the second birthday the *floor sits above the baby* — every honest weigh-in
rejected, months after anyone last looked at the code. Real infant growth
decelerates hard, so the model does too (rates track the WHO weight-for-age
medians):

```
day 0-14   0 g/day     newborns lose, then regain to birth weight
day 14-90  30 g/day
3-6 mo     20 g/day
6-12 mo    11 g/day
> 12 mo     6 g/day
```

with a spread that starts tight (birth weight is *known*) and widens as real
babies drift across percentiles — `0.85..1.15 ×` expected at birth, `0.70..1.40 ×`
from two months on. That holds any trajectory growing between 0.6× and 1.5× the
median rate, at every age from birth to two years.

### The anchor is what keeps it tight

An envelope wide enough to be safe for a year is too wide to catch a hand. So
every **settled, plausible** weigh-in is stored as an anchor, and the band
becomes the intersection of the envelope with `anchor ± (300 g + what the baby
could have gained since)`. The anchor also *re-centres* the growth curve: if the
baby is tracking heavier than a birth-weight-derived guess, the curve follows the
baby. Measurement beats model — otherwise a chunky baby slowly gets squeezed out
of its own band.

An implausible or unsettled reading never becomes the anchor; anchoring on a
contaminated weigh-in would widen the band around the very error it exists to
catch.

### What it does

**1. It gates `ready`.** Outside the band nothing is ever called settled, and the
LCD says why — `3442 g - too heavy, hands off the pad` — instead of averaging
forever with no explanation. Recording still works (the override is the user's
call), but the toast reads `not the baby! recorded 4103 g anyway`.

**2. It is a hard segment boundary**, which is what fixes the failed session.
Under heavy kicking the relative step threshold grows past a kilo — it has to, or
every kick would chop the window — so a forearm landing on the pad slips straight
through it. The band catches it from the other side: a level outside what the
baby *could* weigh is not motion, whatever its size relative to the wobble.

| forearm lands mid-kicking-fit, 10 runs | band off | band on |
|---|---|---|
| reported "settled" with a wrong weight | **10/10** | **0/10** |
| correctly flagged too heavy | 0/10 | **10/10** |

Without the band the estimator confidently reported a contaminated weight *every
single time* — the failure mode behind the suspicious `3442 g ±1 g` in the real
real weigh-in session that prompted this work.

### Limits

Gross contamination only. A hand adding 200 g sits inside the envelope and is
indistinguishable from a heavier baby (the anchor narrows this a lot, but cannot
eliminate it). It also needs a clock: with no NTP there is no age, so the check
disables itself rather than guess.

`firmware/test/babyband_test.cpp` holds the model against WHO percentiles from
birth to two years; the live bounds publish as `band_lo` / `band_hi` so "is it
actually armed?" is answerable from Home Assistant rather than by reasoning about
boot ordering.

## Honesty

`conf_g` is the estimated error of the number, from the disagreement between
independent windows. `ready` is only set once it is within `DW_TOL_G` (5 g).
Recording before then still saves the estimate — far better than a snapshot —
but the toast says `recorded ±45 g (kicking)` so the number is never presented
as better than it is. The LCD shows `averaging 12s — 3204 ± 7 g (active)` while
it converges, so you can see whether waiting is worth it.

The regression suite asserts both promises on every scenario and seed: `ready`
implies the error is ≤ 20 g, and the error never exceeds `3·conf_g + 10`.

## Measured

`firmware/test/run.sh` — 12 independent synthetic babies per row. The load cell
is simulated from the physics above, so the true weight is known exactly. "old
snapshot" is what the previous code would have recorded.

| scenario | motion (RMS) | worst error | converged | old snapshot error |
|---|---|---|---|---|
| asleep, barely breathing | 5 g | **3 g** | 12/12 | +8 g |
| awake, squirming | 52 g | **3 g** | 12/12 | +73 g |
| very active, kicking | 350 g | **3 g** | 12/12 | −584 g |
| full thrashing fit | 1151 g | **17 g** | 10/12 | −1152 g |
| placed on pad mid-weigh | 189 g | **4 g** | 12/12 | −1079 g |
| hand on pad, then off | 197 g | **6 g** | 12/12 | +776 g |
| 10 Hz BLE stream | 373 g | **5 g** | 12/12 | −1135 g |
| 50 Hz BLE stream | 368 g | **3 g** | 12/12 | +367 g |
| newborn 2.844 kg, active | 311 g | **3 g** | 12/12 | −518 g |
| load-cell creep, 1 g/s | 94 g | **10 g** | 12/12 | +136 g |

The kicking fit is the only row that does not reach 12/12 — it converges in 10,
and reports its error bar in the other 2 rather than pretending.

The old ±3 g/1.2 s stability rule fired in **0** of those runs except the truly
still one — which is the whole problem in one number.

Also asserted: a genuine weight change (+900 g) is picked up rather than
averaged away; a baby lifted off reads 0 rather than lingering; and a hand added
*during* a kicking fit — a step buried in motion far larger than itself, which
the detector can legitimately miss — never produces a confident wrong answer.

## How long is it worth holding the baby there?

`firmware/test/sweep.sh` samples the estimate every second, 40 synthetic babies
per row, and shows where waiting stops paying. RMS error against seconds on the
pad:

| on pad | very active | full kicking fit |
|---|---|---|
| 1 s | 72 g | 158 g |
| 2 s | 13 g | 35 g |
| 3 s | 6 g | 10 g |
| 5 s | 2 g | 4 g |
| 7 s | **1 g** | **2 g** |
| 10 s | <1 g | 1–5 g |
| 20 s | <1 g | 1 g |
| 30 s+ | <1 g | 1–5 g |

**Essentially all of the benefit lands in the first 6 seconds**, and the
estimator flips to `settled` at around 7 s. Past ~10 s there is nothing left to
win: the residual is already below the load cell's own resolution, and what
remains is the baby genuinely shifting position. Raising the 30 s cap to 60 s
was measured and changes nothing, so it stays at 30 s.

The number to watch is the `settled` indicator, not a stopwatch. Under a kicking
fit it can take until ~12 s, and it may drop back out if the baby lurches — that
is the estimator restarting on what looks like a load step, and it is worth the
extra few seconds.

## Known limits

- **Creep.** The answer tracks the mean over the window, so a drift `D` shows up
  as roughly `D·T/2` of lag (10 g at 1 g/s over a 20 s window). That is a tare
  problem, not an estimator one — re-tare the empty pad.
- **A hand steadily supporting the baby** is indistinguishable from a heavier
  baby *in the signal*. The plausibility band catches it when it pushes the
  reading outside what the baby could weigh; a light touch still gets through.
- **A sustained kicking fit** is worst-case ~±17 g rather than ±3 g, and it is
  the one case that does not always reach `settled`. It says so (`conf_g`).

## Home Assistant

The estimate publishes to `hatch_grow/weight_settled` → **`sensor.hatch_grow_scale_settled_weight`**
(grams, `device_class: weight`, `state_class: measurement`), with
`conf_g` / `motion_g` / `motion` / `window_s` / `windows` / `ready` as
`band_lo` / `band_hi` / `plausible` / `verdict` as attributes. Trend *that* one —
`hatch_grow/weight` is the raw live reading and is pure noise while the baby
moves.

## Footnote: the UI has a heap budget

Every row of the on-screen weigh-in list is a container plus two labels — about
1 KB of LVGL heap — and the list rebuilds in full on each weigh-in. With the
original 64 KB heap the UI went over budget at **13 logged weigh-ins** (measured:
55.6 KB empty, 69.0 KB at 13 rows, 81.7 KB at 26). Past that `lv_obj_create`
starts returning NULL, and the symptom is not a crash but a screen that stops
redrawing and stops accepting touches — Tare included.

Fixed by bounding what is rendered (newest 20, with a `+ N older` footer; the
model, NVS and HA keep everything) and sizing the heap at 112 KB. Worst case is
now flat at 77 KB no matter how long the log gets. `firmware/sim/render.sh` with
`UI8_STRESS=40` prints the figure — check it after adding UI.
