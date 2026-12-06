"""romfs: files carried inside an AuroraOS app (.bin), read as romfs:/ paths.

    py sdk/romfs.py list Game.bin
    py sdk/romfs.py extract Game.bin out_folder
    py sdk/romfs.py set Game.bin assets_folder   # add or replace the files
    py sdk/romfs.py strip Game.bin

`aurcc.py build` does `set` itself: an app folder's romfs/ folder, or
--romfs DIR. The format, all little-endian:

    the app       header, ARM9 payload, [AIC1 colour icon, [BNR banner]]
    the pack      "AROM", version 1, file count, bytes of names
                  one 16-byte entry a file: name offset (into the names),
                  data offset (from the pack's start), size, 0
                  the names: paths with "/", no leading "/", each ended by
                  a 0, sorted as bytes with A-Z made a-z (the runtime
                  looks names up ignoring ASCII case); 16-byte aligned
                  the files' data, each at a 16-byte boundary
    the footer    the pack's size, the 0 to 15 zero bytes put before the
                  pack to align it, "ROMFSEND": the file's last 16 bytes

The footer at the end makes the pack easy to find and lets it follow
whatever is before it, so a banner can be added or taken out
(sdk/appbanner.py keeps the pack). The OS reads none of it: the loader
copies the payload alone, and the Home Menu looks only at the icon and the
banner. The app's runtime (sdk/runtime/app_romfs.c) reads the directory
from its own file and each file's bytes straight from the card.
"""
from __future__ import annotations

import argparse
import struct
import sys
from pathlib import Path

MAGIC = b"AROM"
VERSION = 1
FOOTER = b"ROMFSEND"
FOOTER_FMT = "<II8s"
FOOTER_SIZE = 16
ENTRY_FMT = "<IIII"
ALIGN = 16
NAME_MAX = 255
MAX_FILES = 65535
# Folders and files a pack leaves out: editor and OS clutter.
SKIP = {".ds_store", "thumbs.db", "desktop.ini", ".git", ".gitkeep", "__pycache__"}


class RomfsError(Exception):
    pass


def _pad(n: int) -> int:
    return (-n) % ALIGN


def collect(folder: Path) -> list[tuple[str, Path]]:
    """Every file under `folder`, as (name in the pack, path)."""
    folder = Path(folder)
    if not folder.is_dir():
        raise RomfsError(f"not a folder: {folder}")
    out = []
    for p in sorted(folder.rglob("*")):
        rel = p.relative_to(folder)
        if any(part.lower() in SKIP or part.startswith(".") for part in rel.parts):
            continue
        if p.is_file():
            out.append(("/".join(rel.parts), p))
    return out


def make(files: list[tuple[str, bytes]]) -> bytes:
    """A pack (without its footer) of (name, data) pairs."""
    if len(files) > MAX_FILES:
        raise RomfsError(f"{len(files)} files; a pack holds up to {MAX_FILES}")
    seen = {}
    for name, _ in files:
        if not name or name.startswith("/") or "\\" in name or name.endswith("/"):
            raise RomfsError(f"bad name in the pack: {name!r}")
        if any(part in ("", ".", "..") for part in name.split("/")):
            raise RomfsError(f"bad name in the pack: {name!r}")
        enc = name.encode("utf-8")
        if len(enc) > NAME_MAX:
            raise RomfsError(f"name longer than {NAME_MAX} bytes: {name}")
        key = enc.lower()  # ASCII letters only, as the runtime compares them
        if key in seen:
            raise RomfsError(f"two files differ only in case: {seen[key]}, {name}"
                             " (the SD card would not tell them apart either)")
        seen[key] = name
    files = sorted(files, key=lambda f: f[0].encode("utf-8").lower())
    names = bytearray()
    name_off = []
    for name, _ in files:
        name_off.append(len(names))
        names += name.encode("utf-8") + b"\0"
    names += b"\0" * _pad(16 + 16 * len(files) + len(names))
    data_at = 16 + 16 * len(files) + len(names)
    entries = bytearray()
    blob = bytearray()
    for (name, data), noff in zip(files, name_off):
        entries += struct.pack(ENTRY_FMT, noff, data_at + len(blob), len(data), 0)
        blob += data + b"\0" * _pad(len(data))
    head = MAGIC + struct.pack("<III", VERSION, len(files), len(names))
    return bytes(head + entries + names + blob)


def make_from_folder(folder: Path) -> bytes:
    return make([(name, p.read_bytes()) for name, p in collect(folder)])


def read(pack: bytes) -> list[tuple[str, bytes]]:
    """The (name, data) pairs in a pack (without its footer)."""
    if len(pack) < 16 or pack[:4] != MAGIC:
        raise RomfsError("not a romfs pack")
    version, count, names_bytes = struct.unpack_from("<III", pack, 4)
    if version != VERSION:
        raise RomfsError(f"romfs version {version}; this tool reads {VERSION}")
    names_at = 16 + 16 * count
    if names_at + names_bytes > len(pack):
        raise RomfsError("the pack's directory is cut short")
    out = []
    for i in range(count):
        noff, doff, size, _ = struct.unpack_from(ENTRY_FMT, pack, 16 + 16 * i)
        end = pack.index(b"\0", names_at + noff)
        if doff + size > len(pack):
            raise RomfsError("a file runs past the pack")
        out.append((pack[names_at + noff:end].decode("utf-8"), pack[doff:doff + size]))
    return out


def split(image: bytes) -> tuple[bytes, bytes | None]:
    """The app without its pack, and the pack (None when there is none)."""
    if len(image) < FOOTER_SIZE:
        return image, None
    size, gap, magic = struct.unpack_from(FOOTER_FMT, image, len(image) - FOOTER_SIZE)
    if magic != FOOTER:
        return image, None
    start = len(image) - FOOTER_SIZE - size
    if start < 36 or image[start:start + 4] != MAGIC:
        raise RomfsError("the romfs footer points at no pack")
    if gap >= ALIGN or start - gap < 36:
        gap = 0
    return image[:start - gap], image[start:len(image) - FOOTER_SIZE]


def attach(image: bytes, pack: bytes | None) -> bytes:
    """The app with `pack` as its romfs, replacing any it had; None or an
    empty pack takes it out."""
    head, _ = split(image)
    if not pack:
        return head
    # The pack starts on a 16-byte boundary of the file, as its data expects.
    gap = _pad(len(head))
    return head + b"\0" * gap + pack + struct.pack(FOOTER_FMT, len(pack), gap, FOOTER)


def summary(pack: bytes) -> str:
    files = read(pack)
    total = sum(len(d) for _, d in files)
    return f"{len(files)} file{'s' if len(files) != 1 else ''}, {total:,} bytes"


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(prog="romfs",
                                 description="Files carried inside an AuroraOS app, read as romfs:/.")
    sub = ap.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("list", help="list the files in an app")
    s.add_argument("app")
    s = sub.add_parser("extract", help="copy an app's files out")
    s.add_argument("app")
    s.add_argument("folder")
    s = sub.add_parser("set", help="put a folder's files in an app, replacing its romfs")
    s.add_argument("app")
    s.add_argument("folder")
    s.add_argument("-o", "--output", help="write here instead of changing the app")
    s = sub.add_parser("strip", help="take an app's files out")
    s.add_argument("app")
    s.add_argument("-o", "--output", help="write here instead of changing the app")
    a = ap.parse_args(argv)
    try:
        image = Path(a.app).read_bytes()
        if image[:4] not in (b"AURC", b"AUR1", b"AOS1"):
            raise RomfsError(f"{a.app}: not an Aurora app")
        _, pack = split(image)
        if a.cmd == "list":
            if not pack:
                print(f"{a.app}: no romfs")
                return 0
            for name, data in read(pack):
                print(f"{len(data):>12,}  romfs:/{name}")
            print(f"{a.app}: {summary(pack)}")
        elif a.cmd == "extract":
            if not pack:
                raise RomfsError(f"{a.app}: no romfs")
            for name, data in read(pack):
                dest = Path(a.folder, *name.split("/"))
                dest.parent.mkdir(parents=True, exist_ok=True)
                dest.write_bytes(data)
            print(f"{a.folder}: {summary(pack)}")
        else:
            new = make_from_folder(Path(a.folder)) if a.cmd == "set" else None
            out = attach(image, new)
            dest = Path(a.output or a.app)
            dest.write_bytes(out)
            print(f"{dest}: {len(out):,} bytes"
                  + (f"; romfs {summary(new)}" if new else "; no romfs"))
    except (RomfsError, OSError) as e:
        print(f"error: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
