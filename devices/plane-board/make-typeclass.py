#!/usr/bin/env python3
"""Make typeclass.h, the table that tells the plane board which picture an ICAO type code gets.

Source: the aircraft type list of the tar1090-db project (github.com/wiedehopf/tar1090-db, db/icao_aircraft_types.js).
Each entry is {"desc": "L1P", "wtc": "L"}: desc is the ICAO class (landplane/seaplane/amphibian/helicopter/gyro/tiltrotor,
engine count, engine type) and wtc the wake class.

Run:  python3 make-typeclass.py                 (downloads the list)
      python3 make-typeclass.py --from FILE     (reads a saved copy, so a build never needs the network)
Out:  typeclass.h next to this script (generated, committed, do not edit by hand).

Kinds (0 is "not in the table" and is never stored):
  1 single prop, 2 small twin prop, 3 large turboprop, 4 helicopter or tiltrotor, 5 gyrocopter,
  6 light jet, 7 medium jet, 8 heavy jet with 2 or 3 engines, 9 heavy jet with 4 or more engines,
  10 glider, 11 balloon or airship.
"""
import argparse
import datetime
import gzip
import json
import re
import urllib.request
from pathlib import Path

URL = "https://raw.githubusercontent.com/wiedehopf/tar1090-db/master/db/icao_aircraft_types.js"
OUT = Path(__file__).resolve().parent / "typeclass.h"

# Codes whose desc the class rules cannot place, or place wrongly, decided here by what the aircraft is.
# None means "not a plane the board should draw" (ground vehicle, tower, drone, parachute, rocket plane, unidentified).
# Checked before the rules, so a wrong guess in the rules can never win over a decision here.
OTHER = {
    "GLID": 10,    # generic glider, desc L0-
    "GLIM": 1,     # motor glider, has an engine, so it is drawn as a single prop
    "ULAC": 1,     # ultralight, desc L0-
    "GANT": 1,     # Fairey Gannet, one coupled turboprop, desc L0T
    "GYRO": 5,     # generic gyrocopter, desc G0-
    "UHEL": 4,     # generic helicopter, desc H0-
    "B609": 4,     # AW609 tiltrotor, desc R2T
    "V22": 4,      # V-22 Osprey tiltrotor, desc R2T
    "V280": 4,     # V-280 Valor tiltrotor, desc R2T
    "XV15": 4,     # XV-15 tiltrotor, desc R2T
    "BALL": 11,    # balloon, desc B0-
    "SHIP": 11,    # airship, desc B0-
    "C08T": None,  # unidentified, no aircraft in the database uses it
    "JAS4": None,  # unidentified, desc R6E
    "ROAR": None,  # rocket plane, desc L1R
    "SS2": None,   # SpaceShipTwo rocket plane, desc L1R
    "DRON": None, "FFLO": None, "VFHC": None,  # drones, desc D0-
    "PARA": None,  # parachutist, desc P0-
    "EMER": None, "GND": None, "SERV": None,  # ground vehicles, desc V0-
    "TWR": None,   # tower, desc T0- (the T rule would wrongly make it a tiltrotor)
    "ZZZZ": None,  # "no type", desc -0-
}

KIND_NAMES = {1: "single prop", 2: "small twin prop", 3: "large turboprop", 4: "helicopter", 5: "gyrocopter",
              6: "light jet", 7: "medium jet", 8: "heavy jet 2-3 eng", 9: "heavy jet 4+ eng", 10: "glider",
              11: "balloon or airship"}


def kind_by_rules(desc: str, wtc: str):
    """Kind by the ICAO class rules, or None when the rules do not place it."""
    if len(desc) != 3:
        return None
    cls, eng, typ = desc
    if cls == "H" or cls == "T":
        return 4
    if cls == "G":
        return 5
    if cls not in "LSA" or eng not in "12345678C" or typ not in "PTEJ":
        return None
    single = eng == "1"
    if typ in "PTE" and single:
        return 1
    if typ in "PE":
        return 2
    if typ == "T":
        return 2 if wtc == "L" else 3 if wtc in ("M", "H", "J") else 2  # no wake class: treat as the small one
    # jet
    if wtc == "L":
        return 6
    if wtc == "M":
        return 7
    if wtc in ("H", "J"):
        return 9 if eng.isdigit() and int(eng) >= 4 else 8
    return 7  # no wake class: medium jet


def kind_of(code: str, entry: dict):
    if code in OTHER:
        return OTHER[code]
    return kind_by_rules(entry.get("desc", ""), entry.get("wtc", ""))


def load(path):
    if path:
        raw = Path(path).read_bytes()
    else:
        with urllib.request.urlopen(URL, timeout=60) as r:
            raw = r.read()
    try:
        raw = gzip.decompress(raw)
    except OSError:
        pass
    return json.loads(raw)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--from", dest="src", help="read a saved copy of the list instead of downloading it")
    args = ap.parse_args()
    data = load(args.src)

    rows, too_long, bad_chars, unplaced = [], [], [], []
    for code, entry in data.items():
        k = kind_of(code, entry)
        if k is None:
            unplaced.append((code, entry))
            continue
        if len(code) > 4:
            too_long.append(code)
            continue
        if not re.fullmatch(r"[A-Z0-9]+", code):
            bad_chars.append(code)
            continue
        rows.append((code.ljust(4), k))
    rows.sort()

    counts = {}
    for _, k in rows:
        counts[k] = counts.get(k, 0) + 1

    recs = [f"{c}{chr(ord('A') + k)}" for c, k in rows]
    lines = ['    "' + "".join(recs[i:i + 16]) + '"' for i in range(0, len(recs), 16)]
    url_src = args.src and f"saved copy of {URL}" or URL
    today = datetime.datetime.now(datetime.timezone.utc).date().isoformat()
    header = f"""// Generated by make-typeclass.py from {url_src} on {today}. Do not edit by hand.
// Kind of an aircraft by ICAO type code, so the plane board can pick a picture for types it has no hand-made rule for.
// Kinds: 1 single prop, 2 small twin prop, 3 large turboprop, 4 helicopter, 5 gyrocopter, 6 light jet, 7 medium jet,
// 8 heavy jet with 2 or 3 engines, 9 heavy jet with 4 or more engines, 10 glider, 11 balloon or airship.
// Records are 5 bytes each, sorted by code: the code padded with spaces to 4 characters, then 'A' + kind.
// Type data: tar1090-db (github.com/wiedehopf/tar1090-db), which takes it from the Mictronics readsb-protobuf types list.
#pragma once
#include <cstring>
#include <string>

static const char PB_TYPES[] =
{chr(10).join(lines)};
static const int PB_TYPES_N = {len(rows)};

// Kind of an ICAO type code (1 to 11, see the list above), 0 when the code is not in the table. Exact match, upper case.
inline int pb_type_kind(const std::string &t) {{
  if (t.empty() || t.size() > 4) return 0;
  char key[4] = {{' ', ' ', ' ', ' '}};
  memcpy(key, t.data(), t.size());
  int lo = 0, hi = PB_TYPES_N - 1;
  while (lo <= hi) {{
    int mid = (lo + hi) / 2;
    const char *rec = PB_TYPES + mid * 5;
    int c = memcmp(key, rec, 4);
    if (c == 0) return rec[4] - 'A';
    if (c < 0) hi = mid - 1; else lo = mid + 1;
  }}
  return 0;
}}
"""
    OUT.write_text(header)

    print(f"wrote {OUT}: {len(header)} bytes, {len(rows)} records")
    print("per kind:", ", ".join(f"{k} {KIND_NAMES[k]}={counts.get(k, 0)}" for k in sorted(KIND_NAMES)))
    print("left out (no kind):", len(unplaced), sorted(c for c, _ in unplaced))
    print("too long for 4 characters:", too_long)
    print("unexpected characters:", bad_chars)
    print("decided by hand (OTHER):")
    for c, v in OTHER.items():
        e = data.get(c)
        print(f"  {c}: {e and e['desc']} {e and e['wtc']} -> {v}")


if __name__ == "__main__":
    main()
