"""Builds and runs the 3D harness (harness.c; see README.md).

    py sdk/tests/g3d/run.py          # pictures go to sdk/build/g3d
    python3 sdk/tests/g3d/run.py -v  # with the compiler commands

Needs a gcc that builds 32-bit programs (-m32: on Debian or Ubuntu,
gcc-multilib), since the SDK keeps GPU addresses in 32-bit words, or set CC
to a 32-bit gcc. The 3D PlayTest's two models are loaded and drawn too.
"""
import os
import shlex
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[2]
OUT = REPO / "sdk" / "build" / "g3d"
SOURCES = [HERE / "harness.c",
           REPO / "sdk" / "runtime" / "app_g3d.c",
           REPO / "sdk" / "runtime" / "app_g3d_gltf.c",
           REPO / "sdk" / "runtime" / "app_cgltf.c",
           REPO / "src" / "os" / "P3d9.c"]
INCLUDES = [REPO / "sdk" / "include", REPO / "include", REPO / "sdk" / "runtime",
            REPO / "lib" / "cgltf"]
MODELS = [REPO / "sdk" / "examples" / "3D-PlayTest" / "assets" / n
          for n in ("test_room.glb", "player.glb")]


def main() -> int:
    verbose = "-v" in sys.argv[1:]
    cc = shlex.split(os.environ.get("CC", "gcc -m32"))
    OUT.mkdir(parents=True, exist_ok=True)
    exe = OUT / ("harness.exe" if os.name == "nt" else "harness")
    cmd = [*cc, "-O1", "-g", "-Wall", "-Wno-unused-function",
           *[f"-I{i}" for i in INCLUDES], *map(str, SOURCES), "-lm", "-o", str(exe)]
    if verbose:
        print("  $ " + " ".join(cmd))
    if subprocess.run(cmd).returncode:
        print("The build failed: a 32-bit gcc is needed (gcc -m32, or set CC).")
        return 1
    return subprocess.run([str(exe), str(OUT), *map(str, MODELS)]).returncode


if __name__ == "__main__":
    sys.exit(main())
