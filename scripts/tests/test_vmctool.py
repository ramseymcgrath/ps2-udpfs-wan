"""Build memory cards and PSU archives in temporary directories."""
import io
import os
import struct
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
from unittest.mock import patch

SCRIPTS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SCRIPTS))
import vmccheck
import vmctool


def entry(name, length, mode=0x8427):
    raw = bytearray(512)
    struct.pack_into("<H2xI", raw, 0, mode, length)
    struct.pack_into("<x5BH", raw, 8, 1, 2, 3, 4, 5, 2006)
    struct.pack_into("<x5BH", raw, 24, 7, 8, 9, 10, 11, 2024)
    struct.pack_into("<32s", raw, 64, name.encode())
    return raw


def archive(name, files):
    count = 2 + len(files)
    raw = entry(name, count) + entry(".", count) + entry("..", 0)
    for filename, data in files.items():
        raw += entry(filename, len(data), 0x8497) + data + bytes(-len(data) % 1024)
    return raw


class ToolTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.card = self.root / "VMC" / "game.bin"
        self.card.parent.mkdir()
        self.other = self.root / "other.bin"
        self.psu = self.root / "save.psu"
        blank = vmctool.format_card(64)
        self.card.write_bytes(blank)
        self.other.write_bytes(blank)

    def cli(self, *args, code=0):
        out = io.StringIO()
        with redirect_stdout(out), redirect_stderr(out):
            result = vmctool.main(["vmctool"] + list(map(str, args)))
        self.assertEqual(result, code, out.getvalue())
        return out.getvalue()

    def add(self, name, files, *flags, code=0):
        self.psu.write_bytes(archive(name, files))
        return self.cli("import", self.card, self.psu, *flags, code=code)

    def contents(self, path):
        card = vmccheck.Card(path.read_bytes())
        card.load_fat()
        card.check_fat()
        result = {}
        entries, _ = card.read_dir(card.root, "root")
        for save in entries[2:]:
            if not save["mode"] & vmccheck.DF_EXISTS:
                continue
            sub, _ = card.read_dir(save["cluster"], save["name"])
            files = {}
            for f in sub[2:]:
                if f["length"]:
                    chain = card.chain(f["cluster"], f["name"])
                    data = b"".join(card.cluster(card.alloc_off + c) for c in chain)
                    files[f["name"]] = data[:f["length"]]
                else:
                    self.assertEqual(f["cluster"], vmccheck.EOC)
                    files[f["name"]] = b""
            result[save["name"]] = files
        return result

    def test_ecc_round_trip(self):
        blank = vmctool.format_card()
        self.assertEqual(len(blank), 8650752)
        self.card.write_bytes(blank)
        self.other.write_bytes(blank)
        with redirect_stdout(io.StringIO()):
            self.assertEqual(vmccheck.main(["vmccheck", self.card]), 0)
        files = {"icon.sys": b"abcd", "big": bytes(range(256)) * 1041,
                 "empty": b"", "a": b"1", "b": b"2", "c": b"3", "d": b"4"}
        self.add("BASLUS-12345", files)
        self.cli("export", self.card, "BASLUS-12345", self.psu)
        self.cli("import", self.other, self.psu)
        self.assertEqual(self.contents(self.other), {"BASLUS-12345": files})
        listing = self.cli("list", self.other)
        self.assertIn("2024-11-10 09:08:07", listing)
        self.assertIn("BASLUS-12345", listing)
        self.assertIn("%d bytes" % sum(map(len, files.values())), listing)
        self.assertIn("Free space", listing)
        check = subprocess.run([sys.executable, SCRIPTS / "vmccheck.py", self.other],
                               capture_output=True, text=True)
        self.assertEqual(check.returncode, 0, check.stdout + check.stderr)
        self.assertIn("VALID", check.stdout)

    def test_spares(self):
        self.assertEqual(vmctool.ecc_calculate(bytes(128)), b"\x77\x7f\x7f")
        self.assertEqual(vmctool.ecc_calculate(b"\x01" + bytes(127)), b"\x70\x00\x7f")
        before = bytearray(vmctool.format_card())
        before[512:528] = b"x" * 16
        self.card.write_bytes(before)
        self.add("SAVE", {"data": b"hello" * 400})
        after = self.card.read_bytes()
        changed = 0
        for i in range(0, len(after), 528):
            page = after[i:i + 512]
            if page == before[i:i + 512]:
                expected = before[i + 512:i + 528]
            else:
                changed += 1
                expected = b"".join(vmctool.ecc_calculate(page[j:j + 128])
                                    for j in range(0, 512, 128)) + bytes(4)
            self.assertEqual(after[i + 512:i + 528], expected, i)
        self.assertGreater(changed, 5)

    def test_isolated_export_layout(self):
        self.add("GAME", {"first": b"abc", "next": b"z" * 1024, "empty": b""})
        subprocess.run([sys.executable, "-I", "-B", SCRIPTS / "vmctool.py", "export",
                        self.card, "GAME"], cwd=self.root, check=True)
        raw = (self.root / "GAME.psu").read_bytes()
        self.assertEqual(len(raw), 5120)
        for offset, name, size, mode in [(0, "GAME", 5, 0x8427), (512, ".", 5, 0x8427),
                                         (1024, "..", 0, 0x8427), (1536, "first", 3, 0x8497),
                                         (3072, "next", 1024, 0x8497), (4608, "empty", 0, 0x8497)]:
            expected = entry(name, size, mode)
            self.assertEqual(raw[offset:offset + 16], expected[:16])
            self.assertEqual(raw[offset + 24:offset + 512], expected[24:])
        self.assertEqual(raw[2048:3072], b"abc" + bytes(1021))
        self.assertEqual(raw[3584:4608], b"z" * 1024)

    def test_full_and_replace(self):
        # Five allocatable clusters hold the root, its extension, a directory and one file.
        self.card.write_bytes(vmctool.format_card(31))
        self.add("A", {"file": b"x"})
        before = self.card.read_bytes()
        self.assertIn("0 bytes (0 clusters)", self.cli("list", self.card))
        self.assertIn("already exists", self.add("A", {}, code=1))
        self.assertIn("free clusters", self.add("B", {}, code=1))
        self.add("A", {"file": bytes(1025)}, "--replace", code=1)
        self.assertEqual(self.card.read_bytes(), before)
        self.assertEqual(list(self.card.parent.iterdir()), [self.card])
        self.add("A", {"file": b"new"}, "--replace")
        self.assertEqual(self.contents(self.card), {"A": {"file": b"new"}})

    def test_merge(self):
        self.add("A", {"a": b"1"})
        self.add("B", {"b": b"2"})
        self.add("C", {})
        self.cli("merge", self.card, self.other, "B")
        self.assertEqual(self.contents(self.other), {"B": {"b": b"2"}})
        before = self.other.read_bytes()
        self.cli("merge", self.card, self.other, code=1)
        self.cli("merge", self.card, self.other, "A", "missing", code=1)
        self.assertEqual(self.other.read_bytes(), before)
        self.add("B", {"b": b"changed"}, "--replace")
        with patch("os.replace", wraps=os.replace) as replace:
            self.cli("merge", self.card, self.other, "--replace")
            replace.assert_called_once()
        self.assertEqual(self.contents(self.other), self.contents(self.card))
        self.other.write_bytes(vmctool.format_card(31))
        before = self.other.read_bytes()
        self.cli("merge", self.card, self.other, code=1)
        self.assertEqual(self.other.read_bytes(), before)

    def test_deleted_slot_reuse(self):
        for name in "ABC":
            self.add(name, {})
        card = vmctool.Card(self.card.read_bytes())
        self.assertEqual(len(card.root_chain), 3)
        data = bytearray(card.data)
        pos = (card.alloc_off + card.root_chain[1]) * 1024
        struct.pack_into("<H", data, pos, 0x427)
        self.card.write_bytes(data)
        self.add("D", {})
        card = vmctool.Card(self.card.read_bytes())
        self.assertEqual(card.slots, {"D": 2, "B": 3, "C": 4})
        self.assertEqual(card.entries[0]["length"], 5)
        sub, _ = card.read_dir(card.entries[2]["cluster"], "D")
        self.assertEqual(struct.unpack_from("<II", sub[0]["raw"], 16), (0, 2))
        self.assertEqual(struct.unpack_from("<II", sub[1]["raw"], 16), (0, 0))

    def test_merge_reclaims_space_across_saves(self):
        self.add("A", {"large": bytes(2048)})
        self.add("B", {})
        self.other.write_bytes(vmctool.format_card(33))
        self.psu.write_bytes(archive("A", {}))
        self.cli("import", self.other, self.psu)
        self.psu.write_bytes(archive("B", {"large": bytes(2048)}))
        self.cli("import", self.other, self.psu)
        self.assertIn("0 bytes (0 clusters)", self.cli("list", self.other))
        self.cli("merge", self.card, self.other, "--replace")
        self.assertEqual(self.contents(self.other), self.contents(self.card))

    def test_list_uses_root_entry_time(self):
        data = archive("SAVE", {"file": b"abc"})
        data[512 + 24:512 + 32] = bytes(8)
        self.psu.write_bytes(data)
        self.cli("import", self.card, self.psu)
        self.assertIn("2024-11-10 09:08:07", self.cli("list", self.card))

    def test_history(self):
        history = self.root / ".vmc-history" / self.card.name
        history.mkdir(parents=True)
        for name in (".tmp.bin", "new.txt", "old.bin", "new.bin"):
            path = history / name
            path.touch()
            os.utime(path, (100, 100) if name == "old.bin" else (300, 300))
        os.utime(self.card, (200, 200))
        before = self.card.read_bytes()
        message = self.add("A", {}, code=1)
        self.assertIn("looks in use", message)
        self.assertIn("--force", message)
        self.assertEqual(before, self.card.read_bytes())
        self.add("A", {}, "--force")
        (history / "new.bin").unlink()
        os.utime(self.card, (100, 100))
        self.add("B", {})

    def test_failed_replace(self):
        before = self.card.read_bytes()
        with patch("os.replace", side_effect=OSError("failed")):
            self.add("SAVE", {}, code=2)
        self.assertEqual(before, self.card.read_bytes())
        self.assertEqual(list(self.card.parent.iterdir()), [self.card])

    def test_invalid_psu(self):
        raw = archive("SAVE", {"data": b"abc"})
        before = self.card.read_bytes()
        bad = [raw[:100], raw[:-1], raw + b"extra"]
        for pos, value in [(0, 0x8497), (4, 1), (4, 99), (1536, 0x8427)]:
            data = raw.copy()
            struct.pack_into("<H", data, pos, value)
            bad.append(data)
        for data in bad:
            self.psu.write_bytes(data)
            self.assertIn("PSU", self.cli("import", self.card, self.psu, code=1))
        self.assertEqual(before, self.card.read_bytes())


if __name__ == "__main__":
    unittest.main()
