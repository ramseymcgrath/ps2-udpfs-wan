#!/usr/bin/env python3
"""Build per-game cheat files for NHDDL's cheat picker.

Writes <out>/<ID>.cht for every game in NHDDL's cache.bin that has cheats in
the CheatDevicePS2 database (matched by title, US releases only) or a patch in
an OPL widescreen pack (matched by ID). The files use OPL's .cht text format,
so they can be edited by hand:

    "Title /ID SLUS_123.45"
    Mastercode
    90123456 0C012345
    Widescreen
    20123456 3F400000

A name line followed by code lines is one cheat. A name with no codes is a
section heading. NHDDL always applies the mastercode when any cheat is on.

Usage:
  mkcheats.py --cache <share>/nhddl/cache.bin --db CheatDatabase.txt \\
              [--widescreen <share>/CHT] --out <share>/CHEATS
"""
import argparse
import os
import re
import struct
import sys

CODE = re.compile(r"^([0-9A-Fa-f]{8})\s+([0-9A-Fa-f]{8})\s*$")
MASTER = re.compile(r"mastercode|enable code|must be on", re.I)
US_PREFIXES = ("SLUS", "SCUS")
# A PS2 title ID as on the disc, such as SLUS_214.47. The ID comes from cache.bin,
# which the console writes, so anything else is refused before it becomes a file name.
TITLE_ID = re.compile(r"[A-Z]{4}_[0-9]{3}\.[0-9]{2}")


def read_cache(path):
    """Yields (title ID, title name) from NHDDL's cache.bin."""
    d = open(path, "rb").read()
    magic, total = struct.unpack_from("<4s4xi", d, 0)
    if magic != b"NIDC":
        sys.exit(f"{path}: not an NHDDL cache file")
    off = 12
    for _ in range(total):
        tid, plen = struct.unpack_from("<12sI", d, off)
        off += 16
        p = d[off:off + plen].split(b"\0")[0].decode("utf-8", "replace")
        off += plen
        name = os.path.splitext(p.replace("\\", "/").rsplit("/", 1)[-1])[0]
        yield tid.split(b"\0")[0].decode(), name


def norm(title):
    """Reduces a title to lowercase words without articles or punctuation, so
    'Matrix, The - Path of Neo (USA)' and 'Matrix-Path Of Neo, The' match."""
    t = re.sub(r"\(.*?\)|\[.*?\]", " ", title).lower().replace("&", " and ")
    words = re.findall(r"[a-z0-9]+", t)
    return " ".join(w for w in words if w not in ("the", "a", "an"))


def parse_cht(lines):
    """Parses OPL/CheatDevice text into (title, [(name, [code lines])])."""
    title, cheats = None, []
    for raw in lines:
        line = raw.strip().lstrip("﻿")
        if not line or line.startswith("//"):
            continue
        if line.startswith('"'):
            title = line.strip('"')
            continue
        m = CODE.match(line)
        if m:
            if not cheats:
                cheats.append(("Codes", []))
            cheats[-1][1].append(f"{m.group(1).upper()} {m.group(2).upper()}")
        else:
            cheats.append((line, []))
    return title, cheats


def read_database(path):
    """Splits CheatDatabase.txt into {normalized title: cheats}."""
    games, cur = {}, None
    with open(path, encoding="latin-1") as f:
        for raw in f:
            if raw.startswith('"'):
                cur = []
                games.setdefault(norm(raw.strip().strip('"')), cur)
            if cur is not None:
                cur.append(raw)
    return {k: parse_cht(v)[1] for k, v in games.items()}


def clean_name(name):
    # NHDDL stores chosen cheats by name, separated by '|', in a YAML-ish
    # file where '#' starts a comment
    return re.sub(r"[|#]", "", name).strip() or "Cheat"


def main():
    ap = argparse.ArgumentParser(description=(__doc__ or "").split("\n")[0])
    ap.add_argument("--cache", required=True)
    ap.add_argument("--db", required=True)
    ap.add_argument("--widescreen")
    ap.add_argument("--out", required=True)
    a = ap.parse_args()

    db = read_database(a.db)
    os.makedirs(a.out, exist_ok=True)
    written = with_db = with_ws = 0
    seen = set()
    for tid, name in read_cache(a.cache):
        if not TITLE_ID.fullmatch(tid):
            print(f"skipping title ID {tid!r}: not a PS2 disc ID", file=sys.stderr)
            continue
        if tid in seen:
            continue
        seen.add(tid)

        master, cheats = None, []
        if tid.startswith(US_PREFIXES):
            for n, codes in db.get(norm(name), []):
                if MASTER.search(n) and codes and master is None:
                    master = codes
                elif not MASTER.search(n):
                    cheats.append((clean_name(n), codes))
        if cheats:
            with_db += 1

        ws = os.path.join(a.widescreen, tid + ".cht") if a.widescreen else None
        if ws and os.path.exists(ws):
            wtitle, wcheats = parse_cht(open(ws, encoding="utf-8-sig", errors="replace"))
            # Some discs reuse another game's ID (cheat discs, demos), so skip
            # a patch whose title shares no word with the game's
            words = {w for w in norm(name).split() if len(w) > 2}
            wwords = {w for w in norm((wtitle or "").split("/ID")[0]).split() if len(w) > 2}
            if words and wwords and not (words & wwords):
                wcheats = []
            wcodes = []
            # The pack puts its patch right under the mastercode, with only a
            # comment between them, so sort codes by type (9 and F are hooks)
            hooks = []
            for n, codes in wcheats:
                for c in codes:
                    if MASTER.search(n) and c[0] in "9F":
                        hooks.append(c)
                    else:
                        wcodes.append(c)
            master = master or hooks or None
            if wcodes:
                cheats.insert(0, ("Widescreen (16:9)", wcodes))
                with_ws += 1

        if not any(codes for _, codes in cheats):
            continue
        out = [f'"{name} /ID {tid}"']
        if master:
            out += ["Mastercode"] + master
        for n, codes in cheats:
            out += [n] + codes
        tmp = os.path.join(a.out, f".{tid}.cht.tmp")
        with open(tmp, "w", newline="\r\n") as f:
            f.write("\n".join(out) + "\n")
        os.replace(tmp, os.path.join(a.out, tid + ".cht"))
        written += 1

    print(f"{written} cheat files: {with_db} from the cheat database, "
          f"{with_ws} with widescreen, {len(seen)} games in the cache")


if __name__ == "__main__":
    main()
