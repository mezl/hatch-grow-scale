# Pre-build hook: neutralize LVGL's ARM Helium/NEON assembly on the Xtensa (ESP32) target.
# LVGL 9 ships .S files under draw/sw/blend/{helium,neon}/ that #include C headers *before*
# their `#if ...__ARM_FEATURE_MVE...` guard, so the Xtensa assembler chokes on them even though
# the actual asm body is guarded out. PlatformIO's LDF compiles every source in the lib, so we
# replace those .S files with an empty stub. (Runs each build; safe/no-op once emptied.)
Import("env")  # noqa: F821
import os
import glob

lvgl = os.path.join(env.subst("$PROJECT_LIBDEPS_DIR"), env.subst("$PIOENV"), "lvgl")
stub = "/* emptied by skip_lvgl_asm.py: ARM asm unsupported on Xtensa */\n"
count = 0
for sub in ("helium", "neon"):
    for f in glob.glob(os.path.join(lvgl, "src", "draw", "sw", "blend", sub, "*.S")):
        try:
            if os.path.getsize(f) > len(stub) + 4:  # not already stubbed
                with open(f, "w") as fh:
                    fh.write(stub)
                count += 1
        except OSError as e:
            print("skip_lvgl_asm: %s" % e)
if count:
    print("skip_lvgl_asm: emptied %d ARM .S file(s) for Xtensa build" % count)
