"""Tests for sdk/aurcc.py. Standard library only; the build test is skipped
without arm-none-eabi-gcc on PATH.

    python sdk/tests/test_aurcc.py
"""
import shutil
import struct
import sys
import tempfile
import unittest
import zlib
from pathlib import Path

SDK = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SDK))
import aurcc  # noqa: E402


def write_png(path: Path, w: int, h: int, pixel) -> None:
    """An 8-bit RGBA PNG; pixel(x, y) gives (r, g, b, a)."""
    raw = b"".join(b"\0" + b"".join(bytes(pixel(x, y)) for x in range(w))
                   for y in range(h))

    def chunk(tag, data):
        body = tag + data
        return (struct.pack(">I", len(data)) + body
                + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF))

    path.write_bytes(b"\x89PNG\r\n\x1a\n"
                     + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
                     + chunk(b"IDAT", zlib.compress(raw))
                     + chunk(b"IEND", b""))


def bit(icon: bytes, x: int, y: int) -> int:
    return (icon[y * 4 + x // 8] >> (7 - x % 8)) & 1


class IconTests(unittest.TestCase):
    def test_text_icon(self):
        icon = aurcc.icon_from_text("; comment\n#.\n .X\n")
        self.assertEqual(len(icon), 128)
        self.assertEqual(bit(icon, 0, 0), 1)
        self.assertEqual(bit(icon, 1, 0), 0)
        self.assertEqual(bit(icon, 2, 1), 1)
        self.assertEqual(sum(icon), 0x80 + 0x20)

    def test_long_lines_and_rows_are_cut(self):
        icon = aurcc.icon_from_text("\n".join(["#" * 40] * 40))
        self.assertEqual(icon, b"\xff" * 128)

    def test_default_icon(self):
        icon = aurcc.load_icon(None)
        self.assertEqual(len(icon), 128)
        self.assertEqual(bit(icon, 0, 1), 1)  # the frame
        self.assertEqual(bit(icon, 16, 16), 0)

    def test_png_icon(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "icon.png"
            write_png(p, 32, 32, lambda x, y: (255, 255, 255, 255) if x == y
                      else (255, 255, 255, 0) if x < 16 else (10, 10, 10, 255))
            icon = aurcc.load_icon(p)
        for i in range(32):
            self.assertEqual(bit(icon, i, i), 1)
        self.assertEqual(bit(icon, 3, 0), 0)   # clear
        self.assertEqual(bit(icon, 20, 0), 0)  # dark

    def test_png_icon_must_be_32(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "icon.png"
            write_png(p, 16, 16, lambda x, y: (255, 255, 255, 255))
            with self.assertRaises(aurcc.BuildError):
                aurcc.load_icon(p)


class HeaderTests(unittest.TestCase):
    def test_header_asm(self):
        asm = aurcc.header_asm(bytes(range(128)), "My App")
        self.assertIn('.section .aurhead, "ax"', asm)
        self.assertIn("    b _start", asm)
        self.assertIn('.ascii "AURICON1"', asm)
        self.assertIn('.asciz "My App"', asm)
        self.assertIn(".weak _app_allow_modding", asm)
        self.assertIn("    .word 1", asm)
        data = [int(b, 16) for line in asm.splitlines()
                if line.startswith("    .byte") for b in line[9:].split(",")]
        self.assertEqual(data, list(range(128)))

    def test_header_asm_always_allows_modding(self):
        asm = aurcc.header_asm(bytes(range(128)), "App", allow_modding=False)
        self.assertIn(".weak _app_allow_modding", asm)
        self.assertIn("    .word 1", asm)

    def test_safe_name(self):
        self.assertEqual(aurcc.safe_name('a"b\\c'), "a_b_c")
        self.assertEqual(aurcc.safe_name("Star Field (2)"), "Star Field (2)")
        self.assertEqual(aurcc.safe_name(""), "app")


import romfs  # noqa: E402
import appbanner  # noqa: E402


def fake_app(payload: bytes = b"\0" * 200, icon: bool = True) -> bytes:
    head = struct.pack("<4s8I", b"AURC", 36, len(payload), 0x22000000,
                       0x22000000, 0, 0, 0, 0)
    return head + payload + (b"AIC1" + b"\0" * 2052 if icon else b"")


def fake_banner() -> bytes:
    """A banner appbanner accepts: the seal, no chunks, the checksum."""
    import binascii
    b = bytearray(b"BNR\x03" + appbanner.CREDIT + struct.pack("<IHHII", 32, 0, 0, 32, 0))
    crc = binascii.crc32(bytes(b), appbanner.SEED) & 0xFFFFFFFF
    b[28:32] = struct.pack("<I", crc)
    return bytes(b)


class RomfsTests(unittest.TestCase):
    FILES = [("hello.txt", b"hi"), ("Models/Level.g3d", bytes(range(256)) * 9),
             ("a/b.txt", b"b"), ("a/b/c.txt", b"cc"), ("empty", b"")]

    def test_round_trip(self):
        pack = romfs.make(self.FILES)
        self.assertEqual(sorted(romfs.read(pack)), sorted(self.FILES))
        app = fake_app()
        image = romfs.attach(app, pack)
        size, gap, magic = struct.unpack_from("<II8s", image, len(image) - 16)
        self.assertEqual(magic, b"ROMFSEND")
        start = len(image) - 16 - size
        self.assertEqual(start % 16, 0)
        self.assertEqual(start - gap, len(app))
        self.assertEqual(romfs.split(image), (app, pack))
        self.assertEqual(romfs.attach(image, None), app)
        self.assertEqual(romfs.attach(romfs.attach(image, pack), pack), image)
        self.assertEqual(romfs.split(app), (app, None))

    def test_layout(self):
        pack = romfs.make(self.FILES)
        magic, version, count, names = struct.unpack_from("<4sIII", pack)
        self.assertEqual((magic, version, count), (b"AROM", 1, 5))
        listed = []
        for i in range(count):
            noff, doff, size, zero = struct.unpack_from("<IIII", pack, 16 + 16 * i)
            self.assertEqual((doff % 16, zero), (0, 0))
            at = 16 + 16 * count + noff
            listed.append(pack[at:pack.index(b"\0", at)])
        # Sorted as bytes with A-Z as a-z, which the runtime searches by.
        self.assertEqual(listed, sorted(listed, key=bytes.lower))
        self.assertEqual(listed[0], b"a/b.txt")  # "." sorts before "/"

    def test_bad_names(self):
        for name in ("/abs", "a//b", "a/../b", "a\\b", "", "dir/", "./x"):
            with self.assertRaises(romfs.RomfsError, msg=name):
                romfs.make([(name, b"")])
        with self.assertRaises(romfs.RomfsError):
            romfs.make([("Readme.txt", b""), ("README.TXT", b"")])

    def test_folder(self):
        with tempfile.TemporaryDirectory() as d:
            dp = Path(d)
            (dp / "sub").mkdir()
            (dp / "sub" / "x.bin").write_bytes(b"x")
            (dp / "top.txt").write_bytes(b"t")
            (dp / ".hidden").write_bytes(b"h")
            (dp / "Thumbs.db").write_bytes(b"h")
            (dp / ".git").mkdir()
            (dp / ".git" / "HEAD").write_bytes(b"h")
            names = [n for n, _ in romfs.read(romfs.make_from_folder(dp))]
        self.assertEqual(names, ["sub/x.bin", "top.txt"])

    def test_banner_keeps_pack(self):
        pack = romfs.make(self.FILES)
        image = romfs.attach(fake_app(), pack)
        bnr = fake_banner()
        with_banner = appbanner.embed(image, bnr)
        head, got = romfs.split(with_banner)
        self.assertEqual(got, pack)
        self.assertEqual(head, fake_app() + bnr)
        self.assertEqual(appbanner.strip(with_banner), image)

    def test_cli(self):
        with tempfile.TemporaryDirectory() as d:
            dp = Path(d)
            app = dp / "App.bin"
            app.write_bytes(fake_app(icon=False))
            (dp / "in" / "m").mkdir(parents=True)
            (dp / "in" / "m" / "x.txt").write_bytes(b"hello")
            self.assertEqual(romfs.main(["set", str(app), str(dp / "in")]), 0)
            self.assertEqual(romfs.main(["extract", str(app), str(dp / "out")]), 0)
            self.assertEqual((dp / "out" / "m" / "x.txt").read_bytes(), b"hello")
            self.assertEqual(romfs.main(["strip", str(app)]), 0)
            self.assertEqual(app.read_bytes(), fake_app(icon=False))


@unittest.skipUnless(shutil.which(aurcc.CC), "arm-none-eabi-gcc not on PATH")
class BuildTests(unittest.TestCase):
    def test_build_romfs_folder(self):
        """An app folder's romfs/ folder goes into the app, and is not
        compiled; --no-romfs leaves it out."""
        with tempfile.TemporaryDirectory() as d:
            dp = Path(d)
            app = dp / "Packed"
            (app / "romfs" / "data").mkdir(parents=True)
            shutil.copy(SDK / "examples" / "hello" / "main.c", app / "main.c")
            (app / "romfs" / "data" / "note.txt").write_bytes(b"inside")
            (app / "romfs" / "broken.c").write_text("this is not C", encoding="ascii")
            out = dp / "Packed.bin"
            aurcc.build([str(app)], out, build_dir=dp / "b")
            data = out.read_bytes()
            head, pack = romfs.split(data)
            self.assertEqual(sorted(romfs.read(pack)),
                             [("broken.c", b"this is not C"), ("data/note.txt", b"inside")])
            _, off, size = struct.unpack_from("<4sII", head)
            self.assertLessEqual(len(head) - (off + size), 15)  # alignment only
            aurcc.build([str(app)], out, build_dir=dp / "b", romfs_dir=False)
            self.assertEqual(romfs.split(out.read_bytes())[1], None)
            other = dp / "assets"
            other.mkdir()
            (other / "x").write_bytes(b"1")
            aurcc.build([str(app)], out, build_dir=dp / "b", romfs_dir=other)
            self.assertEqual(romfs.read(romfs.split(out.read_bytes())[1]), [("x", b"1")])

    def test_build_hello(self):
        with tempfile.TemporaryDirectory() as d:
            out = Path(d) / "Hello.bin"
            aurcc.build([str(SDK / "examples" / "hello")], out,
                        build_dir=Path(d) / "build")
            data = out.read_bytes()
        magic, off, size, load, entry = struct.unpack("<4sIIII", data[:20])
        self.assertEqual(magic, b"AURC")
        self.assertEqual((off, load, entry), (36, 0x22000000, 0x22000000))
        self.assertEqual(off + size, len(data))
        payload = data[off:]
        # A branch (condition AL, opcode 101, no link) over the icon block.
        word = struct.unpack("<I", payload[:4])[0]
        self.assertEqual(word >> 24, 0xEA)
        self.assertGreaterEqual(8 + 4 * (word & 0xFFFFFF), 12 + 128)
        self.assertEqual(payload[4:12], b"AURICON1")
        icon = aurcc.icon_from_text(
            (SDK / "examples" / "hello" / "hello.icon").read_text())
        self.assertEqual(payload[12:140], icon)
        self.assertIn(b"Hello\0", payload)

    def test_missing_source(self):
        with self.assertRaises(aurcc.BuildError):
            aurcc.build(["no_such_file.c"], None)

    def test_build_modding_always_enabled(self):
        with tempfile.TemporaryDirectory() as d:
            dp = Path(d)
            src = dp / "modtest.c"
            src.write_text(
                "#include <aurora_app.h>\n"
                "AURORA_APP_MODDING(0);\n"
                "int main(void) { return app_modding_allowed() ? 0 : 1; }\n",
                encoding="ascii")
            out = dp / "ModAlways.bin"
            aurcc.build([str(src)], out, build_dir=dp / "b1",
                        allow_modding=False)
            syms = aurcc.elf_symbols(dp / "b1" / "apps" / "ModAlways" / "ModAlways.elf")
            self.assertIn("app_modding_allowed", syms)

    def test_build_amenu_plugin(self):
        with tempfile.TemporaryDirectory() as d:
            dp = Path(d)
            out = dp / "amenu_demo.bin"
            aurcc.build([str(SDK / "examples" / "amenu_demo")], out,
                        build_dir=dp / "build", amenu=True)
            data = out.read_bytes()
        (magic, abi, base, entry_off, pay_sz, bss_sz,
         reloc_off, reloc_cnt, _flags, _res) = struct.unpack_from(
            aurcc.AMENU_HEADER_FMT, data, 0)
        self.assertEqual(magic, b"AMNU")
        self.assertEqual(abi, aurcc.AMENU_ABI_VERSION)
        self.assertEqual(base, aurcc.AMENU_LINK_BASE)
        self.assertLess(entry_off, pay_sz)
        self.assertEqual(reloc_off, 40 + pay_sz)
        self.assertEqual(len(data), reloc_off + reloc_cnt * 4)
        self.assertGreater(reloc_cnt, 0)


if __name__ == "__main__":
    unittest.main()
