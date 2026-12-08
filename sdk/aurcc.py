"""aurcc: builds AuroraOS apps written in C.

    python sdk/aurcc.py build main.c -o Hello.bin --icon hello.icon
    python sdk/aurcc.py build sdk/examples/hello      # every .c in a folder
    python sdk/aurcc.py build MyGame --romfs assets    # files inside the app
    python sdk/aurcc.py new MyApp                      # start a project
    python sdk/aurcc.py version

Sources are compiled with AuroraOS's ARM9 flags and linked with the SDK
runtime (sdk/runtime), the OS code it reuses (src/) and devkitARM's newlib,
then packed as an AURC app (a C app) for SD:/Aurora/Apps/C, with any files
for romfs:/ after it (an app folder's romfs/ folder, or --romfs; see
sdk/romfs.py). Needs devkitARM's
arm-none-eabi-gcc on PATH and Python 3.8+.
"""
from __future__ import annotations

import argparse
import concurrent.futures
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

__version__ = "1.3"

SDK_DIR = Path(__file__).resolve().parent
AURORA_ROOT = SDK_DIR.parent
SDK_INCLUDE = SDK_DIR / "include"
RUNTIME_DIR = SDK_DIR / "runtime"
OS_INCLUDE = AURORA_ROOT / "include"
OS_SRC = AURORA_ROOT / "src"
LINKER_SCRIPT = RUNTIME_DIR / "app.ld"
AMENU_LINKER_SCRIPT = RUNTIME_DIR / "amenu.ld"
DEFAULT_BUILD_DIR = SDK_DIR / "build"
PNG_READER = AURORA_ROOT / "tools" / "png_read.py"

AMENU_LINK_BASE = 0x27000000
AMENU_ABI_VERSION = 1
AMENU_HEADER_FMT = "<4sIIIIIIIII"  # include/amenu.h AmenuFileHeader, 40 bytes
AMENU_CFLAGS = [
    "-mcpu=arm946e-s", "-march=armv5te", "-marm", "-mno-unaligned-access",
    "-ffreestanding", "-fno-builtin", "-Wall", "-Wextra", "-g",
    "-ffunction-sections", "-fdata-sections", "-I" + str(SDK_INCLUDE),
]

RUNTIME_SOURCES = [RUNTIME_DIR / n for n in (
    "app_start.s", "app_main.c", "app_gfx.c", "app_console.c", "app_hid.c",
    "app_sound.c", "app_cam.c", "app_fs.c", "app_sys.c", "app_syscalls.c",
    "app_net.c", "app_socket.c", "app_dirent.c", "app_g3d.c",
    "app_g3d_model.c", "app_g3d_gltf.c", "app_g3d_world.c", "app_cgltf.c",
    "app_romfs.c", "app_g2d.c", "app_music.c")]
# The OS's own code: drawing, GPU presents, touch, the timer, I2C (HOME, the
# clock, the battery), FatFs and the SD driver, images, WAV, the crash screen,
# the network (AppNet.c, with the join's request and WPA2 key, and HTTPS:
# Tls.c, its roots and the TCP rings, over BearSSL from lib/bearssl), and 3D
# (P3d9.c's PICA200 command lists, Stereo9.c's 3D slider and screen).
# --gc-sections keeps only what an app reaches.
OS_SOURCES = [OS_SRC / n for n in (
    "screen.c", "i2c.c", "power.c", "model.c", "assets.c", "image.c",
    "jpeg.c", "wavload.c", "container.c", "ff.c", "ffunicode.c", "diskio.c",
    "sdmmc.c",
    "os/Gpu9.c", "os/Touch9.c", "os/Timer9.c", "os/crash.c", "os/crash.s",
    "os/AppNet.c", "os/WiFiJoin.c", "os/Crypto.c", "os/WiFiTcp.c",
    "os/WiFiUdp.c",
    "os/Tls.c", "os/TlsRoots.c", "os/Json.c", "os/P3d9.c", "os/Stereo9.c")]
BEARSSL = AURORA_ROOT / "lib" / "bearssl"
CGLTF = AURORA_ROOT / "lib" / "cgltf"  # glTF models (app_cgltf.c)
BEARSSL_SOURCES = sorted((BEARSSL / "src").glob("*/*.c"))

CC = "arm-none-eabi-gcc"
OBJCOPY = "arm-none-eabi-objcopy"
NM = "arm-none-eabi-nm"

ARCH = ["-mcpu=arm946e-s", "-march=armv5te", "-marm", "-mthumb-interwork"]
# The runtime and the OS code build as the OS does (Makefile), freestanding.
RUNTIME_CFLAGS = ARCH + [
    "-ffreestanding", "-fno-builtin", "-Wall", "-Wextra", "-g", "-O2",
    "-ffunction-sections", "-fdata-sections",
    "-I" + str(SDK_INCLUDE), "-I" + str(OS_INCLUDE), "-I" + str(RUNTIME_DIR),
    "-I" + str(BEARSSL / "inc"), "-I" + str(CGLTF)]
BEARSSL_CFLAGS = ARCH + [
    "-ffreestanding", "-fno-builtin", "-Wall", "-Wextra", "-g", "-O2",
    "-ffunction-sections", "-fdata-sections",
    "-I" + str(BEARSSL / "inc"), "-I" + str(BEARSSL / "src")]
# Apps get the hosted C library, and <cgltf.h> (its code is in the runtime).
APP_CFLAGS = ARCH + ["-Wall", "-Wextra", "-g", "-ffunction-sections",
                     "-fdata-sections", "-I" + str(SDK_INCLUDE),
                     "-I" + str(CGLTF)]
LIBS = ["-Wl,--start-group", "-lc", "-lm", "-lgcc", "-Wl,--end-group"]

LOAD_ADDR = 0x22000000
HEADER_FMT = "<4sIIIIIIII"  # include/loader.h aos_header_t, 36 bytes

ICON_SIZE = 32
ICON_BYTES = ICON_SIZE * ICON_SIZE // 8
ICON_MAGIC = "AURICON1"
ICON_ON = set("#*XO@8")

INSTALL_HINT = (
    "arm-none-eabi-gcc was not found on PATH.\n"
    "Install devkitPro's devkitARM (https://devkitpro.org/wiki/Getting_Started)\n"
    "and put its bin folder on PATH, e.g. C:\\devkitPro\\devkitARM\\bin.")


class BuildError(Exception):
    pass


def find_tool(name: str) -> str:
    path = shutil.which(name)
    if not path:
        raise BuildError(INSTALL_HINT if name == CC else
                         f"{name} was not found on PATH (part of devkitARM).")
    return path


def tool_env() -> dict:
    """gcc falls back to an unwritable folder (C:\\WINDOWS on Windows) when
    the temp variables are empty, so they are always set."""
    env = dict(os.environ)
    tmp = tempfile.gettempdir()
    for var in ("TMPDIR", "TMP", "TEMP"):
        if not env.get(var):
            env[var] = tmp
    return env


def run(cmd: list, verbose: bool) -> None:
    cmd = [str(c) for c in cmd]
    if verbose:
        print("  $ " + " ".join(cmd))
    proc = subprocess.run(cmd, capture_output=True, text=True, env=tool_env())
    out = (proc.stdout + proc.stderr).strip()
    if proc.returncode != 0:
        raise BuildError(out or f"{cmd[0]} failed ({proc.returncode})")
    if out:
        print(out)


def icon_from_text(text: str) -> bytes:
    """32 lines of 32 columns; # * X O @ 8 are on; lines starting with ; are
    comments (the format Auric uses)."""
    rows = [ln.rstrip("\r\n") for ln in text.split("\n")
            if not ln.lstrip().startswith(";")]
    out = bytearray(ICON_BYTES)
    for r in range(ICON_SIZE):
        row = rows[r] if r < len(rows) else ""
        for c in range(min(ICON_SIZE, len(row))):
            if row[c] in ICON_ON:
                out[r * 4 + c // 8] |= 0x80 >> (c % 8)
    return bytes(out)


def icon_from_png(path: Path) -> bytes:
    """A 32x32 PNG: light, solid pixels are on."""
    sys.path.insert(0, str(PNG_READER.parent))
    try:
        import png_read  # type: ignore
        w, h, px = png_read.read(str(path))
    except (AssertionError, OSError, ValueError, KeyError) as e:
        raise BuildError(f"cannot read icon {path}: {e}")
    finally:
        sys.path.pop(0)
    if (w, h) != (ICON_SIZE, ICON_SIZE):
        raise BuildError(f"icon {path} is {w}x{h}; it must be 32x32")
    out = bytearray(ICON_BYTES)
    for y in range(ICON_SIZE):
        for x in range(ICON_SIZE):
            r, g, b, a = px[(y * w + x) * 4:(y * w + x) * 4 + 4]
            if a >= 128 and (r * 299 + g * 587 + b * 114) >= 128000:
                out[y * 4 + x // 8] |= 0x80 >> (x % 8)
    return bytes(out)


DEFAULT_ICON = """\
 ##############################
################################
##                            ##
##                            ##
##          ########          ##
##        ############        ##
##       ####      ####       ##
##      ###          ###      ##
##     ###                    ##
##     ###                    ##
##    ###                     ##
##    ###                     ##
##    ###                     ##
##    ###                     ##
##    ###                     ##
##    ###                     ##
##    ###                     ##
##    ###                     ##
##    ###                     ##
##    ###                     ##
##     ###                    ##
##     ###                    ##
##      ###          ###      ##
##       ####      ####       ##
##        ############        ##
##          ########          ##
##                            ##
##                            ##
##                            ##
##                            ##
################################
 ##############################
"""


def load_icon(path: Path | None) -> bytes:
    if path is None:
        return icon_from_text(DEFAULT_ICON)
    if path.suffix.lower() == ".png":
        return icon_from_png(path)
    try:
        return icon_from_text(path.read_text(encoding="utf-8"))
    except OSError as e:
        raise BuildError(f"cannot read icon {path}: {e}")


def header_asm(icon: bytes, name: str, allow_modding: bool = True) -> str:
    """The app header the Home Menu reads (docs/apps.md, "Per-app icons"),
    the default name app_path() falls back on, and _app_allow_modding, which
    is always 1 (plugins may mod every app; allow_modding is ignored)."""
    lines = [
        '.section .aurhead, "ax"',
        ".arm",
        ".global _aur_header",
        "_aur_header:",
        "    b _start",
        f'    .ascii "{ICON_MAGIC}"',
    ]
    for i in range(0, ICON_BYTES, 16):
        lines.append("    .byte " + ", ".join(f"0x{b:02x}" for b in icon[i:i + 16]))
    lines += [
        '.section .rodata._app_default_name, "a"',
        ".global _app_default_name",
        ".type _app_default_name, %object",
        "_app_default_name:",
        f'    .asciz "{name}"',
        ".size _app_default_name, .-_app_default_name",
        '.section .rodata._app_allow_modding, "a"',
        ".weak _app_allow_modding",
        ".type _app_allow_modding, %object",
        ".align 2",
        "_app_allow_modding:",
        "    .word 1",
        ".size _app_allow_modding, .-_app_allow_modding",
    ]
    return "\n".join(lines) + "\n"


def obj_name(src: Path, root: Path) -> str:
    try:
        rel = src.resolve().relative_to(root.resolve())
    except ValueError:
        rel = Path(src.name)
    return re.sub(r"[^A-Za-z0-9_.-]", "_", str(rel)) + ".o"


def newest(paths) -> float:
    return max((p.stat().st_mtime for p in paths if p.exists()), default=0.0)


def compile_all(jobs: list, verbose: bool) -> None:
    """jobs: (source, object, flags); runs gcc on several at once."""
    def one(job):
        src, obj, flags = job
        run([CC, *flags, "-c", src, "-o", obj], verbose)
    workers = min(len(jobs), os.cpu_count() or 2) or 1
    with concurrent.futures.ThreadPoolExecutor(workers) as pool:
        for f in [pool.submit(one, j) for j in jobs]:
            f.result()


def runtime_objects(build_dir: Path, rebuild: bool, verbose: bool) -> list:
    """The runtime and OS objects, compiled once and reused until a source,
    a header or this script changes."""
    out = build_dir / "runtime"
    out.mkdir(parents=True, exist_ok=True)
    deps = newest([*OS_INCLUDE.glob("*.h"), *SDK_INCLUDE.rglob("*.h"),
                   *RUNTIME_DIR.glob("*.h"), *(BEARSSL / "inc").glob("*.h"),
                   *(BEARSSL / "src").glob("*.h"), *CGLTF.glob("*.h"),
                   Path(__file__)])
    jobs, objs = [], []
    for src in RUNTIME_SOURCES + OS_SOURCES + BEARSSL_SOURCES:
        if src.parent == RUNTIME_DIR:
            obj, flags = out / obj_name(src, RUNTIME_DIR), RUNTIME_CFLAGS
        elif src in BEARSSL_SOURCES:
            obj = out / ("bearssl_" + obj_name(src, BEARSSL / "src"))
            flags = BEARSSL_CFLAGS
        else:
            obj, flags = out / ("os_" + obj_name(src, OS_SRC)), RUNTIME_CFLAGS
        objs.append(obj)
        if (rebuild or not obj.exists()
                or obj.stat().st_mtime < max(deps, src.stat().st_mtime)):
            jobs.append((src, obj, ARCH if src.suffix == ".s" else flags))
    if jobs:
        print(f"Compiling the SDK runtime ({len(jobs)} files)...")
        compile_all(jobs, verbose)
    return objs


def collect_sources(inputs: list) -> tuple:
    """Files as given; folders give every .c (and .s) inside them. Also returns
    the first .icon or .png called icon in a given folder."""
    sources, icon = [], None
    for item in inputs:
        p = Path(item)
        if p.is_dir():
            found = sorted([*p.rglob("*.c"), *p.rglob("*.s")])
            found = [f for f in found
                     if not {"build", "romfs"} & set(f.relative_to(p).parts)]
            if not found:
                raise BuildError(f"no .c files in {p}")
            sources += found
            if icon is None:
                icons = sorted(p.glob("*.icon")) or sorted(p.glob("icon.png"))
                icon = icons[0] if icons else None
        elif p.is_file():
            sources.append(p)
        else:
            raise BuildError(f"not found: {p}")
    return sources, icon


def drop_runtime_sources(sources: list) -> list:
    """Sources the runtime already builds (src/os/P3d9.c and Stereo9.c, which
    3D apps listed themselves before SDK 1.8) would be linked twice."""
    have = {p.resolve() for p in RUNTIME_SOURCES + OS_SOURCES}
    kept = [s for s in sources if s.resolve() not in have]
    for s in sources:
        if s.resolve() in have:
            print(f"Note: {s} is part of the SDK runtime; not built again.")
    if not kept:
        raise BuildError("no sources of the app's own")
    return kept


def safe_name(name: str) -> str:
    return re.sub(r'[^A-Za-z0-9 _.()+-]', "_", name)[:64] or "app"


def video_objects(work: Path, build_dir: Path, verbose: bool) -> list:
    """The engine as an object holding its binary, and the ARM9 side of video."""
    sys.path.insert(0, str(SDK_DIR / "video11"))
    import build as video11_build
    blob = video11_build.build(build_dir / "video11", verbose)
    out = blob.parent / "video11_blob.o"
    if not out.exists() or out.stat().st_mtime < blob.stat().st_mtime:
        # From the blob's folder, so the symbols do not take a path's name.
        r = subprocess.run([find_tool(OBJCOPY), "-I", "binary", "-O", "elf32-littlearm",
                            "-B", "arm", "--rename-section",
                            ".data=.rodata.video11,alloc,load,readonly,data,contents",
                            blob.name, out.name], cwd=blob.parent, env=tool_env(),
                           capture_output=True, text=True)
        if r.returncode:
            raise BuildError(r.stderr)
    objs = [out]
    jobs = []
    for name in ("app_video.c", "app_fmp4.c"):
        o = work / ("rt_" + name[:-2] + ".o")
        objs.append(o)
        jobs.append((RUNTIME_DIR / name, o, RUNTIME_CFLAGS + ["-fbuiltin"]))
    compile_all(jobs, verbose)
    return objs


def build(inputs: list, output: Path | None, *, icon: Path | None = None,
          build_dir: Path = DEFAULT_BUILD_DIR, cflags: list | None = None,
          opt: str = "2", magic: str = "AURC", rebuild: bool = False,
          video: bool = False, verbose: bool = False,
          banner: Path | None = None, allow_modding: bool = True,
          amenu: bool = False, romfs_dir: Path | None | bool = None) -> Path:
    """romfs_dir: the folder whose files the app reads as romfs:/; None
    takes an app folder's romfs/ folder when there is one, False none."""
    if amenu:
        return build_amenu(inputs, output, build_dir=build_dir, cflags=cflags,
                           opt=opt, verbose=verbose)
    find_tool(CC)
    find_tool(OBJCOPY)
    sources, found_icon = collect_sources(inputs)
    sources = drop_runtime_sources(sources)
    icon = icon or found_icon
    first = Path(inputs[0])
    stem = first.resolve().name if first.is_dir() else first.stem
    if output is None:
        output = Path(stem + ".bin")
    name = safe_name(output.stem)
    if romfs_dir is None and first.is_dir() and (first / "romfs").is_dir():
        romfs_dir = first / "romfs"
    sys.path.insert(0, str(SDK_DIR))
    import romfs
    pack = None
    if romfs_dir:
        try:
            pack = romfs.make_from_folder(Path(romfs_dir))
        except romfs.RomfsError as e:
            raise BuildError(f"romfs: {e}")
        if not romfs.read(pack):
            pack = None  # an empty folder: nothing to carry

    runtime = runtime_objects(build_dir, rebuild, verbose)

    work = build_dir / "apps" / re.sub(r"[^A-Za-z0-9_.-]", "_", name)
    work.mkdir(parents=True, exist_ok=True)
    head_s = work / "app_header.s"
    head_s.write_text(header_asm(load_icon(icon), name,
                                 allow_modding=allow_modding),
                      encoding="ascii")
    head_o = work / "app_header.o"

    flags = APP_CFLAGS + [f"-O{opt}"] + (cflags or [])
    jobs = [(head_s, head_o, ARCH)]
    app_objs = []
    common = Path(os.path.commonpath([str(s.resolve().parent) for s in sources]))
    for src in sources:
        obj = work / obj_name(src, common)
        app_objs.append(obj)
        jobs.append((src, obj, ARCH if src.suffix == ".s" else flags))
    compile_all(jobs, verbose)
    if video:
        app_objs += video_objects(work, build_dir, verbose)

    elf = work / (name + ".elf")
    payload = work / (name + ".payload")
    run([CC, *ARCH, "-T", LINKER_SCRIPT, "-nostartfiles", "-nostdlib",
         "-Wl,--gc-sections", "-Wl,--build-id=none",
         "-Wl,--no-warn-rwx-segments", f"-Wl,-Map,{work / (name + '.map')}",
         head_o, *runtime, *app_objs, *LIBS, "-o", elf], verbose)
    run([OBJCOPY, "-O", "binary", elf, payload], verbose)

    data = payload.read_bytes()
    header = struct.pack(HEADER_FMT, magic.encode("ascii"), 36, len(data),
                         LOAD_ADDR, LOAD_ADDR, 0, 0, 0, 0)
    output.parent.mkdir(parents=True, exist_ok=True)
    image = header + data
    if banner is not None:
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        import appbanner
        try:
            image = appbanner.embed(image, Path(banner).read_bytes())
        except ValueError as e:
            raise BuildError(f"{banner}: {e}")
    image = romfs.attach(image, pack)
    output.write_bytes(image)

    end = bss_end(elf)
    print(f"Built {output} ({len(image):,} bytes"
          + (f"; uses memory to {end:#010x}" if end else "")
          + (f"; romfs: {romfs.summary(pack)}" if pack else "") + ")")
    return output


def elf_symbols(elf: Path) -> dict[str, int]:
    nm = shutil.which(NM)
    if not nm:
        return {}
    proc = subprocess.run([nm, str(elf)], capture_output=True, text=True,
                          env=tool_env())
    syms: dict[str, int] = {}
    for line in proc.stdout.splitlines():
        parts = line.split()
        if len(parts) == 3:
            try:
                syms[parts[2]] = int(parts[0], 16)
            except ValueError:
                pass
    return syms


def bss_end(elf: Path) -> int:
    return elf_symbols(elf).get("_app_bss_end", 0)


def extract_amenu_relocs(elf_bytes: bytes, payload_size: int) -> list[int]:
    """Read R_ARM_ABS32 / R_ARM_TARGET1 offsets from an ELF32 linked with
    --emit-relocs, returning sorted offsets relative to AMENU_LINK_BASE."""
    if len(elf_bytes) < 52 or elf_bytes[:4] != b"\x7fELF":
        raise BuildError("invalid ELF output when packing amenu plugin")
    _, _, _, _, _, _, shoff, _, _, _, _, shentsize, shnum, _ = struct.unpack_from(
        "<16sHHIIIIIHHHHHH", elf_bytes, 0)
    sections = []
    for i in range(shnum):
        off = shoff + i * shentsize
        sections.append(struct.unpack_from("<IIIIIIIIII", elf_bytes, off))

    relocs: set[int] = set()
    SHT_RELA, SHT_NOBITS, SHT_REL = 4, 8, 9
    SHF_ALLOC = 0x2
    for sh in sections:
        _, sh_type, _, _, sh_offset, sh_size, _, sh_info, _, sh_entsize = sh
        if sh_type not in (SHT_REL, SHT_RELA):
            continue
        if sh_info >= len(sections):
            continue
        _, t_type, t_flags, *_ = sections[sh_info]
        if not (t_flags & SHF_ALLOC) or t_type == SHT_NOBITS:
            continue
        stride = sh_entsize or (12 if sh_type == SHT_RELA else 8)
        for pos in range(sh_offset, sh_offset + sh_size, stride):
            r_offset, r_info = struct.unpack_from("<II", elf_bytes, pos)
            r_type = r_info & 0xFF
            if r_type in (2, 38):  # R_ARM_ABS32, R_ARM_TARGET1
                if AMENU_LINK_BASE <= r_offset < AMENU_LINK_BASE + payload_size:
                    relocs.add(r_offset - AMENU_LINK_BASE)
    return sorted(relocs)


def build_amenu(inputs: list, output: Path | None, *,
                build_dir: Path = DEFAULT_BUILD_DIR,
                cflags: list | None = None, opt: str = "2",
                verbose: bool = False) -> Path:
    """Build a relocatable /Aurora/amenu plugin (.bin, magic AMNU)."""
    find_tool(CC)
    find_tool(OBJCOPY)
    sources, _ = collect_sources(inputs)
    first = Path(inputs[0])
    stem = first.resolve().name if first.is_dir() else first.stem
    if output is None:
        output = Path(stem + ".bin")
    name = safe_name(output.stem)

    work = build_dir / "amenu" / re.sub(r"[^A-Za-z0-9_.-]", "_", name)
    work.mkdir(parents=True, exist_ok=True)
    flags = AMENU_CFLAGS + [f"-O{opt}"] + (cflags or [])
    jobs, objs = [], []
    common = Path(os.path.commonpath([str(s.resolve().parent) for s in sources]))
    for src in sources:
        obj = work / obj_name(src, common)
        objs.append(obj)
        jobs.append((src, obj, ARCH if src.suffix == ".s" else flags))
    compile_all(jobs, verbose)

    elf = work / (name + ".elf")
    payload = work / (name + ".payload")
    run([CC, *ARCH, "-T", AMENU_LINKER_SCRIPT, "-nostartfiles", "-nostdlib",
         "-Wl,--emit-relocs", "-Wl,--gc-sections", "-Wl,--build-id=none",
         "-Wl,--no-warn-rwx-segments", *objs, "-lgcc", "-o", elf], verbose)
    run([OBJCOPY, "-O", "binary", elf, payload], verbose)

    syms = elf_symbols(elf)
    if "amenu_plugin_entry" not in syms:
        raise BuildError("amenu plugin must export AMENU_EXPORT_PLUGIN(...)")
    entry_off = syms["amenu_plugin_entry"] - AMENU_LINK_BASE
    bss_start = syms.get("_amenu_bss_start", AMENU_LINK_BASE)
    bss_end_addr = syms.get("_amenu_bss_end", bss_start)
    bss_size = max(0, bss_end_addr - bss_start)

    data = payload.read_bytes()
    pad = (-len(data)) & 3
    if pad:
        data += b"\x00" * pad
    relocs = extract_amenu_relocs(elf.read_bytes(), len(data))

    reloc_offset = 40 + len(data)
    reloc_bytes = b"".join(struct.pack("<I", off) for off in relocs)
    header = struct.pack(
        AMENU_HEADER_FMT,
        b"AMNU",
        AMENU_ABI_VERSION,
        AMENU_LINK_BASE,
        entry_off,
        len(data),
        bss_size,
        reloc_offset,
        len(relocs),
        0,
        0,
    )
    output.parent.mkdir(parents=True, exist_ok=True)
    image = header + data + reloc_bytes
    output.write_bytes(image)
    print(f"Built amenu plugin {output} ({len(image):,} bytes; "
          f"payload {len(data):,}, bss {bss_size:,}, {len(relocs)} relocs)")
    return output


TEMPLATE = """\
// {name}: an AuroraOS app in C. Build it with the SDK's aurcc,
//   python <AuroraOS>/sdk/aurcc.py build {name} -o {name}.bin
// and copy {name}.bin to SD:/Aurora/Apps/C.
#include <aurora_app.h>

int main(void) {{
  int x = 200, y = 120;

  while (app_loop()) {{
    uint32_t held = hid_keys_held();
    int cx, cy;

    if (held & KEY_LEFT) x -= 2;
    if (held & KEY_RIGHT) x += 2;
    if (held & KEY_UP) y -= 2;
    if (held & KEY_DOWN) y += 2;
    hid_cpad(&cx, &cy);
    x += cx / 32;
    y -= cy / 32;
    if (hid_keys_down() & KEY_START)
      break;

    gfx_clear(SCREEN_TOP, RGB(16, 18, 28));
    gfx_print(SCREEN_TOP, 12, 10, FONT_TITLE, COLOR_WHITE, "{name}");
    gfx_circle(SCREEN_TOP, x, y, 12, COLOR_AURORA);

    gfx_clear(SCREEN_BOTTOM, RGB(28, 28, 34));
    gfx_print(SCREEN_BOTTOM, 12, 10, FONT_REGULAR, COLOR_WHITE,
              "D-pad or circle pad: move\\nTouch: draw a dot\\nSTART: quit");
    if (hid_touch_held())
      gfx_circle(SCREEN_BOTTOM, hid_touch_x(), hid_touch_y(), 6, COLOR_ORANGE);
  }}
  return 0;
}}
"""


AMENU_TEMPLATE = """\
// {name}: an Aurora Menu (/Aurora/amenu) sidebar plugin.
// Build: python <AuroraOS>/sdk/aurcc.py build --amenu {name} -o {name}.bin
// Copy {name}.bin to SD:/Aurora/amenu/ on the SD card.
#include <aurora_amenu.h>

static int g_sel = 0;
static int g_hud = 0;

static void on_open(const AmenuApi *api) {{
  (void)api;
  g_sel = 0;
}}

static int on_frame(const AmenuApi *api, uint32_t held, uint32_t down) {{
  (void)held;
  if (down & AMENU_KEY_B)
    return 0;
  if (down & AMENU_KEY_UP)
    g_sel = g_sel > 0 ? g_sel - 1 : 1;
  if (down & AMENU_KEY_DOWN)
    g_sel = g_sel < 1 ? g_sel + 1 : 0;
  if (down & AMENU_KEY_A) {{
    if (g_sel == 0)
      g_hud = !g_hud;
    else
      return 0;
  }}

  api->sidebar_clear();
  api->sidebar_header("{name}", api->app_modding_allowed() ? "MOD: ON" : "MOD: OFF");
  api->sidebar_item(0, "HUD Overlay", g_hud ? "ON" : "OFF", g_sel == 0);
  api->sidebar_item(1, "Back", "", g_sel == 1);
  api->sidebar_footer("A: Toggle  B: Back");
  return 1;
}}

static void on_hud(const AmenuApi *api, int app_active, int modding_allowed) {{
  if (!g_hud)
    return;
  api->hud_rect(AMENU_SCREEN_TOP, 4, 4, 132, 16, AMENU_COL_BLACK, 180);
  api->hud_text(AMENU_SCREEN_TOP, 8, 8,
                app_active ? (modding_allowed ? "{name} [MOD]" : "{name}") : "{name} [OS]",
                api->accent_color());
}}

static const AmenuPlugin g_plugin = {{
  AMENU_ABI_VERSION,
  "{name}",
  "Aurora SDK",
  "1.0",
  AMENU_FLAG_HAS_MENU | AMENU_FLAG_HAS_HUD,
  NULL,
  on_open,
  on_frame,
  on_hud,
  NULL,
}};

AMENU_EXPORT_PLUGIN(g_plugin);
"""


def shown(path: Path) -> str:
    """Relative to here when that stays below here, else absolute."""
    try:
        rel = os.path.relpath(path)
    except ValueError:  # another drive
        rel = ""
    if not rel or rel.startswith(".."):
        rel = str(Path(path).resolve())
    return rel.replace("\\", "/")


def cmd_build(a) -> int:
    try:
        build(a.sources, Path(a.output) if a.output else None,
              icon=Path(a.icon) if a.icon else None,
              build_dir=Path(a.build_dir) if a.build_dir else DEFAULT_BUILD_DIR,
              cflags=[f"-I{d}" for d in a.include] + [f"-D{d}" for d in a.define]
              + (a.cflags.split() if a.cflags else []),
              opt=a.opt, magic=a.magic, rebuild=a.rebuild, video=a.video,
              verbose=a.verbose, banner=Path(a.banner) if a.banner else None,
              allow_modding=a.allow_modding, amenu=a.amenu,
              romfs_dir=False if a.no_romfs else (Path(a.romfs) if a.romfs else None))
    except BuildError as e:
        print(f"Error: {e}", file=sys.stderr)
        return 1
    return 0


def cmd_new(a) -> int:
    name = safe_name(a.name).replace(" ", "")
    folder = Path(a.dir) / name if a.dir else Path(name)
    if folder.exists() and any(folder.iterdir()):
        print(f"Error: {folder} exists and is not empty", file=sys.stderr)
        return 1
    folder.mkdir(parents=True, exist_ok=True)
    if a.amenu:
        (folder / "main.c").write_text(AMENU_TEMPLATE.format(name=name),
                                       encoding="ascii")
        print(f"Created {shown(folder)}/main.c (Aurora Menu plugin)")
        print(f"Build:  python {shown(Path(__file__))} build --amenu "
              f"{shown(folder)} -o {name}.bin")
        print(f"Then copy {name}.bin to SD:/Aurora/amenu on the card.")
        return 0
    (folder / "main.c").write_text(TEMPLATE.format(name=name),
                                   encoding="ascii")
    (folder / (name + ".icon")).write_text(
        "; " + name + ": 32 x 32, # is a lit pixel\n" + DEFAULT_ICON,
        encoding="ascii")
    print(f"Created {shown(folder)}/main.c and {name}.icon")
    print(f"Build:  python {shown(Path(__file__))} build {shown(folder)} "
          f"-o {name}.bin")
    print(f"Then copy {name}.bin to SD:/Aurora/Apps/C on the card.")
    return 0


def cmd_version(_a) -> int:
    print(f"aurcc (AuroraOS native app SDK) {__version__}")
    print(f"  arm-none-eabi-gcc: {shutil.which(CC) or 'NOT FOUND on PATH'}")
    return 0


def main(argv=None) -> int:
    p = argparse.ArgumentParser(prog="aurcc",
                                description="Build AuroraOS apps written in C.")
    sub = p.add_subparsers(dest="command", required=True)

    b = sub.add_parser("build", help="compile C sources into an app (.bin)")
    b.add_argument("sources", nargs="+",
                   help=".c/.s files, or folders to take every .c from")
    b.add_argument("-o", "--output", help="the app file (default: <name>.bin)")
    b.add_argument("--icon", help="32x32 icon: a text .icon or a .png "
                                  "(default: a folder's *.icon, else a C)")
    b.add_argument("--banner", help="a BNR Studio .bnr banner to carry inside "
                                    "the app, after its colour icon (one file)")
    b.add_argument("--romfs", metavar="DIR",
                   help="a folder of files to carry inside the app, read as "
                   "romfs:/ (default: the app folder's romfs/ folder, if any)")
    b.add_argument("--no-romfs", action="store_true",
                   help="carry no files, even with a romfs/ folder")
    b.add_argument("-I", dest="include", action="append", default=[],
                   help="add an include folder")
    b.add_argument("-D", dest="define", action="append", default=[],
                   help="define a macro, NAME or NAME=VALUE")
    b.add_argument("-O", dest="opt", default="2",
                   choices=("0", "1", "2", "3", "s", "g"),
                   help="optimisation level (default 2)")
    b.add_argument("--cflags", help="more compiler flags, quoted")
    b.add_argument("--magic", choices=("AURC", "AUR1", "AOS1"),
                   default="AURC",
                   help="AURC, a C app (default); AUR1 for an OS from before "
                        "AURC (Beta v0.1.4); AOS1 to boot the app directly "
                        "as AURORAOS.BIN")
    b.add_argument("--build-dir", help=f"objects (default {DEFAULT_BUILD_DIR})")
    b.add_argument("--rebuild", action="store_true",
                   help="compile the SDK runtime again too")
    b.add_argument("--video", action="store_true",
                   help="include the video engine (about 2 MB; the first build "
                        "also compiles FFmpeg)")
    b.add_argument("--amenu", action="store_true",
                   help="build a relocatable Aurora Menu plugin (.bin, magic "
                        "AMNU) for SD:/Aurora/amenu/")
    mod = b.add_mutually_exclusive_group()
    mod.add_argument("--allow-modding", dest="allow_modding",
                     action="store_true", default=True,
                     help="accepted for older build scripts; plugins may "
                          "mod every app")
    mod.add_argument("--no-modding", dest="allow_modding",
                     action="store_false",
                     help="accepted for older build scripts; has no effect")
    b.add_argument("-v", "--verbose", action="store_true",
                   help="show the toolchain commands")
    b.set_defaults(func=cmd_build)

    n = sub.add_parser("new", help="start a project folder")
    n.add_argument("name")
    n.add_argument("--dir", help="where to create it (default: here)")
    n.add_argument("--amenu", action="store_true",
                   help="create an /Aurora/amenu sidebar plugin project")
    n.set_defaults(func=cmd_new)

    v = sub.add_parser("version", help="print versions and the toolchain")
    v.set_defaults(func=cmd_version)

    a = p.parse_args(argv)
    return a.func(a)


if __name__ == "__main__":
    sys.exit(main())
