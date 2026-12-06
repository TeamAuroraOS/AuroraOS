"""Checks the assembled shaders in sdk/runtime/app_g3d_shader.h against
picasso, devkitPro's PICA200 assembler:

    py sdk/tests/g3d/shader_check.py

It assembles src/os/model.v.pica and sdk/runtime/g3d_lit.v.pica together
(one code block, as the header has them), then compares each program,
instruction by instruction, with the operand descriptor bits the
instruction uses, and each uniform's register with the header's defines.
The lit program was assembled by hand (the header says how), so this is
what proves it. Needs picasso (devkitPro's 3ds-tools: devkitPro/tools/bin).
"""
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[2]
HEADER = REPO / "sdk" / "runtime" / "app_g3d_shader.h"
SOURCES = [REPO / "src" / "os" / "model.v.pica", REPO / "sdk" / "runtime" / "g3d_lit.v.pica"]
NAMES = {0x00: "add", 0x01: "dp3", 0x02: "dp4", 0x08: "mul", 0x0C: "max", 0x0D: "min",
         0x0E: "rcp", 0x0F: "rsq", 0x13: "mov", 0x22: "end"}
UNIFORMS = {"mvp": "MVP", "nrm": "NRM", "light_dir": "LIGHT_DIR",
            "light_col": "LIGHT_COL", "ambient": "AMBIENT", "zero": "ZERO"}


def find_picasso():
    found = shutil.which("picasso")
    if found:
        return found
    roots = []
    dkp = os.environ.get("DEVKITPRO", "")
    if dkp.startswith("/opt/devkitpro"):  # an MSYS path
        dkp = "C:/devkitPro" + dkp[len("/opt/devkitpro"):]
    if dkp:
        roots.append(Path(dkp))
    roots.append(Path("C:/devkitPro"))
    roots.append(Path("/opt/devkitpro"))
    for root in roots:
        for exe in ("picasso.exe", "picasso"):
            p = root / "tools" / "bin" / exe
            if p.is_file():
                return str(p)
    sys.exit("picasso was not found: install devkitPro's 3DS tools (3ds-dev)")


def used_bits(op, desc):
    """The descriptor bits an instruction reads, as picasso's
    optimizeOpdesc() works them out: the mask, and the swizzles of the
    components the operation uses."""
    mask = desc & 0xF
    keep = 0xF  # destination mask
    def src(n, comps):
        bits = 1  # negate
        for i in comps:
            bits |= 3 << (1 + 6 - 2 * i)
        return bits << (4 + 9 * n)
    if op in (0x00, 0x08, 0x0C, 0x0D, 0x13):
        comps = [i for i in range(4) if mask & (8 >> i)]
        keep |= src(0, comps) | (src(1, comps) if op != 0x13 else 0)
    elif op == 0x01:
        keep |= src(0, [0, 1, 2]) | src(1, [0, 1, 2])
    elif op == 0x02:
        keep |= src(0, [0, 1, 2, 3]) | src(1, [0, 1, 2, 3])
    elif op in (0x0E, 0x0F):
        keep |= src(0, [0])
    return desc & keep


def program(code, opdesc, start):
    out = []
    for pc in range(start, len(code)):
        w = code[pc]
        op = w >> 26
        if op == 0x22:
            out.append(("end",))
            return out
        unary = op in (0x0E, 0x0F, 0x13)
        out.append((NAMES.get(op, hex(op)), (w >> 21) & 0x1F, (w >> 12) & 0x7F,
                    None if unary else (w >> 7) & 0x1F,
                    used_bits(op, opdesc[w & 0x7F])))
    sys.exit("a program has no end")


def from_header():
    text = HEADER.read_text()
    def array(name):
        body = re.search(r"%s\[\d+\] = \{(.*?)\};" % name, text, re.S).group(1)
        body = re.sub(r"/\*.*?\*/", "", body, flags=re.S)
        return [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]+)u", body)]
    code, opdesc = array("g3d_shader_code"), array("g3d_shader_opdesc")
    mains = [int(re.search(r"#define G3D_SHADER_%sMAIN\s+(\d+)u" % k, text).group(1))
             for k in ("", "LIT_")]
    unif = {k: int(re.search(r"#define G3D_SHADER_UNIF_%s\s+(\d+)u" % v, text).group(1))
            for k, v in UNIFORMS.items()}
    return code, opdesc, mains, unif


def from_shbin(path):
    d = Path(path).read_bytes()
    magic, ndvle = struct.unpack_from("<II", d, 0)
    if magic != 0x424C5644:
        sys.exit("picasso did not write a DVLB")
    dvlp = 8 + 4 * ndvle
    p = struct.unpack_from("<6I", d, dvlp)
    code = list(struct.unpack_from("<%dI" % p[3], d, dvlp + p[2]))
    opdesc = [struct.unpack_from("<I", d, dvlp + p[4] + 8 * i)[0] for i in range(p[5])]
    mains, unifs = [], []
    for k in range(ndvle):
        dvle = struct.unpack_from("<I", d, 8 + 4 * k)[0]
        e = struct.unpack_from("<15I", d, dvle)
        mains.append(e[2])
        syms = d[dvle + e[14]:]
        u = {}
        for i in range(e[13]):
            so, start, _end = struct.unpack_from("<IHH", d, dvle + e[12] + 8 * i)
            u[syms[so:syms.index(b"\0", so)].decode()] = start - 0x10
        unifs.append(u)
    return code, opdesc, mains, unifs


def main():
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp) / "g3d.shbin"
        r = subprocess.run([find_picasso(), "-o", str(out), *map(str, SOURCES)])
        if r.returncode:
            sys.exit("picasso failed")
        pcode, popdesc, pmains, punifs = from_shbin(out)
    hcode, hopdesc, hmains, hunif = from_header()
    ok = True
    for name, pm, hm in zip(("model.v.pica", "g3d_lit.v.pica"), pmains, hmains):
        a, b = program(pcode, popdesc, pm), program(hcode, hopdesc, hm)
        if a == b:
            print(f"{name}: {len(a)} instructions, the same")
        else:
            ok = False
            print(f"{name}: DIFFERENT")
            for i, (x, y) in enumerate(zip(a, b)):
                if x != y:
                    print(f"  {i}: picasso {x}\n     header  {y}")
            if len(a) != len(b):
                print(f"  picasso {len(a)} instructions, header {len(b)}")
    for sym, reg in punifs[-1].items():
        if sym in hunif and hunif[sym] != reg:
            ok = False
            print(f"uniform {sym}: picasso c{reg}, header c{hunif[sym]}")
    print("All the same." if ok else "The header does not match picasso: see above.")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
