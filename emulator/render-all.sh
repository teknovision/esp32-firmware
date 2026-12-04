#!/bin/bash
# Builds the plane board screen emulator and renders the standard set (scenarios.txt) into out/, landscape and
# portrait, and the same in German into out-de/, then prints the list. macOS only (DYLD_INSERT_LIBRARIES, sips). No
# window opens, no network call is made.
#   ESPHOME=/path/to/esphome ./render-all.sh      (default: esphome on PATH)
#   JOBS=8 sets how many screens render at once (default 8).
set -eu
HERE="$(cd "$(dirname "$0")" && pwd)"
cd "$HERE"
ESPHOME="${ESPHOME:-esphome}"
JOBS="${JOBS:-8}"
start=$(date +%s)
mkdir -p .esphome
cc -dynamiclib -o bootclock.dylib bootclock.c
# Four builds: demo planes and rain, a dry day, an airline without a logo, and no demo data at all (Wi-Fi down).
# The last sets nowifi_screen to common.yaml's default (false), so after 10 minutes without Wi-Fi it keeps the normal
# views with their "No Wi-Fi" texts. The plane board itself sets it true (devices/plane-board.yaml, 3 Dec 2026) and
# then shows the calm "No Wi-Fi" screen instead (scenario nowifi-calm-screen, demo build).
for b in demo dry nologo nodemo; do
  case $b in demo) args="-s demo true";; nodemo) args="-s demo false -s nowifi_screen false";; *) args="-s demo $b";; esac
  echo "building pb-shots-$b"
  "$ESPHOME" -s name "pb-shots-$b" $args compile plane-board-screens.yaml > ".esphome/build-$b.log" 2>&1 ||
    { echo "build $b failed, see emulator/.esphome/build-$b.log" >&2; tail -20 ".esphome/build-$b.log" >&2; exit 1; }
done
# Render every line in both orientations, JOBS at a time, in English and then in German (PB_LANG de, raw frames
# under <name>-de). The waits in scenarios.txt leave room for a loaded machine.
for lang in en de; do
  if [ $lang = en ]; then sfx=; else sfx=-de; fi
  grep -v '^#' scenarios.txt | grep -v '^$' | while IFS='|' read -r name build scn secs pick t0 range what; do
    for o in landscape portrait; do printf '%s\n' "$build|$scn|$o|$secs|$name$sfx|$t0|$range"; done
  done | PB_LANG=$lang xargs -P "$JOBS" -I{} bash -c 'IFS="|" read -r b s o t n t0 r <<< "{}"; PB_T0="$t0" "$0/run.sh" "pb-shots-$b" "$s" "$o" "$t" "$n" "$r" >/dev/null' "$HERE"
done
# Pick the frame each line asks for; portrait frames are turned upright. English into out/, German into out-de/
# (same file names).
missing=0
for lang in en de; do
  if [ $lang = en ]; then out=out sfx=; else out=out-de sfx=-de; fi
  rm -rf "$out"; mkdir -p "$out"
  while IFS='|' read -r name build scn secs pick t0 range what; do
    case "$name" in ''|'#'*) continue;; esac
    for o in landscape portrait; do
      d="raw/pb-shots-$build/$name$sfx-$o"
      case "$pick" in
        first) f=$(ls "$d"/*.png 2>/dev/null | head -1);;
        last) f=$(ls "$d"/*.png 2>/dev/null | tail -1);;
        re:*) b=$(awk -F'\t' -v re="${pick#re:}" '$2 ~ re { print $1; exit }' "$d/frames.txt" 2>/dev/null); f=${b:+$d/${b%.bmp}.png};;
      esac
      if [ -z "$f" ]; then echo "MISSING $out/$name-$o (no frame, see $d/log.txt)"; missing=$((missing + 1)); continue; fi
      # Pictures are saved as a person sees the hanging board: portrait frames turned upright, and the upside-down
      # scenarios (rotation 180 or 270) turned the other way
      case "$name" in *upside-down*) ud=1;; *) ud=0;; esac
      if [ "$o" = portrait ]; then
        if [ $ud = 1 ]; then sips -r 90 "$f" --out "$out/$name-$o.png" >/dev/null; else sips -r 270 "$f" --out "$out/$name-$o.png" >/dev/null; fi
      elif [ $ud = 1 ]; then sips -r 180 "$f" --out "$out/$name-$o.png" >/dev/null
      else cp "$f" "$out/$name-$o.png"; fi
      echo "$out/$name-$o.png  $what"
    done
  done < scenarios.txt
done
echo "$(ls out/*.png | wc -l | tr -d ' ') pictures in emulator/out, $(ls out-de/*.png | wc -l | tr -d ' ') in emulator/out-de, $missing missing, $(( $(date +%s) - start )) s"
