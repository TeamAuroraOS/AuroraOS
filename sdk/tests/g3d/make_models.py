"""Writes the 3D harness's test model, anim_test.glb (glTF 2.0, binary), with
nothing but Python's standard library:

* "Bar": a 0.2 x 2 x 0.2 bar standing on the origin, skinned to two bones:
  "Bone0" at the origin and "Bone1" 1 up, its child. Vertices below 1 follow
  Bone0, above Bone1, and the ring at 1 half each. Blue.
* "Spinner": a 0.5 cube at (2, 0.5, 0), not skinned, with a 16 x 16
  checker texture (PNG, embedded) whose top-left 4 x 4 is red.
* "Spawn": an empty at (1, 0, 2).
* Clip "Bend": Bone1 turns 90 degrees about +Z over a second (linear).
* Clip "Spin": Spinner turns about +Y over two seconds (linear quaternion
  keys), steps up 1 at 1 s (step), and bobs in Y on a cubic spline.

Usage: make_models.py OUT_FOLDER
"""
import json
import math
import struct
import sys
import zlib
from pathlib import Path


def png(w, h, rgba):
    def chunk(t, d):
        c = struct.pack(">I", len(d)) + t + d
        return c + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    raw = b"".join(b"\0" + bytes(rgba[y * w * 4:(y + 1) * w * 4]) for y in range(h))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))


class Glb:
    def __init__(self):
        self.bin = bytearray()
        self.j = {"asset": {"version": "2.0", "generator": "make_models.py"},
                  "buffers": [], "bufferViews": [], "accessors": [],
                  "meshes": [], "nodes": [], "materials": [], "skins": [],
                  "animations": [], "images": [], "textures": [], "samplers": [],
                  "scenes": [{"nodes": []}], "scene": 0}

    def view(self, data, target=None):
        while len(self.bin) % 4:
            self.bin.append(0)
        v = {"buffer": 0, "byteOffset": len(self.bin), "byteLength": len(data)}
        if target:
            v["target"] = target
        self.bin += data
        self.j["bufferViews"].append(v)
        return len(self.j["bufferViews"]) - 1

    def acc(self, fmt, ctype, typ, rows, minmax=False, target=None):
        flat = [x for r in rows for x in (r if isinstance(r, (list, tuple)) else [r])]
        a = {"bufferView": self.view(struct.pack("<%d%s" % (len(flat), fmt), *flat), target),
             "componentType": ctype, "count": len(rows), "type": typ}
        if minmax:
            n = len(rows[0])
            a["min"] = [min(r[i] for r in rows) for i in range(n)]
            a["max"] = [max(r[i] for r in rows) for i in range(n)]
        self.j["accessors"].append(a)
        return len(self.j["accessors"]) - 1

    def write(self, path):
        while len(self.bin) % 4:
            self.bin.append(0)
        self.j["buffers"] = [{"byteLength": len(self.bin)}]
        js = json.dumps(self.j, separators=(",", ":")).encode()
        while len(js) % 4:
            js += b" "
        out = struct.pack("<III", 0x46546C67, 2, 12 + 8 + len(js) + 8 + len(self.bin))
        out += struct.pack("<II", len(js), 0x4E4F534A) + js
        out += struct.pack("<II", len(self.bin), 0x004E4942) + bytes(self.bin)
        Path(path).write_bytes(out)


def box(sx, sy, sz, y0, rings):
    """A box from y0 to y0 + sy, cut into `rings` bands: positions, normals,
    uvs, indices (counter-clockwise outside)."""
    pos, nrm, uv, idx = [], [], [], []
    hx, hz = sx / 2, sz / 2
    sides = [((0, 0, 1), (-hx, hz), (hx, hz)), ((1, 0, 0), (hx, hz), (hx, -hz)),
             ((0, 0, -1), (hx, -hz), (-hx, -hz)), ((-1, 0, 0), (-hx, -hz), (-hx, hz))]
    for n, a, b in sides:
        base = len(pos)
        for r in range(rings + 1):
            y = y0 + sy * r / rings
            for (x, z), u in ((a, 0.0), (b, 1.0)):
                pos.append((x, y, z)); nrm.append(n); uv.append((u, 1 - r / rings))
        for r in range(rings):
            i = base + r * 2
            idx += [i, i + 1, i + 3, i, i + 3, i + 2]
    for n, y in (((0, 1, 0), y0 + sy), ((0, -1, 0), y0)):
        base = len(pos)
        corners = [(-hx, -hz), (hx, -hz), (hx, hz), (-hx, hz)]
        for (x, z), t in zip(corners, ((0, 0), (1, 0), (1, 1), (0, 1))):
            pos.append((x, y, z)); nrm.append(n); uv.append(t)
        if n[1] > 0:
            idx += [base, base + 3, base + 2, base, base + 2, base + 1]
        else:
            idx += [base, base + 1, base + 2, base, base + 2, base + 3]
    return pos, nrm, uv, idx


def quat_axis(ax, ang):
    s = math.sin(ang / 2)
    return [ax[0] * s, ax[1] * s, ax[2] * s, math.cos(ang / 2)]


def main(out):
    g = Glb()
    j = g.j
    # Materials
    j["materials"] = [
        {"name": "Blue", "pbrMetallicRoughness": {"baseColorFactor": [0.2, 0.6, 1.0, 1.0]}},
        {"name": "Checker", "pbrMetallicRoughness": {"baseColorFactor": [1, 1, 1, 1],
                                                     "baseColorTexture": {"index": 0}}},
    ]
    px = []
    for y in range(16):
        for x in range(16):
            if x < 4 and y < 4:
                px += [255, 0, 0, 255]
            else:
                v = 220 if (x // 4 + y // 4) % 2 else 60
                px += [v, v, v, 255]
    j["images"] = [{"bufferView": g.view(png(16, 16, px)), "mimeType": "image/png"}]
    j["samplers"] = [{"magFilter": 9728, "wrapS": 33071, "wrapT": 33071}]
    j["textures"] = [{"source": 0, "sampler": 0}]

    # The bar, skinned
    pos, nrm, uv, idx = box(0.2, 2.0, 0.2, 0.0, 4)
    joints, weights = [], []
    for p in pos:
        if p[1] < 0.99:
            joints.append((0, 1, 0, 0)); weights.append((1.0, 0, 0, 0))
        elif p[1] > 1.01:
            joints.append((1, 0, 0, 0)); weights.append((1.0, 0, 0, 0))
        else:
            joints.append((0, 1, 0, 0)); weights.append((0.5, 0.5, 0, 0))
    bar = {"primitives": [{"attributes": {
        "POSITION": g.acc("f", 5126, "VEC3", pos, True, 34962),
        "NORMAL": g.acc("f", 5126, "VEC3", nrm, target=34962),
        "JOINTS_0": g.acc("B", 5121, "VEC4", joints, target=34962),
        "WEIGHTS_0": g.acc("f", 5126, "VEC4", weights, target=34962)},
        "indices": g.acc("H", 5123, "SCALAR", idx, target=34963), "material": 0}]}
    pos2, nrm2, uv2, idx2 = box(0.5, 0.5, 0.5, -0.25, 1)
    spinner = {"primitives": [{"attributes": {
        "POSITION": g.acc("f", 5126, "VEC3", pos2, True, 34962),
        "NORMAL": g.acc("f", 5126, "VEC3", nrm2, target=34962),
        "TEXCOORD_0": g.acc("f", 5126, "VEC2", uv2, target=34962)},
        "indices": g.acc("H", 5123, "SCALAR", idx2, target=34963), "material": 1}]}
    j["meshes"] = [dict(bar, name="Bar"), dict(spinner, name="Spinner")]

    # Nodes: 0 Root, 1 Bar (mesh, skin), 2 Bone0, 3 Bone1, 4 Spinner, 5 Spawn
    j["nodes"] = [
        {"name": "Root", "children": [1, 2, 4, 5]},
        {"name": "Bar", "mesh": 0, "skin": 0},
        {"name": "Bone0", "children": [3]},
        {"name": "Bone1", "translation": [0, 1, 0]},
        {"name": "Spinner", "mesh": 1, "translation": [2, 0.5, 0]},
        {"name": "Spawn", "translation": [1, 0, 2]},
    ]
    j["scenes"][0]["nodes"] = [0]
    ibm = [[1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1],
           [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, -1, 0, 1]]  # column-major
    j["skins"] = [{"joints": [2, 3], "skeleton": 2,
                   "inverseBindMatrices": g.acc("f", 5126, "MAT4", ibm)}]

    def times(t):
        a = g.acc("f", 5126, "SCALAR", t)
        g.j["accessors"][a]["min"], g.j["accessors"][a]["max"] = [min(t)], [max(t)]
        return a

    bend_v = [[0, 0, 0, 1], quat_axis((0, 0, 1), math.pi / 2)]
    j["animations"].append({"name": "Bend", "samplers": [
        {"input": times([0.0, 1.0]), "output": g.acc("f", 5126, "VEC4", bend_v),
         "interpolation": "LINEAR"}],
        "channels": [{"sampler": 0, "target": {"node": 3, "path": "rotation"}}]})

    spin_v = [[0, 0, 0, 1], quat_axis((0, 1, 0), math.pi), quat_axis((0, 1, 0), 2 * math.pi)]
    step_v = [[2, 0.5, 0], [2, 1.5, 0], [2, 1.5, 0]]
    # Cubic spline: in-tangent, value, out-tangent per key (scale here).
    cub_v = [[0, 0, 0], [1, 1, 1], [0, 2, 0],
             [0, 0, 0], [1.5, 1.5, 1.5], [0, 0, 0],
             [0, -2, 0], [1, 1, 1], [0, 0, 0]]
    t_acc = times([0.0, 1.0, 2.0])
    j["animations"].append({"name": "Spin", "samplers": [
        {"input": t_acc, "output": g.acc("f", 5126, "VEC4", spin_v), "interpolation": "LINEAR"},
        {"input": t_acc, "output": g.acc("f", 5126, "VEC3", step_v), "interpolation": "STEP"},
        {"input": t_acc, "output": g.acc("f", 5126, "VEC3", cub_v), "interpolation": "CUBICSPLINE"}],
        "channels": [
        {"sampler": 0, "target": {"node": 4, "path": "rotation"}},
        {"sampler": 1, "target": {"node": 4, "path": "translation"}},
        {"sampler": 2, "target": {"node": 4, "path": "scale"}}]})
    g.write(Path(out) / "anim_test.glb")


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else ".")
