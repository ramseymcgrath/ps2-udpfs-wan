#!/usr/bin/env python3
"""Validate a PS2 memory card image (VMC) and list its save directories.

Usage: python3 -I scripts/vmccheck.py <vmc.bin>

Checks the superblock (magic, page size, pages per cluster, cluster size, card
geometry), walks the indirect FAT -> FAT clusters, verifies every chain (entries
in range, no loops, chains end at the end-of-chain marker, no pointers to free
entries), then walks the root directory and each save directory, listing name,
file count and size. Images with ECC (8650752 bytes, 528-byte raw pages) and
without (512-byte pages) are both handled. Read-only. Exit 0 = valid.
"""
import struct
import sys

MAGIC = b"Sony PS2 Memory Card Format "
SIZE_WITH_ECC = 8650752
PAGE = 512
ECC_PAGE = 528
DIR_ENTRY = 512
FREE = 0x7FFFFFFF
EOC = 0xFFFFFFFF
UNUSED = (0, 0xFFFFFFFF)  # IFC/FAT pointer values meaning "no cluster"
DF_FILE, DF_DIR, DF_EXISTS = 0x0010, 0x0020, 0x8000


class VmcError(Exception):
    pass


def fail(msg):
    raise VmcError(msg)


class Card:
    def __init__(self, data):
        self.data = data
        self.stride = ECC_PAGE if len(data) == SIZE_WITH_ECC else PAGE
        if len(data) % self.stride:
            fail("file size %d is not a multiple of the page stride %d" % (len(data), self.stride))
        self.total_pages = len(data) // self.stride
        self.parse_super()

    def page(self, n):
        if not 0 <= n < self.total_pages:
            fail("page %d out of range" % n)
        off = n * self.stride
        return self.data[off:off + self.page_size]

    def cluster(self, c):
        if not 0 <= c < self.clusters:
            fail("cluster %d out of range (card has %d)" % (c, self.clusters))
        first = c * self.ppc
        return b"".join(self.page(first + i) for i in range(self.ppc))

    def parse_super(self):
        sb = self.data[:0x200]
        if len(sb) < 0x200 or sb[:28] != MAGIC:
            fail("bad superblock magic (not a PS2 memory card image)")
        (page_size, ppc, ppb, _u, clusters, alloc_off, alloc_end, root) = struct.unpack_from("<HHHHIIII", sb, 0x28)
        if page_size != PAGE:
            fail("unsupported page size %d (want 512)" % page_size)
        if ppc != 2:
            fail("pages per cluster is %d (want 2)" % ppc)
        if page_size * ppc != 1024:
            fail("cluster size %d (want 1024)" % (page_size * ppc))
        self.page_size, self.ppc, self.ppb = page_size, ppc, ppb
        self.cluster_size = page_size * ppc
        if ppb == 0 or ppb % ppc:
            fail("pages per block %d is not a multiple of pages per cluster" % ppb)
        self.clusters = clusters
        if clusters == 0 or clusters * ppc != self.total_pages:
            fail("superblock says %d clusters (%d pages) but file holds %d pages"
                 % (clusters, clusters * ppc, self.total_pages))
        if not 0 < alloc_off < clusters:
            fail("alloc_offset %d out of range" % alloc_off)
        if alloc_end == 0 or alloc_off + alloc_end > clusters:
            fail("alloc_end %d (+offset %d) exceeds card size %d" % (alloc_end, alloc_off, clusters))
        if root >= alloc_end:
            fail("root directory cluster %d out of allocatable range" % root)
        self.alloc_off, self.alloc_end, self.root = alloc_off, alloc_end, root
        self.ifc_list = struct.unpack_from("<32I", sb, 0x50)
        self.version = sb[28:40].split(b"\0")[0].decode("ascii", "replace")

    def load_fat(self):
        per = self.cluster_size // 4
        fat = []
        nifc = 0
        for ifc in self.ifc_list:
            if ifc in UNUSED:
                break
            nifc += 1
            ptrs = struct.unpack("<%dI" % per, self.cluster(ifc))
            for fc in ptrs:
                if fc in UNUSED:
                    break
                fat.extend(struct.unpack("<%dI" % per, self.cluster(fc)))
            if len(fat) >= self.alloc_end:
                break
        if nifc == 0:
            fail("no indirect FAT clusters in superblock")
        if len(fat) < self.alloc_end:
            fail("FAT covers %d entries but %d allocatable clusters" % (len(fat), self.alloc_end))
        self.fat = fat[:self.alloc_end]

    def check_fat(self):
        """Global chain sanity over every allocated entry."""
        fat, n = self.fat, self.alloc_end
        state = [0] * n  # 0 unseen, 1 on current path, 2 verified
        allocated = 0
        for start in range(n):
            if not fat[start] & 0x80000000 or state[start]:
                continue
            path, cur = [], start
            while True:
                e = fat[cur]
                if not e & 0x80000000:
                    fail("chain through FAT entry %d reaches free/invalid entry %d" % (start, cur))
                if state[cur] == 1:
                    fail("loop in FAT chain (entry %d revisited, started at %d)" % (cur, start))
                if state[cur] == 2:
                    break
                state[cur] = 1
                path.append(cur)
                if e == EOC:
                    break
                nxt = e & 0x7FFFFFFF
                if nxt >= n:
                    fail("FAT entry %d points to %d, outside 0..%d" % (cur, nxt, n - 1))
                cur = nxt
            for p in path:
                state[p] = 2
            allocated += len(path)
        self.allocated = allocated

    def chain(self, head, what):
        out, seen = [], set()
        cur = head
        while True:
            if cur >= self.alloc_end:
                fail("%s: cluster %d out of range" % (what, cur))
            if cur in seen:
                fail("%s: loop at cluster %d" % (what, cur))
            seen.add(cur)
            out.append(cur)
            e = self.fat[cur]
            if not e & 0x80000000:
                fail("%s: chain hits free entry %d" % (what, cur))
            if e == EOC:
                return out
            cur = e & 0x7FFFFFFF

    def read_dir(self, head, what):
        """Return (entries, chain) of a directory whose first entry is '.'."""
        chain = self.chain(head, what)
        raw = b"".join(self.cluster(self.alloc_off + c) for c in chain)
        dot = self.entry(raw, 0)
        if not dot["mode"] & DF_DIR or dot["name"] != ".":
            fail("%s: first entry is not '.'" % what)
        count = dot["length"]
        need = (count * DIR_ENTRY + self.cluster_size - 1) // self.cluster_size
        if count < 2 or len(chain) < need:
            fail("%s: directory claims %d entries but chain has %d clusters" % (what, count, len(chain)))
        return [self.entry(raw, i) for i in range(count)], chain

    @staticmethod
    def entry(raw, i):
        b = raw[i * DIR_ENTRY:(i + 1) * DIR_ENTRY]
        if len(b) < DIR_ENTRY:
            fail("directory entry %d truncated" % i)
        mode, _u, length, cluster = struct.unpack_from("<HHI8xI", b, 0)
        name = b[0x40:0x60].split(b"\0")[0].decode("ascii", "replace")
        return {"mode": mode, "length": length, "cluster": cluster, "name": name}

    def saves(self):
        entries, _ = self.read_dir(self.root, "root directory")
        if entries[1]["name"] != "..":
            fail("root directory second entry is not '..'")
        res = []
        for ent in entries[2:]:
            if not ent["mode"] & DF_EXISTS:
                continue  # deleted
            if not ent["mode"] & DF_DIR:
                continue
            sub, _ = self.read_dir(ent["cluster"], "directory " + ent["name"])
            files = [e for e in sub[2:] if e["mode"] & DF_EXISTS and e["mode"] & DF_FILE]
            for f in files:
                need = (f["length"] + self.cluster_size - 1) // self.cluster_size
                if need and len(self.chain(f["cluster"], "%s/%s" % (ent["name"], f["name"]))) < need:
                    fail("%s/%s: chain shorter than file length %d" % (ent["name"], f["name"], f["length"]))
            res.append((ent["name"], len(files), sum(f["length"] for f in files)))
        return res


def main(argv):
    if len(argv) != 2:
        print("usage: python3 -I vmccheck.py <vmc.bin>", file=sys.stderr)
        return 2
    try:
        with open(argv[1], "rb") as f:
            data = f.read()
        card = Card(data)
        card.load_fat()
        card.check_fat()
        saves = card.saves()
    except VmcError as e:
        print("INVALID: %s" % e)
        return 1
    except OSError as e:
        print("ERROR: %s" % e, file=sys.stderr)
        return 2
    print("%s: %d bytes, %s, version %s, page %d x%d, cluster %d, %d clusters (%d allocatable), FAT chains OK (%d clusters in use)"
          % (argv[1], len(data), "ECC" if card.stride == ECC_PAGE else "no ECC", card.version,
             card.page_size, card.ppc, card.cluster_size, card.clusters, card.alloc_end, card.allocated))
    print("%d save director%s:" % (len(saves), "y" if len(saves) == 1 else "ies"))
    for name, nfiles, size in saves:
        print("  %-32s %3d files %10d bytes" % (name, nfiles, size))
    print("VALID")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
