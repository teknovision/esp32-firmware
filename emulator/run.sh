#!/bin/bash
# Renders one plane board screen with the headless emulator. macOS only (DYLD_INSERT_LIBRARIES, sips).
#   run.sh <build> <scenario> <landscape|portrait> <seconds> <tag> [range_km]
# <build> is a build name made by render-all.sh (pb-shots-demo, pb-shots-dry, pb-shots-nologo, pb-shots-nodemo).
# Env PB_T0 (optional): the emulated millis() at start, in ms, which picks where the demo planes are.
# Env PB_LANG (optional): en (default) or de, the screen language.
# Every redraw is kept as a PNG in raw/<build>/<tag>-<orientation>/, in redraw order. Portrait frames are stored as
# the panel buffer (800 x 480, turned); render-all.sh turns them upright.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
B=$1; S=$2; O=$3; T=$4; G=$5; R=${6:-}
PROG="$HERE/.esphome/build/$B/.pioenvs/$B/program"
[ -x "$PROG" ] || { echo "run.sh: $PROG is missing, build it first (render-all.sh does)" >&2; exit 1; }
[ -f "$HERE/bootclock.dylib" ] || cc -dynamiclib -o "$HERE/bootclock.dylib" "$HERE/bootclock.c"
D="$HERE/raw/$B/$G-$O"; P="$HERE/prefs/$B/$G-$O"
rm -rf "$D" "$P"; mkdir -p "$D" "$P"
env -i HOME="$P" PATH=/usr/bin:/bin TZ=Europe/Zurich DYLD_INSERT_LIBRARIES="$HERE/bootclock.dylib" ${PB_T0:+PB_T0=$PB_T0} ${PB_LANG:+PB_LANG=$PB_LANG} \
  PB_SCREEN="$S" PB_ORIENT="$O" ${R:+PB_RANGE=$R} ESPHOME_SNAPSHOT_DIR="$D" ESPHOME_PREFDIR="$P" \
  "$PROG" > "$D/log.txt" 2>&1 &
PID=$!
sleep "$T"
kill $PID 2>/dev/null; wait $PID 2>/dev/null
for f in "$D"/*.bmp; do [ -e "$f" ] && sips -s format png "$f" --out "${f%.bmp}.png" >/dev/null && rm "$f"; done
echo "$G-$O: $(ls "$D" | grep -c png) frames"
