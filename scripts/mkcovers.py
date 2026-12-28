#!/usr/bin/env python3
"""Pack the covers into the file ps2sync copies to the PS2's HDD.

Writes every <share>/ART/*_COV.png to <share>/ART/covers.pak, and its index to
<share>/NEUTRINO-V2/coverpack.idx. neutrino/ps2sync/src/coverpack.h describes
both. New covers are added at the end, so a PS2 only copies those. Replaced
and removed ones leave unused space, which --rebuild frees, but then every PS2
copies all covers again.

Re-sign the manifest afterwards with mkmanifest.sh, so the signature covers
the index.

Usage: mkcovers.py [--rebuild] <share root>
"""
import argparse
import hashlib
import os
import re
import secrets
import struct
import sys

ALIGN = 512
MAX_COVER = 1024 * 1024
MAX_WIDTH = 256  # pixels, the PS2 launcher refuses a wider cover
MAX_HEIGHT = 400  # pixels, and a taller one
MAX_INDEX = 1024 * 1024
MAX_PACK = 2 ** 31 - 2 * MAX_COVER  # the PS2's file calls stop at 2 GB
MAX_NAME = 127  # bytes
NAME = re.compile(r"[^./\\\x00-\x1f\x7f][^/\\\x00-\x1f\x7f]*")
LINE = re.compile(r"([0-9a-f]{64}) (\d+) (\d+) (.+)")


def header(pack_id):
    return f"nhddl covers {pack_id}\n".encode().ljust(ALIGN, b"\0")


def problem(name, png):
    """Returns why the PS2 can't use a cover, or None."""
    if not NAME.fullmatch(name) or len(os.fsencode(name)) > MAX_NAME:
        return "unsupported file name"
    if len(png) > MAX_COVER:
        return "larger than 1 MB"
    if len(png) < 33 or png[:8] != b"\x89PNG\r\n\x1a\n" or png[12:16] != b"IHDR":
        return "not a PNG"
    depth, color, _, _, interlace = struct.unpack_from("5B", png, 24)
    if depth != 8 or color not in (2, 6) or interlace:
        return "not an 8-bit RGB or RGBA PNG without interlacing"
    width, height = struct.unpack_from(">II", png, 16)
    if width > MAX_WIDTH or height > MAX_HEIGHT:
        return f"{width}x{height} pixels, larger than {MAX_WIDTH}x{MAX_HEIGHT}"
    return None


def read_covers(art):
    """Returns the usable covers as {name: PNG file}."""
    covers = {}
    for name in sorted(os.listdir(art)):
        path = os.path.join(art, name)
        if not name.endswith("_COV.png") or not os.path.isfile(path):
            continue
        with open(path, "rb") as f:
            png = f.read()
        why = problem(name, png)
        if why:
            print(f"skipped {name!a}: {why}", file=sys.stderr)
        else:
            covers[name] = png
    return covers


def read_index(index, pack):
    """Returns the ID and the [sha, offset, length, name] entries of an
    existing pack, or None if it is missing or damaged."""
    try:
        with open(index, "rb") as f:
            lines = os.fsdecode(f.read()).rstrip("\n").split("\n")
        top = re.fullmatch(r"# covers ([0-9a-f]{32})", lines[0])
        found = [LINE.fullmatch(line) for line in lines[1:]]
        if not top or not all(found):
            return None
        entries = [(m[1], int(m[2]), int(m[3]), m[4]) for m in found]
        with open(pack, "rb") as f:
            if f.read(ALIGN) != header(top[1]):
                return None
            for sha, offset, length, _ in entries:
                f.seek(offset)
                if hashlib.sha256(f.read(length)).hexdigest() != sha:
                    return None
    except FileNotFoundError:
        return None
    return top[1], entries


def append(f, covers, entries):
    """Adds covers at the end of the open pack and to entries."""
    offset = f.seek(0, os.SEEK_END)
    for name, png in covers.items():
        f.write(b"\0" * (-offset % ALIGN))
        offset += -offset % ALIGN
        f.write(png)
        entries.append((hashlib.sha256(png).hexdigest(), offset, len(png), name))
        offset += len(png)
    if offset > MAX_PACK:
        sys.exit("the covers don't fit in 2 GB")
    f.flush()
    os.fsync(f.fileno())


def replace(path, write):
    """Writes a file next to path, then moves it there."""
    with open(path + ".tmp", "wb") as f:
        write(f)
        f.flush()
        os.fsync(f.fileno())
    os.replace(path + ".tmp", path)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--rebuild", action="store_true", help="write the whole file again")
    ap.add_argument("share", help="root of the share")
    args = ap.parse_args()
    pack = os.path.join(args.share, "ART", "covers.pak")
    index = os.path.join(args.share, "NEUTRINO-V2", "coverpack.idx")

    covers = read_covers(os.path.join(args.share, "ART"))
    old = None if args.rebuild else read_index(index, pack)
    if old:
        pack_id, before = old
        entries = [e for e in before if e[3] in covers and hashlib.sha256(covers[e[3]]).hexdigest() == e[0]]
        kept = {e[3] for e in entries}
        new = {name: png for name, png in covers.items() if name not in kept}
        if new:
            # Always after the old end, as a PS2 may have a removed cover there
            with open(pack, "r+b") as f:
                append(f, new, entries)
    else:
        pack_id, entries, new = secrets.token_hex(16), [], covers

        def write(f):
            f.write(header(pack_id))
            append(f, covers, entries)
        replace(pack, write)

    text = os.fsencode(f"# covers {pack_id}\n" + "".join("%s %d %d %s\n" % e for e in entries))
    if len(text) > MAX_INDEX:
        sys.exit("too many covers for the index")
    replace(index, lambda f: f.write(text))
    # The index of older versions, which copied every cover as its own file
    if os.path.exists(os.path.join(args.share, "NEUTRINO-V2", "covers.idx")):
        os.remove(os.path.join(args.share, "NEUTRINO-V2", "covers.idx"))
    used = sum(e[2] for e in entries)
    print(f"{len(entries)} covers in {pack} ({len(new)} new), {os.path.getsize(pack) / 1e6:.0f} MB, "
          f"{used / 1e6:.0f} MB used")
    print("Now sign the manifest again with mkmanifest.sh")


if __name__ == "__main__":
    main()
