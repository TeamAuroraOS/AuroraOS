"""Builds and runs the 3D slider's test (test_ui3d.c; see README.md).

    py tests/ui3d/run.py           # on Windows
    python3 tests/ui3d/run.py      # elsewhere
    python3 tests/ui3d/run.py -v   # with the compiler command

The test builds src/os/Stereo2d.c and src/os/P3d9.c as they are, with the
host's gcc (CC to use another). With Pillow installed it also writes
build/ui3d/anaglyph.png: a made-up screen put together the way the console
does, red for the left eye and cyan for the right, so red-cyan glasses show
the wallpaper behind the screen, the card on it and the bar in front.
"""
import os
import shlex
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
OUT = REPO / "build" / "ui3d"
SOURCES = [HERE / "test_ui3d.c", REPO / "src" / "os" / "Stereo2d.c",
           REPO / "src" / "os" / "P3d9.c"]


def anaglyph() -> None:
    try:
        from PIL import Image
    except ImportError:
        print("(no Pillow: no anaglyph.png)")
        return
    w, h = 400, 240
    eyes = []
    for name in ("left", "right"):
        raw = (OUT / f"{name}.rgb").read_bytes()
        img = Image.new("RGB", (w, h))
        px = img.load()
        for x in range(w):
            col = raw[x * h * 3:(x + 1) * h * 3]
            for y in range(h):
                b, g, r = col[(h - 1 - y) * 3:(h - 1 - y) * 3 + 3]
                px[x, y] = (r, g, b)
        eyes.append(img.convert("L"))
    Image.merge("RGB", (eyes[0], eyes[1], eyes[1])).save(OUT / "anaglyph.png")
    print(f"wrote {OUT / 'anaglyph.png'}")


def main() -> int:
    verbose = "-v" in sys.argv
    OUT.mkdir(parents=True, exist_ok=True)
    exe = OUT / ("test_ui3d.exe" if os.name == "nt" else "test_ui3d")
    cc = shlex.split(os.environ.get("CC", "gcc"))
    cmd = [*cc, "-O1", "-g", "-Wall", "-Wextra", "-std=c11",
           "-I", str(REPO / "include"), *map(str, SOURCES), "-lm",
           "-o", str(exe)]
    if verbose:
        print("  $ " + " ".join(cmd))
    if subprocess.run(cmd).returncode:
        print("The build failed.")
        return 1
    r = subprocess.run([str(exe), str(OUT)])
    if r.returncode == 0:
        anaglyph()
    return r.returncode


if __name__ == "__main__":
    sys.exit(main())
