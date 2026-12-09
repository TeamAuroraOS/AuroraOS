"""Builds and runs the head tracker's test (test_facetrack.c; see README.md).

    py tests/facetrack/run.py                     # the checks
    py tests/facetrack/run.py IMG_0001.bmp ...    # and where it finds a face

Pictures (a Camera app photo from SD:/Aurora/Photos is the right kind: the
front camera's 320 x 240) need Pillow; they are cut to 4:3 in the middle and
halved to 160 x 120 grey, as the core does with the camera's frames.
"""
import os
import shlex
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
OUT = REPO / "build" / "facetrack"


def to_pgm(path: str) -> str:
    from PIL import Image
    img = Image.open(path).convert("L")
    w, h = img.size
    if w * 3 > h * 4:
        nw = h * 4 // 3
        img = img.crop(((w - nw) // 2, 0, (w - nw) // 2 + nw, h))
    else:
        nh = w * 3 // 4
        img = img.crop((0, (h - nh) // 2, w, (h - nh) // 2 + nh))
    img = img.resize((160, 120), Image.BOX)
    out = OUT / (Path(path).stem + ".pgm")
    img.save(out)
    return str(out)


def main() -> int:
    OUT.mkdir(parents=True, exist_ok=True)
    exe = OUT / ("test_facetrack.exe" if os.name == "nt" else "test_facetrack")
    cc = shlex.split(os.environ.get("CC", "gcc"))
    cmd = [*cc, "-O2", "-Wall", "-Wextra", "-std=c11", "-I", str(REPO / "include"),
           str(HERE / "test_facetrack.c"), str(REPO / "src" / "os" / "FaceTrack.c"),
           "-o", str(exe)]
    if subprocess.run(cmd).returncode:
        print("The build failed.")
        return 1
    pics = []
    for a in sys.argv[1:]:
        try:
            pics.append(a if a.lower().endswith(".pgm") else to_pgm(a))
        except ImportError:
            print("Pillow is needed for pictures other than PGM.")
            return 1
    return subprocess.run([str(exe), *pics]).returncode


if __name__ == "__main__":
    sys.exit(main())
