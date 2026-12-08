"""Builds and runs the 3D harness (harness.c and pica.c; see README.md).

    py sdk/tests/g3d/run.py          # pictures go to sdk/build/g3d
    python3 sdk/tests/g3d/run.py -v  # with the compiler commands

1. make_models.py writes anim_test.glb (a skinned, animated model);
2. sdk/g3dconv.py turns it and the 3D PlayTest's two models into .g3d files
   (needs Pillow for the textured one), and a small picture into a 2D .g3t
   (--2d), with its pixels beside it so the harness can build the same
   texture on the "console" and compare;
3. the harness is built from the SDK's real 3D sources and run.

Needs a gcc that builds 32-bit programs (-m32: on Debian or Ubuntu,
gcc-multilib), since the SDK keeps GPU addresses in 32-bit words, or set CC
to a 32-bit gcc.
"""
import os
import shlex
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[2]
OUT = REPO / "sdk" / "build" / "g3d"
RT = REPO / "sdk" / "runtime"
SOURCES = [HERE / "harness.c", HERE / "pica.c",
           RT / "app_g3d.c", RT / "app_g3d_model.c", RT / "app_g3d_gltf.c",
           RT / "app_g3d_world.c", RT / "app_g2d.c", RT / "app_cgltf.c",
           REPO / "src" / "os" / "P3d9.c"]
INCLUDES = [REPO / "sdk" / "include", REPO / "include", RT, REPO / "lib" / "cgltf"]
PLAYTEST = REPO / "sdk" / "examples" / "3D-PlayTest" / "assets"


def two_d_picture(conv) -> int:
    """sheet2d.png (20 x 12, odd sizes and see-through pixels) as a --2d .g3t,
    and sheet2d.argb: its width, height and 0xAARRGGBB pixels as g3dconv
    reads them, for g2d_texture_from_image() in the harness."""
    import struct
    from PIL import Image
    sys.path.insert(0, str(REPO / "sdk"))
    import g3dconv
    im = Image.new("RGBA", (20, 12))
    im.putdata([((x * 13) & 255, (y * 21) & 255, (x * y * 7) & 255, 255 if (x + y) % 3 else 96)
                for y in range(12) for x in range(20)])
    png = OUT / "sheet2d.png"
    im.save(png)
    w, h, px = g3dconv.image_pixels(png.read_bytes())
    (OUT / "sheet2d.argb").write_bytes(struct.pack("<2I", w, h) + struct.pack(f"<{w * h}I", *px))
    return subprocess.run(conv + ["--2d", "-q", str(png)]).returncode


def main() -> int:
    verbose = "-v" in sys.argv[1:]
    cc = shlex.split(os.environ.get("CC", "gcc -m32"))
    OUT.mkdir(parents=True, exist_ok=True)
    subprocess.run([sys.executable, str(HERE / "make_models.py"), str(OUT)], check=True)
    shutil.copy(PLAYTEST / "test_room.glb", OUT / "test_room.glb")
    shutil.copy(PLAYTEST / "player.glb", OUT / "player.glb")
    conv = [sys.executable, str(REPO / "sdk" / "g3dconv.py")]
    if subprocess.run(conv + [str(OUT / n) for n in
                              ("test_room.glb", "player.glb", "anim_test.glb")]).returncode:
        return 1
    if two_d_picture(conv):
        return 1
    exe = OUT / ("harness.exe" if os.name == "nt" else "harness")
    cmd = [*cc, "-O1", "-g", "-Wall", "-Wno-unused-function",
           *[f"-I{i}" for i in INCLUDES], *map(str, SOURCES), "-lm", "-o", str(exe)]
    if verbose:
        print("  $ " + " ".join(cmd))
    if subprocess.run(cmd).returncode:
        print("The build failed: a 32-bit gcc is needed (gcc -m32, or set CC).")
        return 1
    return subprocess.run([str(exe), str(OUT)]).returncode


if __name__ == "__main__":
    sys.exit(main())
