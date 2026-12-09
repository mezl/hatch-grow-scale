#!/usr/bin/env python3
"""Drive the Hatch Grow panel over the network: screenshot it, tap it, swipe it.

The simulator renders the same ui8.c the firmware does, which is why the golden
suite is worth anything -- but it stops at LVGL. It cannot tell you that the
panel runs at six frames a second with a sheet up, that a touch landed 20 px
from where the row is drawn, or that a CJK SSID comes back as boxes on the real
font. This talks to the hardware instead.

    hil.py shot out.png                 what the panel is showing, right now
    hil.py tap 420 60                   press and release at a logical pixel
    hil.py swipe 240 260 240 80         drag (scrolling is a real interaction now)
    hil.py seq script.hil               a scripted run, with captures

Coordinates are the 480x320 logical screen, the same ones ui8.c lays out in, so
a position read off a golden image is directly tappable.

Needs `#define HIL_KEY "..."` in firmware/include/secrets.h (or $HIL_KEY). With
no key the firmware refuses every endpoint -- this is remote control of a device
that holds Wi-Fi credentials, and it fails closed.
"""
import argparse
import array
import os
import re
import shlex
import subprocess
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

from PIL import Image, ImageDraw

W, H = 480, 320          # logical screen, as ui8.c sees it
FBW, FBH = 320, 480      # the canvas framebuffer, in its native orientation

HERE = os.path.dirname(os.path.abspath(__file__))
SECRETS = os.path.join(HERE, "..", "firmware", "include", "secrets.h")


def hil_key():
    k = os.environ.get("HIL_KEY")
    if k:
        return k
    try:
        with open(SECRETS, encoding="utf-8") as f:
            m = re.search(r'#define\s+HIL_KEY\s+"([^"]*)"', f.read())
        if m and m.group(1):
            return m.group(1)
    except OSError:
        pass
    sys.exit('hil: no key. Add  #define HIL_KEY "something"  to '
             "firmware/include/secrets.h, reflash, or set $HIL_KEY.")


class HilNetError(Exception):
    """The panel did not answer. Transient on a marginal link, so callers
    retry -- and a script gives up rather than taking the whole suite with
    it, which is what one reset-by-peer used to do three scripts in."""


class PanelInUse(Exception):
    """Somebody is using the scale. This stops EVERYTHING, not just the
    current script: the panel weighs a baby, and a harness that keeps
    injecting taps while a person is holding one is not a harness, it is a
    hazard. On 2026-10-27 a reproduction loop pressed Record at 7:38 PM
    because the script believed it was on the Settings tab while the Scale
    tab was up with the baby on the pad. It wrote a real record."""


_seq = int(time.time()) % 1000000 * 100   # unique per run, monotonic within it


def next_seq():
    global _seq
    _seq += 1
    return _seq


def call(host, path, tries=3, **q):
    q["k"] = hil_key()
    url = "http://%s/hil/%s?%s" % (host, path, urllib.parse.urlencode(q))
    last = None
    for attempt in range(tries):
        try:
            with urllib.request.urlopen(url, timeout=25) as r:
                return r.read()
        except urllib.error.HTTPError as e:
            body = e.read().decode("ascii", "replace")
            if e.code == 409:          # the panel's own interlock said no
                raise PanelInUse(body)
            sys.exit("hil: %s -> %d %s" % (path, e.code, body))
        except OSError as e:
            last = e
            if attempt < tries - 1:
                # Loud, because a silent retry is not harmless here: if the
                # request landed and only the reply was lost, the panel has
                # already played that gesture and the retry plays it twice.
                print("      RETRY %s (%s)" % (path, e))
                time.sleep(0.8)
    raise HilNetError("cannot reach %s (%s)" % (host, last))


def gesture(host, path, ms, **q):
    """Queue a gesture and wait for it to finish.

    The firmware's queue holds ONE gesture: a second one sent while the first
    is still playing replaces it, and LVGL never sees a release between them,
    so the two run together as a single drag. Waiting here means a script
    cannot accidentally write that, and `tap` right after `swipe` means what
    it says. The firmware adds ~60 ms to the first and last point of a swipe.
    """
    # seq lets the panel ignore a replay. call() retries on a dropped reply,
    # and a retried tap used to be played twice -- one Close that shut the
    # keyboard and then the form underneath it.
    call(host, path, ms=ms, seq=next_seq(), **q)
    time.sleep(ms / 1000.0 + 0.25)


class NotAHilBuild(Exception):
    """The panel is running the production image (esp-appv8-ota-nohil), which
    compiles these endpoints out: /hil/anything falls through to the ordinary
    live-weight page, so the reply is HTML. Worth its own error, because the
    alternative is parsing that page into a dict, finding no `busy` key in it,
    reading the default "no", and driving a panel nobody checked."""


def stat(host):
    """What the panel says about itself: counters, weight, last real touch."""
    body = call(host, "stat").decode("ascii", "replace")
    # Only the live page proves the endpoints are gone. Anything ELSE that is
    # not a stat line -- a truncated read, an empty body, a 403 -- is this
    # link being itself, and saying "not a HIL build" about a transient would
    # send the reader off to reflash a panel that was fine.
    if "<html" in body.lower() or "<!doctype" in body.lower():
        raise NotAHilBuild(
            "%s is not running a HIL build -- /hil/stat answered with the live "
            "page. Flash it with:  pio run -e esp-appv8-ota -t upload" % host)
    if "seq=" not in body:
        raise HilNetError("/hil/stat answered %r, which is not a stat line" % body[:60])
    out = {}
    for kv in body.split():
        k, _, v = kv.partition("=")
        out[k] = v
    return out


def guard(host, where=""):
    """Refuse to drive a panel somebody is using. Called before every script
    and before every gesture, because a baby can land on the pad between
    two lines of a script -- which is exactly what happened."""
    try:
        st = stat(host)
    except HilNetError:
        return                      # unreachable is the caller's problem
    why = st.get("busy", "no")
    if why != "no":
        raise PanelInUse("%s (%s g on the pad, last real touch %s ms ago)%s" % (
            {"weight": "there is something on the scale",
             "touch": "somebody just touched the panel"}.get(why, why),
            st.get("g", "?"), st.get("touchage", "?"),
            " at " + where if where else ""))


def unrle(buf, want):
    """4-byte records: uint16 count, uint16 pixel, both little-endian."""
    rec = array.array("H")
    rec.frombytes(buf)
    if sys.byteorder == "big":
        rec.byteswap()
    out = array.array("H")
    for i in range(0, len(rec) - 1, 2):
        out.extend(array.array("H", [rec[i + 1]]) * rec[i])
    if len(out) * 2 != want:
        return None
    return out


def grab(host, tries=3):
    want = FBW * FBH * 2
    px = None
    for attempt in range(tries):
        try:
            buf = call(host, "shot")
        except SystemExit:
            raise
        except Exception as e:                      # IncompleteRead and friends
            if attempt == tries - 1:
                raise HilNetError("screenshot failed after %d tries (%s)" % (tries, e))
            time.sleep(0.5)
            continue
        # The firmware run-length codes the frame unless asked not to; a raw
        # one is exactly `want` bytes, anything shorter is RLE.
        if len(buf) == want:
            px = array.array("H"); px.frombytes(buf)
            if sys.byteorder == "big": px.byteswap()
        elif len(buf) % 4 == 0:
            px = unrle(buf, want)
        if px is not None:
            break
        if attempt == tries - 1:
            raise HilNetError("bad frame, %d bytes (wanted %d raw or a whole "
                              "number of RLE records)" % (len(buf), want))
        time.sleep(0.5)
    out = bytearray(len(px) * 3)
    for i, v in enumerate(px):
        out[3 * i]     = ((v >> 11) & 0x1F) * 255 // 31
        out[3 * i + 1] = ((v >> 5) & 0x3F) * 255 // 63
        out[3 * i + 2] = (v & 0x1F) * 255 // 31
    img = Image.frombytes("RGB", (FBW, FBH), bytes(out))
    # rotation 1: the firmware writes logical (x, y) to fb[x * 320 + 319 - y],
    # so the native buffer is the screen transposed and flipped. Undo both.
    return img.transpose(Image.TRANSPOSE).transpose(Image.FLIP_TOP_BOTTOM)


def overlay_grid(img, step=40):
    """A coordinate ruler on top of a capture. Tap targets on this panel are
    44 px, so reading one off a screenshot to within a few pixels is enough --
    and far more reliable than deriving it from the layout constants, which is
    how the first script ended up tapping the wrong tab."""
    g = img.convert("RGB")
    d = ImageDraw.Draw(g)
    for x in range(0, W, step):
        d.line([(x, 0), (x, H)], fill=(255, 0, 255) if x % (step * 2) == 0 else (255, 160, 255))
        d.text((x + 2, 2), str(x), fill=(255, 0, 255))
    for y in range(0, H, step):
        d.line([(0, y), (W, y)], fill=(255, 0, 255) if y % (step * 2) == 0 else (255, 160, 255))
        d.text((2, y + 2), str(y), fill=(255, 0, 255))
    return g


def cmd_shot(a):
    img = grab(a.host)
    if a.grid:
        img = overlay_grid(img)
    img.save(a.out)
    print("%s  %dx%d%s" % (a.out, img.width, img.height, "  (grid)" if a.grid else ""))


def cmd_rows(a):
    """Print the white card bands down a column. Rows, keys and buttons on this
    UI are all white on CLR_BG, so this turns "where is the second field" into
    a measurement instead of squinting at a screenshot -- which is how a run
    once tapped the 6 px gap between two rows and reported the screen dead."""
    img = grab(a.host)
    run = None
    print("white bands at x=%d:" % a.x)
    for y in range(img.height):
        r, g, b = img.getpixel((a.x, y))
        white = r > 245 and g > 245 and b > 245
        if white and run is None:
            run = y
        elif not white and run is not None:
            if y - run >= a.min:
                print("  y %3d..%3d  centre %3d  h=%d" % (run, y - 1, (run + y - 1) // 2, y - run))
            run = None
    if run is not None and img.height - run >= a.min:
        print("  y %3d..%3d  centre %3d" % (run, img.height - 1, (run + img.height - 1) // 2))


def cmd_tap(a):
    guard(a.host, "tap")
    gesture(a.host, "tap", a.ms, x=a.x, y=a.y)
    print("tap %d,%d" % (a.x, a.y))


def cmd_swipe(a):
    guard(a.host, "swipe")
    gesture(a.host, "swipe", a.ms, x1=a.x1, y1=a.y1, x2=a.x2, y2=a.y2)
    print("swipe %d,%d -> %d,%d" % (a.x1, a.y1, a.x2, a.y2))


# ---------------------------------------------------------------- assertions
# A screenshot of a live device is never byte-identical twice: the clock moves,
# the weight jitters. So the checks below are about STRUCTURE -- is a sheet up,
# is that pill selected, did anything change at all -- which is what the bugs
# were actually about. Nothing here compares a whole frame to a stored one.

def luma(px):
    return 0.299 * px[0] + 0.587 * px[1] + 0.114 * px[2]


def mean_box(img, x, y, w, h):
    box = img.crop((x, y, x + w, y + h))
    n = box.width * box.height
    acc = [0, 0, 0]
    for p in box.getdata():
        acc[0] += p[0]; acc[1] += p[1]; acc[2] += p[2]
    return tuple(c / n for c in acc)


def card_bands(img, x=300, lo=36, hi=64, top=60):
    """How many list rows are on screen, by counting white bands down a column.

    Positional colour probes were too brittle for this: "is there a row at
    y=110" depends on how tall the two caption lines above the list happen to
    render, and the answer differs between a cold scan and a warm cache. What
    a test actually wants to say is "the list is not empty", so count cards.
    x=300 is inside every card and clear of both the name and the bars, and
    the scan starts below the header -- Close and Scan again are white pills
    exactly one card tall, so without that an EMPTY list counted as one row.
    """
    n, run = 0, None
    for y in range(top, img.height):
        r, g, b = img.getpixel((x, y))
        white = r > 245 and g > 245 and b > 245
        if white and run is None:
            run = y
        elif not white and run is not None:
            if lo <= y - run <= hi:
                n += 1
            run = None
    if run is not None and lo <= img.height - run <= hi:
        n += 1
    return n


def sheet_is_up(img):
    """Every sheet is a full-screen panel on lv_layer_top() in CLR_BG, so it
    covers the teal top bar. Nothing else on this device puts a light band
    across the top sixteen rows -- the tab bar at the BOTTOM is no good as a
    tell, because the forms pin a full-width teal Save button over it."""
    return luma(mean_box(img, 0, 2, W, 16)) > 175


def frames_differ(a, b, minpx=100, thresh=16):
    """Ignores the top bar: the clock and the live weight are always moving."""
    pa, pb = a.crop((0, 36, W, H)).getdata(), b.crop((0, 36, W, H)).getdata()
    n = (H - 36) * W
    bad = 0
    for x, y in zip(pa, pb):
        if abs(x[0] - y[0]) > thresh or abs(x[1] - y[1]) > thresh or abs(x[2] - y[2]) > thresh:
            bad += 1
    return bad > minpx, bad, n


class Aborted(Exception):
    pass


class Run:
    def __init__(self, host, outdir):
        self.host, self.outdir = host, outdir
        self.prev = None          # the last `shot`, the baseline for `changed`
        self.cached = None        # the last frame fetched, if nothing has moved
        self.shots = []
        self.fails = []

    def stale(self):
        """Anything that can change the screen drops the cached frame."""
        self.cached = None

    def frame(self):
        # A frame is 307 KB and the panel stops rendering while it is sent, so
        # three `expect`s in a row on one screen used to cost three captures
        # and several seconds. Consecutive checks reuse one.
        if self.cached is None:
            self.cached = grab(self.host)
        return self.cached

    def save(self, path):
        if not os.path.isabs(path):
            path = os.path.join(self.outdir, path)
        d = os.path.dirname(path)
        if d:
            os.makedirs(d, exist_ok=True)
        self.stale()
        img = self.frame()
        img.save(path)
        self.shots.append(path)
        self.prev = img
        return img

    def check(self, where, ok, what):
        if ok:
            print("      ok   %s" % what)
            return
        # Ask before blaming the UI. A person picking the scale up mid-script
        # fails the next assertion for reasons that have nothing to do with
        # the code, and reporting that as FAIL sends somebody off to debug a
        # screen that was behaving perfectly. guard() raises PanelInUse here,
        # which stops the run instead of filing a fiction.
        guard(self.host, where)
        print("      FAIL %s" % what)
        self.fails.append("%s: %s" % (where, what))
        # Keep the evidence. Without this a failure is a sentence about a
        # screen nobody can look at any more.
        try:
            path = os.path.join(self.outdir, "FAIL_%s.png" % where.replace(":", "_"))
            os.makedirs(self.outdir, exist_ok=True)
            self.frame().save(path)   # the very frame the check read
            print("           frame: %s" % path)
        except Exception:
            pass
        # Abort the script. On a panel whose Scale tab has Record and Tare on
        # it, carrying on after "I am not where I thought I was" means tapping
        # blind at real buttons -- which is how a run once pressed Record. A
        # failed expectation is a stop, not a note.
        raise Aborted(what)

    def expect(self, where, args):
        kind = args[0]
        # changed/unchanged ask "is it different BY NOW", so they always take a
        # fresh frame. Reusing the cached one made the check answer about the
        # moment the previous expect ran instead -- which, right after a tap
        # that raises the keyboard, is a frame the keyboard is not in yet.
        if kind in ("changed", "unchanged"):
            self.stale()
        img = self.frame()
        if kind == "sheet":
            self.check(where, sheet_is_up(img), "a sheet is up")
        elif kind == "nosheet":
            self.check(where, not sheet_is_up(img), "no sheet (tab bar reachable)")
        elif kind == "color":
            x, y, w, h = (int(v) for v in args[1:5])
            # Bare hex, no leading '#': '#' starts a comment on these lines,
            # and "expect color ... #00A899" silently lost its argument.
            want = args[5].lstrip("#")
            tol = int(args[6]) if len(args) > 6 else 24
            wr, wg, wb = (int(want[k:k + 2], 16) for k in (0, 2, 4))
            gr, gg, gb = mean_box(img, x, y, w, h)
            ok = abs(gr - wr) <= tol and abs(gg - wg) <= tol and abs(gb - wb) <= tol
            self.check(where, ok, "box %d,%d %dx%d is #%s (got %02x%02x%02x)"
                       % (x, y, w, h, want, int(gr), int(gg), int(gb)))
        elif kind == "rows":
            want = int(args[1]) if len(args) > 1 else 1
            got = card_bands(img)
            self.check(where, got >= want, "at least %d list row(s) (saw %d)"
                       % (want, got))
        elif kind in ("changed", "unchanged"):
            # Measured against the last `shot`, not the last `expect`, so the
            # reading is "has anything happened since that picture" -- put it
            # BEFORE the next shot, not after.
            if self.prev is None:
                self.check(where, False, "%s needs a previous shot" % kind)
            else:
                minpx = int(args[1]) if len(args) > 1 else 100
                diff, bad, n = frames_differ(self.prev, img, minpx)
                self.check(where, diff == (kind == "changed"),
                           "%s since the last shot (%d px, threshold %d)"
                           % (kind, bad, minpx))
        else:
            sys.exit("hil: %s: unknown expectation %r" % (where, kind))

    def reset(self, tab_i=None, tab_n=None):
        """Pin the panel to a known state, not merely a sheet-free one.

        Closing the sheets is not enough: the More tab remembers which
        sub-page you were on AND how far you had scrolled it, both on purpose.
        A suite whose first script scrolled the Setup page had every later
        script tapping a row that had moved -- they did not fail, they pressed
        the wrong thing, which on this device is the dangerous outcome.
        """
        ok = False
        for _ in range(4):
            self.stale()
            if not sheet_is_up(self.frame()):
                ok = True
                break
            gesture(self.host, "tap", 140, x=422, y=32)   # Close, on every sheet
            time.sleep(0.5)
        if not ok or tab_i is None:
            return ok
        gesture(self.host, "tap", 140, x=int((tab_i + 0.5) * W / tab_n), y=H - 21)
        time.sleep(0.5)
        gesture(self.host, "tap", 140, x=85, y=72)        # the Setup sub-page
        time.sleep(0.5)
        for _ in range(2):                                # ...scrolled to the top.
            gesture(self.host, "swipe", 400, x1=120, y1=130, x2=120, y2=270)
            time.sleep(0.4)
        self.stale()
        return not sheet_is_up(self.frame())


def run_script(host, path, outdir):
    r = Run(host, outdir)
    print("== %s" % os.path.basename(path))
    with open(path, encoding="utf-8") as f:
        for lineno, raw in enumerate(f, 1):
            line = raw.split("#", 1)[0].strip()
            if not line:
                continue
            args = shlex.split(line)
            op, args = args[0], args[1:]
            where = "%s:%d" % (os.path.basename(path), lineno)
            print("  %3d  %s" % (lineno, line))
            if op in ("tap", "tab", "swipe", "wait", "reset"):
                r.stale()
            try:
                if op == "tap":
                    gesture(host, "tap", int(args[2]) if len(args) > 2 else 140,
                            x=int(args[0]), y=int(args[1]))
                elif op == "tab":
                    # `tab I N` = the Ith of N visible tabs. lv_tabview splits
                    # the 480 px bar evenly between the tabs the mask leaves
                    # on, so this is the only honest way to name one: the
                    # device here shows four, a stock one shows seven.
                    i, n = int(args[0]), int(args[1])
                    gesture(host, "tap", 140, x=int((i + 0.5) * W / n), y=H - 21)
                elif op == "swipe":
                    gesture(host, "swipe", int(args[4]) if len(args) > 4 else 400,
                            x1=int(args[0]), y1=int(args[1]),
                            x2=int(args[2]), y2=int(args[3]))
                elif op == "wait":
                    time.sleep(int(args[0]) / 1000.0)
                elif op == "shot":
                    r.save(args[0])
                elif op == "expect":
                    r.expect(where, args)
                elif op == "reset":
                    if args:
                        r.check(where, r.reset(int(args[0]), int(args[1])),
                                "panel reset: no sheet, More/Setup, scrolled to top")
                    else:
                        r.check(where, r.reset(), "panel reset: no sheet up")
                else:
                    sys.exit("hil: %s: unknown command %r" % (where, op))
            except (Aborted, HilNetError) as e:
                if isinstance(e, HilNetError):
                    print("      LOST %s" % e)
                    r.fails.append("%s: %s" % (where, e))
                print("  -- aborted at line %d" % lineno)
                try:
                    r.reset()
                except (Aborted, HilNetError):
                    pass
                return r
            except (IndexError, ValueError) as e:
                sys.exit("hil: %s: bad arguments (%s): %s" % (where, e, line))
    return r


def contact_sheet(shots, out):
    if not shots:
        return
    cmd = (["montage", "-label", "%t"] + shots +
           ["-tile", "2x", "-geometry", "+8+8", "-background", "#222",
            "-fill", "white", "-pointsize", "16", out])
    try:
        subprocess.run(cmd, check=True)
        print("sheet: " + os.path.abspath(out))
    except (OSError, subprocess.CalledProcessError) as e:
        print("sheet: skipped (%s)" % e)


def cmd_seq(a):
    guard(a.host, os.path.basename(a.script))
    r = run_script(a.host, a.script, a.outdir)
    if a.sheet:
        contact_sheet(r.shots, a.sheet)
    if r.fails:
        print("\nFAILED %d:" % len(r.fails))
        for f in r.fails:
            print("  " + f)
        sys.exit(1)
    print("\nall expectations passed")


def cmd_suite(a):
    scripts = sorted(f for f in os.listdir(a.dir) if f.endswith(".hil"))
    if not scripts:
        sys.exit("hil: no .hil scripts in " + a.dir)
    allfails, allshots = [], []
    guard(a.host, "start of the suite")
    for name in scripts:
        # Re-checked per script, not once: the pad is empty when a suite
        # starts and that says nothing about four minutes later.
        guard(a.host, name)
        r = run_script(a.host, os.path.join(a.dir, name), a.outdir)
        allfails += r.fails
        allshots += r.shots
        print()
    if a.sheet:
        contact_sheet(allshots, a.sheet)
    print("== %d script(s), %d capture(s)" % (len(scripts), len(allshots)))
    if allfails:
        print("FAILED %d:" % len(allfails))
        for f in allfails:
            print("  " + f)
        sys.exit(1)
    print("ALL PASS")


def main():
    p = argparse.ArgumentParser(description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--host", default=os.environ.get("HIL_HOST", "hatch-grow.local"),
                   help="panel address (default $HIL_HOST or hatch-grow.local)")
    sub = p.add_subparsers(dest="cmd", required=True)

    s = sub.add_parser("shot", help="save what the panel is showing")
    s.add_argument("out", nargs="?", default="panel.png")
    s.add_argument("--grid", action="store_true",
                   help="overlay a coordinate ruler, for picking tap targets")
    s.set_defaults(func=cmd_shot)

    s = sub.add_parser("rows", help="measure the white card bands down a column")
    s.add_argument("--x", type=int, default=120)
    s.add_argument("--min", type=int, default=10, help="ignore bands thinner than this")
    s.set_defaults(func=cmd_rows)

    s = sub.add_parser("tap", help="press and release at a logical pixel")
    s.add_argument("x", type=int)
    s.add_argument("y", type=int)
    s.add_argument("--ms", type=int, default=140, help="how long to hold (>=60)")
    s.set_defaults(func=cmd_tap)

    s = sub.add_parser("swipe", help="drag from one point to another")
    s.add_argument("x1", type=int)
    s.add_argument("y1", type=int)
    s.add_argument("x2", type=int)
    s.add_argument("y2", type=int)
    s.add_argument("--ms", type=int, default=400)
    s.set_defaults(func=cmd_swipe)

    s = sub.add_parser("seq", help="run one script of taps, captures and checks")
    s.add_argument("script")
    s.add_argument("--outdir", default="/tmp/hil",
                   help="where relative shot paths land (default /tmp/hil)")
    s.add_argument("--sheet", help="tile the captures into one contact sheet")
    s.set_defaults(func=cmd_seq)

    s = sub.add_parser("suite", help="run every .hil script in a directory")
    s.add_argument("dir")
    s.add_argument("--outdir", default="/tmp/hil",
                   help="where relative shot paths land (default /tmp/hil)")
    s.add_argument("--sheet", help="tile every capture into one contact sheet")
    s.set_defaults(func=cmd_suite)

    a = p.parse_args()
    try:
        a.func(a)
    except PanelInUse as e:
        sys.exit("\nhil: STOPPED -- %s\n"
                 "     Somebody is using the scale. Nothing further was sent.\n"
                 "     Wait until the pad is clear, then run it again." % e)
    except NotAHilBuild as e:
        sys.exit("hil: " + str(e))
    except HilNetError as e:
        sys.exit("hil: " + str(e))


if __name__ == "__main__":
    main()
