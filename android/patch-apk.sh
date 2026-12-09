#!/usr/bin/env bash
# Patch the real Hatch Grow APK to talk to the local hatch-shim instead of the cloud:
#   1. redirect the api_url string resource -> your shim's URL
#   2. allow cleartext HTTP (targetSdk 34 blocks it by default)
#   3. rebuild (apktool) -> zipalign -> sign with the Android debug key
#
# Usage:
#   android/patch-apk.sh [SHIM_URL] [SOURCE_APK]
#   SHIM_URL   default http://homeassistant.local:8080   (where hatch_shim.py listens)
#   SOURCE_APK default ~/software/ha-hatch_grow_scale/Hatch+Grow_2.2.4_APKPure.apk
#
# Output: android/build/Hatch-Grow-local.apk  (install with: adb install -r <that>)
set -euo pipefail

SHIM_URL="${1:-http://homeassistant.local:8080}"
SRC_APK="${2:-$HOME/software/ha-hatch_grow_scale/Hatch+Grow_2.2.4_APKPure.apk}"

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
WORK="$HERE/build"
DEC="$WORK/decoded"
OUT="$WORK/Hatch-Grow-local.apk"
ALIGNED="$WORK/aligned.apk"
BT="$(ls -d "$HOME/Android/Sdk/build-tools/"* 2>/dev/null | sort -V | tail -1)"
ZIPALIGN="$BT/zipalign"
KS="$HOME/.android/debug.keystore"

command -v apktool  >/dev/null || { echo "apktool not found"; exit 1; }
command -v apksigner >/dev/null || { echo "apksigner not found"; exit 1; }
[ -x "$ZIPALIGN" ] || { echo "zipalign not found under $BT"; exit 1; }
[ -f "$SRC_APK" ] || { echo "source APK not found: $SRC_APK"; exit 1; }
[ -f "$KS" ] || { echo "debug keystore not found ($KS) — create one with keytool"; exit 1; }

echo "==> shim URL : $SHIM_URL"
echo "==> source   : $SRC_APK"
rm -rf "$DEC" "$OUT" "$ALIGNED"; mkdir -p "$WORK"

echo "==> [1/6] apktool decode"
apktool d -f -o "$DEC" "$SRC_APK" >/dev/null

echo "==> [2/6] redirect api_url -> $SHIM_URL"
STR="$DEC/res/values/strings.xml"
python3 - "$STR" "$SHIM_URL" <<'PY'
import re, sys
path, url = sys.argv[1], sys.argv[2]
s = open(path, encoding="utf-8").read()
s2 = re.sub(r'(<string name="api_url">)[^<]*(</string>)', r'\g<1>' + url + r'\g<2>', s)
assert s2 != s, "api_url string not found/replaced"
open(path, "w", encoding="utf-8").write(s2)
print("   api_url set")
PY

echo "==> [3/6] allow cleartext (network security config)"
mkdir -p "$DEC/res/xml"
cat > "$DEC/res/xml/network_security_config.xml" <<'XML'
<?xml version="1.0" encoding="utf-8"?>
<network-security-config>
    <!-- local hatch-shim is plain HTTP on the LAN -->
    <base-config cleartextTrafficPermitted="true">
        <trust-anchors>
            <certificates src="system" />
        </trust-anchors>
    </base-config>
</network-security-config>
XML
MAN="$DEC/AndroidManifest.xml"
python3 - "$MAN" <<'PY'
import re, sys
path = sys.argv[1]
s = open(path, encoding="utf-8").read()
# drop any existing overrides, then add ours to the <application ...> tag
s = re.sub(r'\s+android:networkSecurityConfig="[^"]*"', '', s)
s = re.sub(r'\s+android:usesCleartextTraffic="[^"]*"', '', s)
s = s.replace('<application ',
    '<application android:usesCleartextTraffic="true" '
    'android:networkSecurityConfig="@xml/network_security_config" ', 1)
open(path, "w", encoding="utf-8").write(s)
print("   manifest patched")
PY

echo "==> [3.5] BLE fix (auto-fresh): restart the app process on weigh re-entry"
# The scale connection is held by a singleton (ScaleManager) + RxAndroidBle v1's shared
# connection, and a stale one only reliably clears on process death. So make ScaleActivity
# relaunch the process fresh on RE-entry (a static marker + an intent flag guard so the first
# weigh and the just-restarted weigh proceed directly; only a repeat weigh restarts).
SCA="$(find "$DEC"/smali* -path '*com/hatchbaby/ui/ScaleActivity.smali' | head -1)"
python3 - "$SCA" <<'PY'
import re, sys
p = sys.argv[1]
s = open(p, encoding="utf-8").read()
if "hb-ble-fix3" in s:
    print("   already patched"); raise SystemExit

# 1) add a static marker field (JVM default = false)
anchor = '.field public static final RESUME_KEY:Ljava/lang/String; = "resumeKey"'
assert anchor in s, "RESUME_KEY field not found"
s = s.replace(anchor, anchor + "\n\n.field private static sHbFresh:Z", 1)

# 2) bump onCreate .locals 2 -> 3 (we need v0..v2)
m = re.search(r'(\.method protected onCreate\(Landroid/os/Bundle;\)V\n\s*\.locals )(\d+)', s)
assert m, "onCreate .locals not found"
locals_n = max(3, int(m.group(2)))
s = s[:m.start()] + m.group(1) + str(locals_n) + s[m.end():]

# 3) inject the restart guard right after super.onCreate()
guard = (
    "\n    # [hb-ble-fix3] auto-fresh: restart the process on weigh re-entry so BLE is always fresh\n"
    "    invoke-virtual {p0}, Lcom/hatchbaby/ui/ScaleActivity;->getIntent()Landroid/content/Intent;\n"
    "    move-result-object v0\n"
    "    const-string v1, \"HB_FRESH\"\n"
    "    const/4 v2, 0x0\n"
    "    invoke-virtual {v0, v1, v2}, Landroid/content/Intent;->getBooleanExtra(Ljava/lang/String;Z)Z\n"
    "    move-result v0\n"
    "    if-nez v0, :hb_mark\n"
    "    sget-boolean v0, Lcom/hatchbaby/ui/ScaleActivity;->sHbFresh:Z\n"
    "    if-eqz v0, :hb_mark\n"
    "    new-instance v0, Landroid/content/Intent;\n"
    "    const-class v1, Lcom/hatchbaby/ui/ScaleActivity;\n"
    "    invoke-direct {v0, p0, v1}, Landroid/content/Intent;-><init>(Landroid/content/Context;Ljava/lang/Class;)V\n"
    "    const v1, 0x10008000\n"
    "    invoke-virtual {v0, v1}, Landroid/content/Intent;->addFlags(I)Landroid/content/Intent;\n"
    "    const-string v1, \"HB_FRESH\"\n"
    "    const/4 v2, 0x1\n"
    "    invoke-virtual {v0, v1, v2}, Landroid/content/Intent;->putExtra(Ljava/lang/String;Z)Landroid/content/Intent;\n"
    "    invoke-virtual {p0, v0}, Lcom/hatchbaby/ui/ScaleActivity;->startActivity(Landroid/content/Intent;)V\n"
    "    invoke-static {}, Landroid/os/Process;->myPid()I\n"
    "    move-result v0\n"
    "    invoke-static {v0}, Landroid/os/Process;->killProcess(I)V\n"
    "    return-void\n"
    "    :hb_mark\n"
    "    const/4 v0, 0x1\n"
    "    sput-boolean v0, Lcom/hatchbaby/ui/ScaleActivity;->sHbFresh:Z\n")
sup = re.search(r'\n\s*invoke-super \{p0, p1\}, Lcom/hatchbaby/ui/HBActivity;->onCreate\(Landroid/os/Bundle;\)V\n', s)
assert sup, "super.onCreate not found in onCreate"
s = s[:sup.end()] + guard + s[sup.end():]
open(p, "w", encoding="utf-8").write(s)
print("   injected auto-fresh restart guard into ScaleActivity.onCreate (.locals -> %d)" % locals_n)
PY

echo "==> [4/6] apktool build"
apktool b -f -o "$WORK/unsigned.apk" "$DEC"

echo "==> [5/6] zipalign"
"$ZIPALIGN" -p -f 4 "$WORK/unsigned.apk" "$ALIGNED"

echo "==> [6/6] sign (Android debug key)"
apksigner sign --ks "$KS" --ks-pass pass:android --key-pass pass:android \
    --ks-key-alias androiddebugkey --out "$OUT" "$ALIGNED"
apksigner verify "$OUT" && echo

rm -f "$WORK/unsigned.apk" "$ALIGNED"
echo "==> DONE: $OUT"
echo "    install:  adb install -r \"$OUT\""
echo "    (uninstall the official app first if signatures clash: adb uninstall com.hatchbaby)"
