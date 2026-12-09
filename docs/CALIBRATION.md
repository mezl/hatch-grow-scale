# Calibrating the scale against known masses

## Why

The firmware shipped with `SLOPE = 0.009481` hardcoded in `app8.cpp`, converting
load-cell counts to grams. Nobody ever checked that number against a known mass.

That matters more than it sounds. `DynWeigh` (see `DYNAMIC_WEIGHING.md`) gets the
error from a *moving* baby down to about 3 g, which is genuinely better than the
$1,895 Medela BabyWeigh II manages — that scale has no dynamic compensation at
all, it waits for a "stabilized" indicator and tells you to swaddle an active
infant. But motion was never the dominant error:

| error source | size at 3900 g |
|---|---|
| DynWeigh, squirming baby | ~3 g |
| DynWeigh, full thrashing fit | ~17 g |
| **a 1% error in `SLOPE`** | **39 g** |

So an unverified span was quietly the largest term. What Medela's price actually
buys is metrology — 2 g graduations, calibration against two certified Class F
10 kg weights, and a manual that insists you calibrate in the same geographic
area you weigh in, because local gravity differs. The algorithm is the cheap
part; the traceable number is the expensive part.

This is how to get the number without paying for it.

## Making reference masses with a coffee scale

You do not need certified weights. Use a coffee scale to **make** masses rather
than to compare readings against:

1. Put a sealable bottle on the coffee scale and tare it.
2. Fill with water until it reads exactly **1000.0 g**. Cap it. Label it.
3. Repeat three more times.

Four bottles cover 1000–4000 g by stacking, which spans a baby, even though the
coffee scale itself only reaches 2 kg. That is the point of making masses
instead of comparing scales: the baby scale's working range is above the coffee
scale's.

- **Seal them.** An open container loses about a gram to evaporation over a
  calibration session, and a gram is the precision we are trying to buy.
- A coffee scale at ±0.1 g on 1 kg is 0.01%; even a ±1 g one is 0.1%. Both are
  an order of magnitude inside the ~1% we are chasing, so this is good enough.
  Check your scale's *accuracy* spec, not its *resolution* — 0.1 g display does
  not mean 0.1 g accurate.
- Rice or sand also work and do not evaporate, but water is easier to bring to
  an exact number.
- The chain is traceable to your coffee scale, not to a national standard. For
  weighing a baby at home that is the right trade; it would not be for a NICU.

### How accurate does this actually need to be?

Less than it first looks, because **almost everything this scale is used for is
differential**, and a slope error cancels in a difference:

| use | effect of a 1% slope error |
|---|---|
| weigh-feed-weigh intake (62 g) | 0.6 g — irrelevant |
| daily weight gain (~30 g/day) | 0.3 g/day — irrelevant |
| absolute weight vs a WHO percentile or the clinic scale | **39 g — the only place it matters** |

So the span only has to be good enough for the third row. 0.2–0.3% is plenty,
and a coffee scale clears that easily.

### Checking the coffee scale itself

You inherit whatever error it has, so it is worth ten minutes:

- **Resolution is not accuracy.** A 0.1 g display step says nothing about the
  underlying accuracy, which is often ±1 g or specified only as a percentage.
- **Check it near 1 kg**, where we actually use it — not at 100 g.
- **Corner loading:** put the same mass at the centre and at each corner of the
  platform. A good scale varies by a count or two; a bad one by grams.
- **Coins are a cheap independent reference.** A US nickel is 5.000 g with a
  ±0.08 g mint tolerance, and the errors are independent, so they average down:
  200 nickels ($10) is a 1000 g reference good to roughly 0.06% on the random
  part. Wear is a one-directional bias on circulated coins, so ask a bank for
  new rolls; realistically you land around 0.1–0.3%. That is an *independent*
  check — if the coffee scale and the coins agree, both are probably fine.
- **A 1 kg M1 calibration weight is about $20.** If you want to stop thinking
  about it, this is cheaper than the time spent on bottles.

### The best reference is free: the paediatrician's scale

At every well-baby visit the baby is weighed on a maintained clinical scale —
which is exactly the number that goes on the growth chart, and therefore exactly
the reference worth matching. Weigh the baby at home the same morning under the
same conditions (naked, before a feed) and compare:

```
tools/calibrate_scale.py --check     # verify only, writes nothing
```

Enter the clinic's figure as the known mass. One visit is noisy — the baby feeds,
pees and poos in between — but a consistent offset across several visits is real
and is the most meaningful accuracy measurement available.

### What you can check without any accurate reference

Linearity and repeatability need only *identical* masses, not accurate ones:
four nominally equal bottles should give four equal count steps. Absolute
accuracy is the only thing that needs a trustworthy reference.

## Running it

```
tools/calibrate_scale.py                 # guided run against hatch-grow.local
tools/calibrate_scale.py --show          # print the stored calibration
tools/calibrate_scale.py --clear         # erase it, back to the built-in default
tools/calibrate_scale.py --repeat 3      # average 3 bursts per mass
```

It talks to the firmware's log port (2323) and drives four commands the firmware
exposes — `cal`, `calshow`, `calset`, `calclear`. Deliberately **not** a UI page:
the scale is production hardware, the display is the one thing that must not
break, and entering known masses needs a keyboard anyway.

The run asks for the empty pad first, then each mass in turn. Each reading is a
6 s burst of **raw, untared** counts — raw on purpose, because the tare and the
Kalman filter are display conveniences and calibrating through either would fold
their behaviour into the slope.

Measured noise on a quiet pad: `n=61 mean=463106.46 sd=21.99`. That is 0.21 g of
sample scatter, so the mean of a burst is good to about 0.03 g. Measurement
noise is not the limit here — the reference masses are.

## Reading the result

The tool prints per-point residuals in grams. **Those, not r², are what tell you
whether to trust the fit** — r² is near 1.0 for almost any load cell and hides a
systematic bend.

```
    LINEAR FIT
    slope = 0.009557000 g/count
       known g       counts    resid g
           0.0     463106.4      +0.00
        1000.0     567843.1      -0.31
        2000.0     672579.8      +0.42
        4000.0     882053.2      -0.11
    worst residual: 0.42 g
```

With four or more points it also tries a quadratic, and only accepts it if the
curvature **halves** the worst residual. Otherwise it is fitting noise and a
straight line is the honest answer.

Writing is guarded: the firmware refuses any slope outside 0.5×–2× of the
built-in default — a value that far out is a typo or a unit mix-up, and this
number scales every weight that reaches Home Assistant and the Hatch cloud. It
warns above 10%. After a successful write the tare and the DynWeigh history are
both reset, because they hold values in the old gram scale.

## Afterwards

- `calibrate_scale.py --show` should report `source=nvs`.
- The boot log prints the active slope and whether it came from NVS:
  `[cal] slope=0.009557000 quad=0 (calibrated)`.
- The calibration lives in NVS, so it survives reboots and OTA updates. It is
  **not** in the firmware image — reflashing does not erase it, and a fresh
  board will be uncalibrated until you run this.
- Re-run it if the scale is moved somewhere with a meaningfully different
  gravity (a different city or altitude), or if the pad is ever disassembled.
