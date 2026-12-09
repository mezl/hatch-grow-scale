# Hardware-in-the-loop tests

    tools/hil.py suite tools/hil --outdir /tmp/hil --sheet /tmp/hil/all.png

## The panel has to be running a HIL build

The scale in the house runs `esp-appv8-ota-nohil`, which compiles these
endpoints out entirely -- no key check to get past, no `/hil/` route at all,
and `/hil/shot` just serves the live-weight page like any other unknown path.
A suite run against it fails on the first capture with HTML where a
framebuffer should be. Flash the harness in, run, flash it back out:

    pio run -e esp-appv8-ota       -t upload      # harness in
    tools/hil.py suite tools/hil --outdir /tmp/hil
    pio run -e esp-appv8-ota-nohil -t upload      # harness out

Give it the IP, not the mDNS name. `hatch-grow.local` resolves most of the
time and then does not, and a resolver failure mid-script surfaces as a
`RETRY` -- after which the next tap is the first press following a replayed
gesture and gets swallowed, so the script fails somewhere unrelated to the
cause:

    HIL_HOST=hatch-grow.local tools/hil.py suite tools/hil --outdir /tmp/hil

Leaving it in is not a neutral choice. `/hil/tap` injects touches and
`/hil/shot` hands out the framebuffer, both to anyone on the LAN who has the
key, and the key sits in plaintext in the image.

Each `.hil` script drives the real panel over HTTP and asserts on what comes
back. They exist because the golden suite stops at LVGL. It cannot see that the
screen is running at six frames a second, that a tap landed in the 6 px gap
between two rows, or that the first press after a scroll is swallowed -- all
three were real, all three shipped past a green golden run, and all three were
found here.

## Commands

    tab    I N                 tab I of N VISIBLE tabs, I counting from ZERO
                               (the visibility mask on More decides N; this
                               device currently shows five, so More is `4 5`)
    tap    X Y [ms]
    swipe  X1 Y1 X2 Y2 [ms]
    wait   MS
    shot   PATH                saves, and becomes the baseline for `changed`
    reset  [I N]               close sheets; with I N also park on More/Setup
                               scrolled to the top
    expect sheet | nosheet
    expect color X Y W H RRGGBB [tol]      mean colour of a box
    expect changed [minpx] | unchanged [minpx]      vs the last `shot`

Colours are bare hex: `#` starts a comment, and `#00A899` silently lost its
argument the first time round.

## Rules these scripts follow

**Nothing commits.** No script taps Save, Record or Tare. Saving Wi-Fi or the
broker reboots the device; Record and Tare write the baby's log. Every flow
goes in, looks, and leaves by Close. The keyboard is reached through the broker
form's Host field, never by tapping a Wi-Fi row -- an OPEN network saves and
reboots on the tap, with no keyboard and no confirmation, and which row is open
changes between scans.

**Navigate, then prove it, then tap.** A failed `expect` aborts the script and
resets the panel. An early run assumed it was on the More tab, was actually on
Scale, and pressed Record. It did nothing only because the pad was empty.

**Never start a drag on a slider or a checkbox.** A drag beginning on
`lv_slider` is a slider drag, not a scroll. The General sub-page carries two
sliders and five checkboxes, so these scripts scroll the Setup page -- four
inert rows where only the 150 px buttons react, and only to a click -- and
never scroll General. A session that ignored this moved the screen brightness
and had to measure the knob position to put it back.

**Coordinates are measured, not derived.** `hil.py shot --grid` overlays a
ruler; `hil.py rows` prints the white card bands down a column. The layout
arithmetic in ui8.c is right, but reading a position off it by hand is not:
the Setup rows are at y=131/185/238, not the 124/178/232 the constants suggest.

**One gesture at a time.** The firmware queue holds a single gesture, so a
second one sent while the first is playing replaces it and LVGL never sees a
release between them -- the two then act as one drag. `hil.py` waits out each
gesture before returning, so scripts cannot write that by accident.

## This device

The tab mask leaves FIVE tabs on (Scale / Growth / Weights / Tare / More), so
`tab 4 5` is the More button and `reset 4 5` parks there. A stock device shows
seven and would need `tab 6 7`. This said FOUR until Growth was switched on,
and the scripts written against it still passed -- `tab 3 4` lands on More's
button by arithmetic accident at five tabs, not by being right.

Useful coordinates, all measured:

| | |
|---|---|
| More sub-page pills | Setup (85, 72), General (246, 72); probe the LEFT EDGE at x=18 / x=176, because the white label drags a whole-pill average to #2bb6aa |
| Setup row buttons | Wi-Fi (400, 131), Scale (400, 185), Broker (400, 238); Baby is the fourth and needs a scroll |
| Every sheet's Close | (422, 32) |
| Scan again | (306, 32) — 120 px button |
| Find on network | (281, 32) — 170 px button |
| Broker form fields | Host (240, 103), Username (240, 153), Password (240, 203) |

## The interlock

This panel is not a test rig. It is the scale a baby is weighed on, and an
injected tap has no idea what is underneath it.

On 2026-10-27 at 7:38 PM a reproduction loop pressed **Record** while somebody
was weighing the baby. The script believed it was on the Settings tab tapping
"change Wi-Fi" at (400,124); the panel was on the Scale tab, where that pixel
is the Record button. It wrote a real entry into the weight log. Nothing in
the harness could have noticed.

So the panel now refuses. `hilBusy()` in `app8.cpp` answers two questions:

| condition | threshold | why |
|---|---|---|
| weight on the pad | `> 200 g` | a nappy is 24 g, a baby is 5000 |
| a real finger recently | `< 5 s` | `axs_read()` only sees real touches; an injected gesture never reaches it |

`hilBusy()` returns one word (`weight`, `touch`) so it survives the
whitespace-split parsing on both sides. `/hil/tap` and `/hil/swipe` answer
**409 `busy=<word>`** when either is true, and `hil.py`
turns that into `PanelInUse`, which stops the whole run -- not just the
script. `hil.py` also calls `/hil/stat` before the suite and before every
script, so the common case aborts before anything is sent at all.

`force=1` bypasses it. Nothing in `hil.py` ever sends it; it is there for a
person standing at the panel who knows what is on the pad.

## Gestures are de-duplicated

A LAN round trip to this device is ~170 ms and can stall for seconds: modem
sleep is on permanently so BLE and Wi-Fi can coexist. A reply can therefore go
missing after the request has already been acted on, and `call()` retries.

Every gesture carries `seq=`, and the panel ignores a repeat of the one it
just played. Without it a retried Close shut the keyboard AND the form
underneath, and the assertion above it reported "no sheet" as though the UI
were broken.

## /hil/stat

    seq= gest= played= g= touch= touchage= idle= lcd= heap= busy=

`played` counts points actually reported to LVGL, so a lost tap ("the panel
never played it") can be told apart from a dead button ("it played it and
nothing happened"). Those two produce the same screenshot and are not the
same bug.
