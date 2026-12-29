#!/usr/bin/env python3
"""Export, import and copy single saves between PS2 memory card images (VMC).

Usage: python3 -I scripts/vmctool.py <command> ...
    list CARD
    export CARD SAVE [OUT.psu]
    import CARD FILE.psu [--replace] [--force]
    merge FROM_CARD TO_CARD [SAVE ...] [--replace] [--force]

.psu is the uLaunchELF and PS2 Save Builder export format. import and merge
refuse when the card is full or a save is already there, unless --replace is
given. They never write a card in place. The new image is checked with
vmccheck, written to a temporary file and renamed over the card, so a failure
leaves the card as it was. They also refuse a card that a copy in the server's
.vmc-history is newer than (the card is probably in use). --force overrides
that. Exit 0 = done, 1 = refused or invalid card, 2 = usage or I/O error.
"""
import argparse
import os
import struct
import sys
import tempfile
from functools import lru_cache
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import vmccheck as vmc

PAGE = vmc.PAGE
CLUSTER = 1024
ALLOC = 0x80000000
DIR = 0x8427
MASKS = (0x55, 0x33, 0x0f, 0, 0xaa, 0xcc, 0xf0)
PARITY = [bin(b).count("1") & 1 for b in range(256)]
COL = [sum(PARITY[b & m] << i for i, m in enumerate(MASKS)) for b in range(256)]


def ecc_calculate(chunk):
    col, lp0, lp1 = 0x77, 0x7f, 0x7f
    for i, b in enumerate(chunk):
        col ^= COL[b]
        if PARITY[b]:
            lp0 ^= ~i
            lp1 ^= i
    return bytes((col, lp0 & 0x7f, lp1))


@lru_cache(maxsize=256)
def spare(page):
    return b"".join(ecc_calculate(page[i:i + 128]) for i in range(0, PAGE, 128)) + bytes(4)


def directory(name, length):
    raw = bytearray(PAGE)
    struct.pack_into("<H2xI", raw, 0, DIR, length)
    raw[0x40:0x40 + len(name)] = name
    return raw


def format_card(clusters=8192, ecc=True):
    """Make a blank card. Only the standard 8 MiB size uses ECC."""
    count = (clusters + 255) // 256
    offset = 9 + count
    end = clusters - offset - 16
    if end < 1 or count > 256:
        raise ValueError("card size outside single IFC layout")
    data = bytearray(clusters * CLUSTER)
    struct.pack_into("<28s12s4H6I", data, 0, vmc.MAGIC, b"1.2.0.0", PAGE, 2, 16, 0,
                     clusters, offset, end, 0, clusters // 8 - 1, clusters // 8 - 2)
    struct.pack_into("<I", data, 0x50, 8)
    data[0xd0:0x150] = b"\xff" * 128
    data[0x150:0x152] = b"\x02\x2b"
    struct.pack_into("<%dI" % count, data, 8 * CLUSTER, *range(9, offset))
    data[9 * CLUSTER:offset * CLUSTER] = struct.pack("<I", vmc.FREE) * (count * 256)
    struct.pack_into("<I", data, 9 * CLUSTER, vmc.EOC)
    data[offset * CLUSTER:(offset + 1) * CLUSTER] = directory(b".", 2) + directory(b"..", 0)
    if ecc and clusters == 8192:
        pages = (bytes(data[i:i + PAGE]) for i in range(0, len(data), PAGE))
        return b"".join(p + spare(p) for p in pages)
    return bytes(data)


def placed(raw, head, index=0):
    entry = bytearray(raw)
    struct.pack_into("<II", entry, 0x10, head, index)
    return bytes(entry)


def read_psu(data):
    def header(pos, kind, name=None):
        raw = data[pos:pos + PAGE]
        if len(raw) != PAGE:
            vmc.fail("truncated PSU entry")
        ent = vmc.Card.entry(raw, 0)
        if ent["mode"] & (vmc.DF_DIR | vmc.DF_FILE) != kind:
            vmc.fail("invalid PSU entry type at byte %d" % pos)
        if name is not None:
            if ent["name"] != name:
                vmc.fail("expected PSU entry '%s'" % name)
        elif ent["name"] in ("", ".", "..") or not ent["mode"] & vmc.DF_EXISTS:
            vmc.fail("invalid PSU entry at byte %d" % pos)
        return ent, raw

    ent, root = header(0, vmc.DF_DIR)
    count = ent["length"]
    if count < 2 or (count + 1) * PAGE > len(data):
        vmc.fail("invalid PSU directory length %d" % count)
    _, dot = header(PAGE, vmc.DF_DIR, ".")
    _, parent = header(2 * PAGE, vmc.DF_DIR, "..")
    pos = 3 * PAGE
    files = []
    for _ in range(count - 2):
        f, raw = header(pos, vmc.DF_FILE)
        pos += PAGE
        size = f["length"]
        files.append((raw, data[pos:pos + size]))
        pos += size + (-size % CLUSTER)
        if pos > len(data):
            vmc.fail("truncated PSU file %s" % f["name"])
    if pos != len(data):
        vmc.fail("unexpected data after PSU files")
    return root, dot, parent, files


def encode_psu(save):
    root, dot, parent, files = save
    parts = [root, dot, parent]
    for raw, data in files:
        parts.extend((raw, data, bytes(-len(data) % CLUSTER)))
    return b"".join(parts)


class Card(vmc.Card):
    def __init__(self, data):
        super().__init__(data)
        self.load_fat()
        self.check_fat()
        self.summary = self.saves()
        self.entries, self.root_chain = self.read_dir(self.root, "root")
        self.slots = {e["name"]: i for i, e in enumerate(self.entries)
                      if i >= 2 and e["mode"] & vmc.DF_EXISTS}

    @staticmethod
    def entry(raw, i):
        ent = vmc.Card.entry(raw, i)
        ent["raw"] = raw[i * PAGE:(i + 1) * PAGE]
        return ent

    def listing(self):
        for name, _, size in self.summary:
            raw = self.entries[self.slots[name]]["raw"]
            s, m, h, day, month, year = struct.unpack_from("<x5BH", raw, 0x18)
            print("%-32s %10d bytes  %04d-%02d-%02d %02d:%02d:%02d"
                  % (name, size, year, month, day, h, m, s))
        free = self.alloc_end - self.allocated
        print("Free space: %d bytes (%d clusters)" % (free * CLUSTER, free))

    def save_entries(self, name):
        if name not in self.slots:
            vmc.fail("save '%s' not found" % name)
        root = self.entries[self.slots[name]]
        if not root["mode"] & vmc.DF_DIR:
            vmc.fail("'%s' is not a save directory" % name)
        sub, chain = self.read_dir(root["cluster"], name)
        files = [f for f in sub[2:] if f["mode"] & vmc.DF_EXISTS]
        if sub[1]["name"] != ".." or any(not f["mode"] & vmc.DF_FILE for f in files):
            vmc.fail("unsupported save directory '%s'" % name)
        return root, sub, chain, files

    def export(self, name):
        root, sub, _, files = self.save_entries(name)
        result = []
        for f in files:
            chain = self.chain(f["cluster"], f["name"]) if f["length"] else []
            data = b"".join(self.cluster(self.alloc_off + c) for c in chain)
            result.append((f["raw"], data[:f["length"]]))
        headers = []
        for ent in (root, sub[0]):
            raw = bytearray(ent["raw"])
            struct.pack_into("<I", raw, 4, len(files) + 2)
            headers.append(bytes(raw))
        return headers[0], headers[1], sub[1]["raw"], result

    def write_page(self, n, page):
        page = bytes(page)
        if self.page(n) == page:
            return
        if self.stride == vmc.ECC_PAGE:
            page += spare(page)
        self.data[n * self.stride:(n + 1) * self.stride] = page

    def write_chain(self, chain, data):
        for i in range(0, len(data), PAGE):
            n = 2 * (self.alloc_off + chain[i // CLUSTER]) + (i // PAGE) % 2
            self.write_page(n, data[i:i + PAGE])

    def flush_fat(self):
        # Preserve unused entries at the end of the last FAT cluster.
        start = 0
        for ifc in self.ifc_list:
            for fc, in struct.iter_unpack("<I", self.cluster(ifc)):
                if fc in vmc.UNUSED:
                    break
                entries = self.fat[start:start + 256]
                raw = bytearray(self.cluster(fc))
                struct.pack_into("<%dI" % len(entries), raw, 0, *entries)
                self.write_page(fc * 2, raw[:PAGE])
                self.write_page(fc * 2 + 1, raw[PAGE:])
                start += len(entries)
                if start == self.alloc_end:
                    return

    def delete(self, name):
        root, _, chain, files = self.save_entries(name)
        for f in files:
            if f["length"]:
                chain.extend(self.chain(f["cluster"], f["name"]))
        for c in chain:
            self.fat[c] = vmc.FREE
        root["mode"] &= ~vmc.DF_EXISTS
        root["raw"] = struct.pack("<H", root["mode"]) + root["raw"][2:]
        del self.slots[name]

    def allocate(self, count):
        if count > len(self.free):
            vmc.fail("not enough free clusters (need %d, have %d)" % (count, len(self.free)))
        chain = [self.free.pop() for _ in range(count)]
        for c, nxt in zip(chain, chain[1:]):
            self.fat[c] = ALLOC | nxt
        self.fat[chain[-1]] = vmc.EOC
        return chain

    def add(self, save):
        root, dot, parent, files = save
        slot = next((i for i, e in enumerate(self.entries)
                     if i >= 2 and not e["mode"] & vmc.DF_EXISTS), len(self.entries))
        if slot == len(self.entries):
            if slot == len(self.root_chain) * 2:
                tail = self.allocate(1)[0]
                self.fat[self.root_chain[-1]] = ALLOC | tail
                self.root_chain.append(tail)
            self.entries.append(None)
        chain = self.allocate((len(files) + 3) // 2)
        self.entries[slot] = self.entry(placed(root, chain[0]), 0)
        sub = bytearray(placed(dot, self.root, slot) + placed(parent, 0))
        struct.pack_into("<I", sub, 4, len(files) + 2)
        for raw, data in files:
            head = vmc.EOC
            if data:
                clusters = self.allocate((len(data) + CLUSTER - 1) // CLUSTER)
                head = clusters[0]
                self.write_chain(clusters, data.ljust(len(clusters) * CLUSTER, b"\0"))
            sub.extend(placed(raw, head))
        self.write_chain(chain, sub.ljust(len(chain) * CLUSTER, b"\0"))

    def updated(self, saves, replace):
        self.data = bytearray(self.data)
        # Release all replacements before allocating space for the batch.
        seen = set()
        for save in saves:
            name = self.entry(save[0], 0)["name"]
            if name in seen:
                vmc.fail("duplicate save '%s'" % name)
            seen.add(name)
            if name in self.slots:
                if not replace:
                    vmc.fail("save '%s' already exists, use --replace" % name)
                self.delete(name)
        self.free = [i for i in reversed(range(self.alloc_end)) if not self.fat[i] & ALLOC]
        original_length = len(self.root_chain)
        for save in saves:
            self.add(save)
        raw = bytearray(b"".join(e["raw"] for e in self.entries))
        struct.pack_into("<I", raw, 4, len(self.entries))
        if len(self.root_chain) > original_length and len(self.entries) % 2:
            raw.extend(bytes(PAGE))
        self.write_chain(self.root_chain, raw)
        self.flush_fat()
        checked = vmc.Card(self.data)
        checked.load_fat()
        checked.check_fat()
        checked.saves()
        return self.data


def check_history(path):
    history = path.parent.parent / ".vmc-history" / path.name
    mtime = path.stat().st_mtime_ns
    try:
        snapshots = os.scandir(history)
    except FileNotFoundError:
        return
    with snapshots:
        for entry in snapshots:
            if entry.name.startswith(".") or not entry.name.endswith(".bin"):
                continue
            if entry.is_file() and entry.stat().st_mtime_ns > mtime:
                vmc.fail("%s looks in use (newer history), use --force to override" % path)


def write_card(path, data, force):
    tmp = tempfile.NamedTemporaryFile(dir=path.parent, delete=False)
    try:
        with tmp:
            tmp.write(data)
            tmp.flush()
            os.fchmod(tmp.fileno(), path.stat().st_mode & 0o777)
            os.fsync(tmp.fileno())
        if not force:
            check_history(path)
        os.replace(tmp.name, path)
    except BaseException:
        os.unlink(tmp.name)
        raise


def run(args):
    path = args.card.absolute()
    card = Card(path.read_bytes())
    if args.command == "list":
        card.listing()
    elif args.command == "export":
        save = card.export(args.save)
        if not args.out and Path(args.save).name != args.save:
            vmc.fail("specify an output file for this save name")
        out = args.out or Path(args.save + ".psu")
        if out.exists() and out.samefile(path):
            vmc.fail("cannot export over the card")
        out.write_bytes(encode_psu(save))
    else:
        if args.command == "import":
            saves = [read_psu(args.file.read_bytes())]
        else:
            source = Card(args.source.read_bytes())
            names = args.saves or [name for name, _, _ in source.summary]
            saves = [source.export(name) for name in names]
        write_card(path, card.updated(saves, args.replace), args.force)


def main(argv):
    parser = argparse.ArgumentParser()
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("list").add_argument("card", type=Path)
    export = commands.add_parser("export")
    export.add_argument("card", type=Path)
    export.add_argument("save")
    export.add_argument("out", nargs="?", type=Path)
    load = commands.add_parser("import")
    merge = commands.add_parser("merge")
    merge.add_argument("source", type=Path)
    for cmd in (load, merge):
        cmd.add_argument("card", type=Path)
        cmd.add_argument("--replace", action="store_true", help="replace existing saves")
        cmd.add_argument("--force", action="store_true", help="ignore newer history snapshots")
    load.add_argument("file", type=Path)
    merge.add_argument("saves", nargs="*")
    try:
        run(parser.parse_args(argv[1:]))
    except vmc.VmcError as e:
        print("REFUSED: %s" % e, file=sys.stderr)
        return 1
    except OSError as e:
        print("ERROR: %s" % e, file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
