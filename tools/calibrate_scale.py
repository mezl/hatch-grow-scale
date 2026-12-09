#!/usr/bin/env python3
"""Calibrate the ESP scale's counts-to-grams slope against known masses.

    tools/calibrate_scale.py                      # guided run, hatch-grow.local
    tools/calibrate_scale.py --host hatch-grow.local
    tools/calibrate_scale.py --show               # print the device's current cal
    tools/calibrate_scale.py --clear              # back to the built-in default

WHY THIS EXISTS. The firmware shipped with `SLOPE = 0.009481` hardcoded and no
record of where that number came from. DynWeigh gets the error from a MOVING
baby down to ~3 g, but a 1% error in the slope is 39 g at 3900 g — the span was
always the bigger error, and nobody had ever checked it.

WHERE THE REFERENCE MASSES COME FROM. You do not need certified weights. Use a
coffee scale to MAKE masses rather than to compare readings:

  1. Put a sealable bottle on the coffee scale and tare it.
  2. Fill with water until it reads exactly 1000.0 g. Cap it. Label it.
  3. Repeat. Four bottles cover 1000-4000 g by stacking, which spans a baby,
     even though the coffee scale itself only reaches 2 kg.

Seal them: an open container loses about a gram to evaporation over a session.
A coffee scale at +/-0.1 g on 1 kg is 0.01%, and even a +/-1 g one is 0.1% —
both far inside the ~1% we are chasing, so this is good enough and costs
nothing. The chain is traceable to your coffee scale, not to a national
standard; for weighing a baby at home that is the right trade.

Rice or sand work too and do not evaporate, but water is easier to hit an exact
number with.

WHAT IT MEASURES. Grams are fitted as

    grams = d*slope + d*d*quad,     d = (raw counts - zero counts)

`quad` stays 0 unless the residuals show real curvature, so a linear cell keeps
exactly the behaviour it had. The fit is reported with per-point residuals in
grams, because the residuals — not r^2 — are what tell you whether to trust it.
"""
import argparse
import re
import socket
import sys
import time

DEFAULT_HOST = "hatch-grow.local"
PORT = 2323
# The device samples for 6 s per 'cal'; allow for a slow link on top.
CAL_TIMEOUT = 25.0


class Device:
    """Line-oriented client for the firmware's log port."""

    def __init__(self, host, port=PORT, tries=6):
        self.host = host
        # The 2.4 GHz link at the scale drops constantly (see
        # docs/POWER_AND_STABILITY.md); a single failed connect means nothing.
        last = None
        for i in range(tries):
            try:
                self.sock = socket.create_connection((host, port), timeout=15)
                break
            except OSError as e:
                last = e
                if i + 1 < tries:
                    print("  connect failed (%s), retrying %d/%d..." % (e, i + 1, tries))
                    time.sleep(3)
        else:
            raise last
        self.sock.settimeout(1.0)
        self.buf = ""
        time.sleep(1.0)        # let the device finish accepting and print its banner

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass

    def send(self, line):
        self.sock.sendall((line + "\n").encode())

    def lines(self, deadline):
        """Yield lines until `deadline`. The link to the scale is lossy, so a
        read timeout is normal and must not end the wait."""
        while time.time() < deadline:
            try:
                chunk = self.sock.recv(4096).decode("utf8", "replace")
            except socket.timeout:
                continue
            except OSError:
                return
            if not chunk:
                return
            self.buf += chunk
            while "\n" in self.buf:
                line, self.buf = self.buf.split("\n", 1)
                yield line.rstrip("\r")

    def wait_for(self, pattern, timeout, send=None):
        rx = re.compile(pattern)
        if send:
            self.send(send)
        for line in self.lines(time.time() + timeout):
            m = rx.search(line)
            if m:
                return m
        return None


def sample(dev, label):
    """One 'cal' burst -> (mean_counts, sd_counts, n)."""
    m = dev.wait_for(
        r"\[cal\] n=(\d+) mean=([\d.]+) sd=([\d.]+) min=(\d+) max=(\d+)",
        CAL_TIMEOUT,
        send="cal",
    )
    if not m:
        print("    no reading — is the scale linked (BLE) and the link up?")
        return None
    n, mean, sd = int(m.group(1)), float(m.group(2)), float(m.group(3))
    span = int(m.group(5)) - int(m.group(4))
    print("    %-14s mean=%10.1f counts   sd=%6.1f   n=%d   spread=%d" % (label, mean, sd, n, span))
    return mean, sd, n


def fit(points, quad=False):
    """Least squares of grams against counts-delta. Returns (slope, quad, residuals)."""
    # Zero is the reading with nothing on the pad; everything is relative to it,
    # which is what the firmware's tare does at runtime too.
    zero = points[0][1]
    xs = [c - zero for _, c in points]
    ys = [g for g, _ in points]
    if quad:
        # Normal equations for y = a*x + b*x^2 (no intercept: 0 g must read 0).
        sxx = sum(x * x for x in xs)
        sxxx = sum(x ** 3 for x in xs)
        sxxxx = sum(x ** 4 for x in xs)
        sxy = sum(x * y for x, y in zip(xs, ys))
        sxxy = sum(x * x * y for x, y in zip(xs, ys))
        det = sxx * sxxxx - sxxx * sxxx
        if abs(det) < 1e-9:
            return None
        a = (sxy * sxxxx - sxxy * sxxx) / det
        b = (sxx * sxxy - sxxx * sxy) / det
    else:
        sxx = sum(x * x for x in xs)
        sxy = sum(x * y for x, y in zip(xs, ys))
        if sxx == 0:
            return None
        a, b = sxy / sxx, 0.0
    resid = [y - (a * x + b * x * x) for x, y in zip(xs, ys)]
    return a, b, resid


def report(points, slope, quad, resid, title):
    print("\n  %s" % title)
    print("    slope = %.9f g/count" % slope)
    if quad:
        print("    quad  = %.6g g/count^2" % quad)
    print("    %10s %12s %10s" % ("known g", "counts", "resid g"))
    for (g, c), r in zip(points, resid):
        print("    %10.1f %12.1f %+10.2f" % (g, c, r))
    worst = max(abs(r) for r in resid)
    print("    worst residual: %.2f g" % worst)
    return worst


def main():
    ap = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    ap.add_argument("--host", default=DEFAULT_HOST)
    ap.add_argument("--show", action="store_true", help="print the stored calibration and exit")
    ap.add_argument("--clear", action="store_true", help="erase it, back to the built-in default")
    ap.add_argument("--repeat", type=int, default=1, help="bursts to average per mass (default 1)")
    ap.add_argument("--check", action="store_true",
                    help="VERIFY the current calibration against known masses; writes nothing")
    a = ap.parse_args()

    try:
        dev = Device(a.host)
    except OSError as e:
        sys.exit("cannot reach %s:%d (%s). The scale's wifi is flaky; try again." % (a.host, PORT, e))

    try:
        if a.show:
            m = dev.wait_for(r"\[cal\] slope=.*", 15, send="calshow")
            print(m.group(0) if m else "no answer")
            return
        if a.clear:
            m = dev.wait_for(r"\[cal\] cleared.*", 15, send="calclear")
            print(m.group(0) if m else "no answer")
            return

        m = dev.wait_for(r"\[cal\] slope=.*", 15, send="calshow")
        print("device: %s" % (m.group(0) if m else "(no answer to calshow)"))
        print(__doc__.split("WHERE THE REFERENCE MASSES")[1].split("WHAT IT MEASURES")[0].rstrip())
        print("\nEnter each known mass in grams. Blank line when done (need 3+ including zero).")
        print("Keep the pad still during each 6 s burst, and do not lean on the table.\n")

        points = []
        # Zero first: everything is measured relative to the empty pad.
        input("  [1] EMPTY the pad completely, then press Enter...")
        got = sample(dev, "empty")
        if not got:
            sys.exit("no baseline reading; aborting")
        points.append((0.0, got[0]))

        while True:
            raw = input("\n  [%d] mass in grams (blank = done): " % (len(points) + 1)).strip()
            if not raw:
                break
            try:
                grams = float(raw)
            except ValueError:
                print("    not a number")
                continue
            if grams <= 0:
                print("    must be positive; the empty pad is already recorded")
                continue
            input("      place %.1f g on the pad, then press Enter..." % grams)
            runs = [sample(dev, "%.0f g" % grams) for _ in range(a.repeat)]
            runs = [r for r in runs if r]
            if not runs:
                print("    skipped")
                continue
            points.append((grams, sum(r[0] for r in runs) / len(runs)))

        if len(points) < 3:
            sys.exit("\nneed at least two masses plus the empty pad; nothing written")

        if a.check:
            # Verify-only. Scores the calibration the device is ALREADY using,
            # which is the mode for a periodic re-check, or for comparing
            # against the paediatrician's scale using the baby as the mass.
            m = dev.wait_for(r"\[cal\] slope=([\d.]+) quad=([-\d.e+]+)", 15, send="calshow")
            if not m:
                sys.exit("could not read the device's calibration")
            slope, quad = float(m.group(1)), float(m.group(2))
            zero = points[0][1]
            print("\n  CHECK against the calibration now in use (slope=%.9f)" % slope)
            print("    %10s %12s %10s %8s" % ("known g", "counts", "reads g", "error g"))
            worst = 0.0
            for g, c in points:
                d = c - zero
                reads = d * slope + d * d * quad
                err = reads - g
                worst = max(worst, abs(err))
                print("    %10.1f %12.1f %10.1f %+8.2f" % (g, c, reads, err))
            print("    worst error: %.2f g" % worst)
            if points[-1][0] > 0:
                print("    i.e. %.2f%% of the largest mass tested" % (100 * worst / points[-1][0]))
            return

        lin = fit(points, quad=False)
        worst_lin = report(points, lin[0], 0.0, lin[2], "LINEAR FIT")

        slope, quad = lin[0], 0.0
        qf = fit(points, quad=True) if len(points) >= 4 else None
        if qf:
            worst_q = report(points, qf[0], qf[1], qf[2], "QUADRATIC FIT")
            # Only accept curvature if it genuinely halves the worst residual;
            # otherwise it is fitting noise, and a straight line is honest.
            if worst_q < worst_lin * 0.5:
                print("\n    -> curvature is real (worst %.2f -> %.2f g); using the quadratic"
                      % (worst_lin, worst_q))
                slope, quad = qf[0], qf[1]
            else:
                print("\n    -> no real curvature; keeping the linear fit")

        from_default = slope / 0.009481 - 1.0
        print("\n  built-in default 0.009481 -> new %.9f  (%+.2f%%)" % (slope, from_default * 100))
        print("  at 3900 g that default was off by about %.0f g" % abs(from_default * 3900))

        if input("\n  write this to the device? [y/N] ").strip().lower() != "y":
            print("  not written")
            return
        cmd = "calset %.9f %.6g" % (slope, quad)
        m = dev.wait_for(r"\[cal\] (stored|REFUSED).*", 15, send=cmd)
        print("  %s" % (m.group(0) if m else "no answer — check with --show"))
    finally:
        dev.close()


if __name__ == "__main__":
    main()
