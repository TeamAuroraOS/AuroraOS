"""g3dconv: turns glTF models and pictures into the SDK's 3D files.

    py sdk/g3dconv.py level.glb                 # level.g3d beside it
    py sdk/g3dconv.py hero.gltf -o Hero.g3d     # .gltf with its .bin, images
    py sdk/g3dconv.py grass.png                 # grass.g3t
    py sdk/g3dconv.py pixel.png --sharp --clamp # pixel art, edges stretched
    py sdk/g3dconv.py hero_sheet.png --2d       # exact pixels, for g2d_ (SDK 1.10)
    py sdk/g3dconv.py assets/                   # everything in a folder

A .g3d file holds a model as the console's g3d_model_load() builds it from
glTF (sdk/runtime/app_g3d_gltf.c: the same nodes, parts, colours, skins and
clips, by the same rules), with its textures already in the GPU's layout, so
the console loads it without parsing JSON or decoding PNG and JPEG images:
many times faster, and the work is done once, here. A .g3t file is one
texture the same way, for g3d_texture_load(); made with --2d it is the
picture as g2d_texture_load() builds it (not stretched, every pixel exact),
and g2d_texture_load() and g3d_texture_load() both load either kind. The layouts are described in
sdk/runtime/app_g3d_model.c (read_g3d) and app_g3d.c (load_g3t).

Needs Python 3.8 or newer, and Pillow (py -m pip install pillow) for models
with textures and for pictures.
"""
from __future__ import annotations

import argparse
import base64
import json
import math
import struct
import sys
import urllib.parse
from pathlib import Path

__version__ = "1.1"

G3D_OPAQUE, G3D_CUTOUT, G3D_ALPHA = 0, 1, 2
PATH_T, PATH_R, PATH_S = 0, 1, 2
INTERP_LINEAR, INTERP_STEP, INTERP_CUBIC = 0, 1, 2


class ConvError(Exception):
    pass


def f32(x: float) -> float:
    """x rounded to a 32-bit float, as the console computes."""
    return struct.unpack("<f", struct.pack("<f", x))[0]


# ---- Colour --------------------------------------------------------------

def _srgb_table():
    t = []
    for i in range(257):
        x = f32(i / 256.0)
        t.append(f32(12.92 * x) if x <= 0.0031308 else f32(1.055 * f32(x ** (1 / 2.4)) - 0.055))
    return t


_SRGB = _srgb_table()


def srgb(l: float) -> float:
    """Linear to sRGB as app_g3d.c's g3d_srgb() does it: a table of 257 and
    a straight line between its entries."""
    l = f32(l)
    if l <= 0.0:
        return 0.0
    if l >= 1.0:
        return 1.0
    f = f32(l * 256.0)
    i = int(f)
    f = f32(f - i)
    return f32(_SRGB[i] + f32(f32(_SRGB[i + 1] - _SRGB[i]) * f))


# ---- Textures ------------------------------------------------------------

def pot(n: int) -> int:
    p = 8
    while p < n and p < 1024:
        p <<= 1
    return p


def resample(src, sw, sh, dw, dh):
    """0xAARRGGBB pixels from sw x sh to dw x dh, as app_g3d.c's resample():
    each texel the alpha-weighted average of those it covers."""
    out = [0] * (dw * dh)
    for y in range(dh):
        y0, y1 = y * sh // dh, (y + 1) * sh // dh
        if y1 <= y0:
            y1 = y0 + 1
        for x in range(dw):
            x0, x1 = x * sw // dw, (x + 1) * sw // dw
            if x1 <= x0:
                x1 = x0 + 1
            r = g = b = a = n = 0
            for yy in range(y0, y1):
                row = yy * sw
                for xx in range(x0, x1):
                    c = src[row + xx]
                    w = (c >> 24) + 1
                    r += ((c >> 16) & 0xFF) * w
                    g += ((c >> 8) & 0xFF) * w
                    b += (c & 0xFF) * w
                    a += w
                    n += 1
            out[y * dw + x] = (((a - n) // n) << 24) | ((r // a) << 16) | ((g // a) << 8) | (b // a)
    return out


def _morton(w, h):
    """For each texel (row by row), its place in the PICA200's layout: 8x8
    tiles left to right, top to bottom, Morton order inside each."""
    order = [0] * (w * h)
    for y in range(h):
        for x in range(w):
            mo = (x & 1) | ((y & 1) << 1) | ((x & 2) << 1) | ((y & 2) << 2) | ((x & 4) << 2) | ((y & 4) << 3)
            order[y * w + x] = ((y >> 3) * (w >> 3) + (x >> 3)) * 64 + mo
    return order


def tile(px, w, h) -> bytes:
    out = bytearray(w * h * 4)
    for i, t in enumerate(_morton(w, h)):
        c = px[i]
        o = t * 4
        out[o] = c >> 24
        out[o + 1] = c & 0xFF
        out[o + 2] = (c >> 8) & 0xFF
        out[o + 3] = (c >> 16) & 0xFF
    return bytes(out)


def image_pixels(data: bytes):
    """A PNG or JPEG (or anything Pillow reads) as 0xAARRGGBB, row by row."""
    try:
        from PIL import Image
    except ImportError:
        raise ConvError("Pillow is needed for textures: py -m pip install pillow")
    import io
    try:
        im = Image.open(io.BytesIO(data)).convert("RGBA")
    except Exception as e:  # Pillow raises many kinds
        raise ConvError(f"an image could not be read: {e}")
    w, h = im.size
    raw = im.tobytes()
    px = [(raw[i + 3] << 24) | (raw[i] << 16) | (raw[i + 1] << 8) | raw[i + 2]
          for i in range(0, len(raw), 4)]
    return w, h, px


class Texture:
    """As app_g3d.c's g3d_texture_from_image(): stretched to powers of two
    (8..1024), mipmaps down to 8, every level tiled. With pad (2D, as
    g2d_texture_from_image()): the picture is not stretched but put at the
    top left of a transparent canvas of powers of two, so every pixel stays
    exact; edges clamp and pixels stay sharp."""

    def __init__(self, w, h, px, repeat_s=True, repeat_t=True, smooth=True, pad=False):
        tw, th = pot(w), pot(h)
        if pad:
            if w > tw or h > th:
                raise ConvError("a picture for 2D is at most 1024 x 1024 pixels")
            lv = [0] * (tw * th)
            for y in range(h):
                lv[y * tw:y * tw + w] = px[y * w:(y + 1) * w]
            repeat_s = repeat_t = smooth = False
        else:
            lv = resample(px, w, h, tw, th)
        data = bytearray()
        levels = 0
        w2, h2 = tw, th
        while w2 >= 8 and h2 >= 8:
            data += tile(lv, w2, h2)
            levels += 1
            if w2 // 2 >= 8 and h2 // 2 >= 8:
                lv = resample(lv, w2, h2, w2 // 2, h2 // 2)
            w2 //= 2
            h2 //= 2
        self.w, self.h, self.img_w, self.img_h = tw, th, w, h
        self.levels = levels - 1
        self.wrap = (1 if repeat_s else 0) | (2 if repeat_t else 0)
        self.smooth = smooth
        self.pad = pad
        self.data = bytes(data)

    def record(self) -> bytes:
        flags = (1 if self.smooth else 0) | (2 if self.pad else 0)
        out = struct.pack("<4H4BI", self.w, self.h, self.img_w, self.img_h, self.levels,
                          self.wrap, flags, 0, len(self.data)) + self.data
        return pad4(out)


def pad4(b: bytes) -> bytes:
    return b + b"\0" * (-len(b) % 4)


# ---- glTF ------------------------------------------------------------------

COMP_FMT = {5120: "b", 5121: "B", 5122: "h", 5123: "H", 5125: "I", 5126: "f"}
COMP_SIZE = {5120: 1, 5121: 1, 5122: 2, 5123: 2, 5125: 4, 5126: 4}
TYPE_N = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT2": 4, "MAT3": 9, "MAT4": 16}
NORM = {5120: 127.0, 5121: 255.0, 5122: 32767.0, 5123: 65535.0}


class Gltf:
    def __init__(self, path: Path):
        data = path.read_bytes()
        self.dir = path.parent
        self.bin = None
        if data[:4] == b"glTF":
            if len(data) < 20:
                raise ConvError("the .glb file is cut short")
            off = 12
            js = None
            while off + 8 <= len(data):
                n, kind = struct.unpack_from("<II", data, off)
                chunk = data[off + 8:off + 8 + n]
                if kind == 0x4E4F534A:
                    js = chunk
                elif kind == 0x004E4942 and self.bin is None:
                    self.bin = chunk
                off += 8 + n
            if js is None:
                raise ConvError("the .glb file has no JSON")
        else:
            js = data
        try:
            self.j = json.loads(js.decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError) as e:
            raise ConvError(f"the model's JSON is broken: {e}")
        if not str(self.j.get("asset", {}).get("version", "2.0")).startswith("2"):
            raise ConvError("glTF 1.0 is not supported")
        self.buffers = [self._buffer(b, i) for i, b in enumerate(self.j.get("buffers", []))]

    def _uri(self, uri: str) -> bytes:
        if uri.startswith("data:"):
            return base64.b64decode(uri.split(",", 1)[1])
        p = self.dir / urllib.parse.unquote(uri)
        try:
            return p.read_bytes()
        except OSError:
            raise ConvError(f"a file the model needs is missing: {p}")

    def _buffer(self, b, i) -> bytes:
        if "uri" in b:
            return self._uri(b["uri"])
        if i == 0 and self.bin is not None:
            return self.bin
        raise ConvError("a buffer has no data")

    def view(self, i: int) -> bytes:
        v = self.j["bufferViews"][i]
        buf = self.buffers[v["buffer"]]
        o = v.get("byteOffset", 0)
        return buf[o:o + v["byteLength"]]

    def read(self, ai: int, floats=True):
        """An accessor's elements as lists: floats (normalised integers
        scaled, as cgltf_accessor_read_float does) or integers."""
        a = self.j["accessors"][ai]
        ct, n, count = a["componentType"], TYPE_N[a["type"]], a["count"]
        fmt, size = COMP_FMT[ct], COMP_SIZE[ct]
        out = [[0] * n for _ in range(count)]
        if "bufferView" in a:
            v = self.j["bufferViews"][a["bufferView"]]
            data = self.view(a["bufferView"])
            stride = v.get("byteStride") or n * size
            base = a.get("byteOffset", 0)
            for i in range(count):
                out[i] = list(struct.unpack_from("<%d%s" % (n, fmt), data, base + i * stride))
        sp = a.get("sparse")
        if sp:
            ic = sp["indices"]["componentType"]
            idata = self.view(sp["indices"]["bufferView"])
            vdata = self.view(sp["values"]["bufferView"])
            io, vo = sp["indices"].get("byteOffset", 0), sp["values"].get("byteOffset", 0)
            for k in range(sp["count"]):
                idx = struct.unpack_from("<" + COMP_FMT[ic], idata, io + k * COMP_SIZE[ic])[0]
                out[idx] = list(struct.unpack_from("<%d%s" % (n, fmt), vdata, vo + k * n * size))
        if floats:
            norm = a.get("normalized", False)
            for e in out:
                for k in range(n):
                    x = e[k]
                    if ct != 5126 and norm:
                        x = max(x / NORM[ct], -1.0)
                    e[k] = f32(float(x))
        return out


def normalize(v):
    l = math.sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2])
    if l <= 1e-12:
        return [0.0, 1.0, 0.0]
    return [f32(v[0] / l), f32(v[1] / l), f32(v[2] / l)]


def mat_from_gltf(m):
    """Column-major 16 to rows."""
    return [[m[c * 4 + r] for c in range(4)] for r in range(4)]


def node_rest(n):
    """As app_g3d_gltf.c's node_rest(): t, r (x y z w), s."""
    t, r, s = [0.0, 0.0, 0.0], [0.0, 0.0, 0.0, 1.0], [1.0, 1.0, 1.0]
    if "matrix" in n:
        m = mat_from_gltf(n["matrix"])
        sx = math.sqrt(m[0][0] ** 2 + m[1][0] ** 2 + m[2][0] ** 2)
        sy = math.sqrt(m[0][1] ** 2 + m[1][1] ** 2 + m[2][1] ** 2)
        sz = math.sqrt(m[0][2] ** 2 + m[1][2] ** 2 + m[2][2] ** 2)
        det = (m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) -
               m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
               m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]))
        if det < 0:
            sx = -sx
        a = [[m[i][0] / sx if sx else 0.0, m[i][1] / sy if sy else 0.0,
              m[i][2] / sz if sz else 0.0] for i in range(3)]
        tr = a[0][0] + a[1][1] + a[2][2]
        if tr > 0:
            k = 0.5 / math.sqrt(tr + 1)
            q = [(a[2][1] - a[1][2]) * k, (a[0][2] - a[2][0]) * k, (a[1][0] - a[0][1]) * k, 0.25 / k]
        elif a[0][0] > a[1][1] and a[0][0] > a[2][2]:
            k = 2 * math.sqrt(1 + a[0][0] - a[1][1] - a[2][2])
            q = [0.25 * k, (a[0][1] + a[1][0]) / k, (a[0][2] + a[2][0]) / k, (a[2][1] - a[1][2]) / k]
        elif a[1][1] > a[2][2]:
            k = 2 * math.sqrt(1 + a[1][1] - a[0][0] - a[2][2])
            q = [(a[0][1] + a[1][0]) / k, 0.25 * k, (a[1][2] + a[2][1]) / k, (a[0][2] - a[2][0]) / k]
        else:
            k = 2 * math.sqrt(1 + a[2][2] - a[0][0] - a[1][1])
            q = [(a[0][2] + a[2][0]) / k, (a[1][2] + a[2][1]) / k, 0.25 * k, (a[1][0] - a[0][1]) / k]
        return [m[0][3], m[1][3], m[2][3]], q, [sx, sy, sz]
    if "translation" in n:
        t = list(n["translation"])
    if "scale" in n:
        s = list(n["scale"])
    if "rotation" in n:
        q = n["rotation"]
        l = sum(x * x for x in q)
        r = [x / math.sqrt(l) for x in q] if l > 1e-12 else [0.0, 0.0, 0.0, 1.0]
    return t, r, s


def triangles(g: Gltf, prim, nverts):
    """As app_g3d_gltf.c's triangles(): strips and fans unrolled, broken
    triangles dropped."""
    mode = prim.get("mode", 4)
    idx = [e[0] for e in g.read(prim["indices"], floats=False)] if "indices" in prim else None
    n = len(idx) if idx is not None else nverts
    nt = n // 3 if mode == 4 else (n - 2 if n >= 3 else 0)
    out = []
    for t in range(nt):
        if mode == 4:
            s = (t * 3, t * 3 + 1, t * 3 + 2)
        elif mode == 5:
            s = (t, t + 1 + (t & 1), t + 2 - (t & 1))
        else:
            s = (0, t + 1, t + 2)
        c = [idx[i] if idx is not None else i for i in s]
        if c[0] >= nverts or c[1] >= nverts or c[2] >= nverts or c[0] == c[1] or c[1] == c[2] or c[0] == c[2]:
            continue
        out += c
    return out


def weights(j4, w4, njoints):
    """As app_g3d_gltf.c's weights(), in 32-bit floats: up to four joints,
    weights rounded to add up to 255."""
    jw = [0, 0, 0, 0, 255, 0, 0, 0]
    w = [f32(x) for x in w4]
    s = 0.0
    for k in range(4):
        if j4[k] >= njoints or not w[k] > 0.0:
            w[k] = 0.0
        s = f32(s + w[k])
    if not s > 1e-6:
        return jw
    q = [int(f32(f32(f32(w[k] / s) * 255.0) + 0.5)) for k in range(4)]
    big = 0
    for k in range(4):
        if q[k] > q[big]:
            big = k
    q[big] += 255 - sum(q)
    for k in range(4):
        jw[k] = j4[k] if q[k] else 0
        jw[4 + k] = q[k]
    return jw


class Model:
    def __init__(self, path: Path):
        g = self.g = Gltf(path)
        j = g.j
        self.textures = []
        self.by_image = {}
        nodes = j.get("nodes", [])
        parent = [-1] * len(nodes)
        for i, n in enumerate(nodes):
            for c in n.get("children", []):
                parent[c] = i
        self.nodes = []
        for i, n in enumerate(nodes):
            t, r, s = node_rest(n)
            self.nodes.append((n.get("name", ""), parent[i], t, r, s))
        scenes = j.get("scenes", [])
        sc = scenes[j.get("scene", 0)] if scenes else None
        roots = set(sc.get("nodes", [])) if sc else None

        def in_scene(i):
            if roots is None:
                return True
            while parent[i] >= 0:
                i = parent[i]
            return i in roots

        self.skins = []
        for sk in j.get("skins", []):
            jn = sk["joints"]
            if not 1 <= len(jn) <= 256:
                raise ConvError("a skin has no joints" if not jn else "a skin has more than 256 joints")
            ibm = [[[1.0 if r == c else 0.0 for c in range(4)] for r in range(4)] for _ in jn]
            if "inverseBindMatrices" in sk:
                for k, m in enumerate(g.read(sk["inverseBindMatrices"])):
                    if k < len(ibm):
                        ibm[k] = mat_from_gltf(m)
            self.skins.append((jn, ibm))

        self.parts = []
        for i, n in enumerate(nodes):
            if "mesh" not in n or not in_scene(i):
                continue
            for prim in j["meshes"][n["mesh"]].get("primitives", []):
                p = self.part(i, n, prim)
                if p:
                    self.parts.append(p)
        if not self.parts:
            raise ConvError("the model has no triangles")
        self.clips = [c for c in (self.clip(a) for a in j.get("animations", [])) if c]

    def texture(self, ti):
        j = self.g.j
        tex = j["textures"][ti]
        src = tex.get("source")
        if src is None:
            return -1
        if src in self.by_image:
            return self.by_image[src]
        im = j["images"][src]
        if "bufferView" in im:
            data = self.g.view(im["bufferView"])
        elif "uri" in im:
            data = self.g._uri(im["uri"])
        else:
            return -1
        w, h, px = image_pixels(data)
        rs = rt = True
        smooth = True
        if "sampler" in tex:
            sm = j["samplers"][tex["sampler"]]
            rs = sm.get("wrapS", 10497) != 33071
            rt = sm.get("wrapT", 10497) != 33071
            smooth = sm.get("magFilter", 9729) != 9728
        self.textures.append(Texture(w, h, px, rs, rt, smooth))
        self.by_image[src] = len(self.textures) - 1
        return self.by_image[src]

    def part(self, node_i, node, prim):
        g, j = self.g, self.g.j
        at = prim.get("attributes", {})
        if prim.get("mode", 4) not in (4, 5, 6) or "POSITION" not in at:
            return None
        pos = g.read(at["POSITION"])
        nv = len(pos)
        if not 3 <= nv <= 65535:
            return None
        tri = triangles(g, prim, nv)
        if not tri:
            return None
        base, emis = [0.8, 0.8, 0.8, 1.0], [0.0, 0.0, 0.0]
        unlit = double = False
        blend, cutoff, tv = G3D_OPAQUE, 128, None
        if "material" in prim:
            m = j["materials"][prim["material"]]
            pbr = m.get("pbrMetallicRoughness", {})
            base = [f32(x) for x in pbr.get("baseColorFactor", base)]
            tv = pbr.get("baseColorTexture")
            ext = m.get("extensions", {})
            strength = ext.get("KHR_materials_emissive_strength", {}).get("emissiveStrength", 1.0)
            emis = [f32(f32(x) * f32(strength)) for x in m.get("emissiveFactor", [0, 0, 0])]
            unlit = "KHR_materials_unlit" in ext
            double = bool(m.get("doubleSided", False))
            mode = m.get("alphaMode", "OPAQUE")
            if mode == "BLEND":
                blend = G3D_ALPHA
            elif mode == "MASK":
                k = f32(f32(m.get("alphaCutoff", 0.5)) * 255.0) + 0.5
                blend, cutoff = G3D_CUTOUT, int(min(max(k, 1.0), 255.0))
        if any(e > 0.01 for e in emis):
            unlit = True
        uv_set = tv.get("texCoord", 0) if tv else 0
        uv = g.read(at["TEXCOORD_%d" % uv_set]) if "TEXCOORD_%d" % uv_set in at else None
        tex = self.texture(tv["index"]) if tv and uv else -1
        nrm = [normalize(v) for v in g.read(at["NORMAL"])] if "NORMAL" in at else None
        col = g.read(at["COLOR_0"]) if "COLOR_0" in at else None
        skin = node.get("skin", -1)
        jw = None
        if skin >= 0:
            njoints = len(self.skins[skin][0])
            js = g.read(at["JOINTS_0"], floats=False) if "JOINTS_0" in at else None
            ws = g.read(at["WEIGHTS_0"]) if "WEIGHTS_0" in at else None
            jw = [weights(js[i], ws[i], njoints) if js and ws else [0, 0, 0, 0, 255, 0, 0, 0]
                  for i in range(nv)]
        if nrm is None:
            acc = [[0.0, 0.0, 0.0] for _ in range(nv)]
            for k in range(0, len(tri), 3):
                a, b, c = pos[tri[k]], pos[tri[k + 1]], pos[tri[k + 2]]
                e1 = [f32(b[i] - a[i]) for i in range(3)]
                e2 = [f32(c[i] - a[i]) for i in range(3)]
                f = [f32(f32(e1[1] * e2[2]) - f32(e1[2] * e2[1])),
                     f32(f32(e1[2] * e2[0]) - f32(e1[0] * e2[2])),
                     f32(f32(e1[0] * e2[1]) - f32(e1[1] * e2[0]))]
                for v in tri[k:k + 3]:
                    for i in range(3):
                        acc[v][i] = f32(acc[v][i] + f[i])
            nrm = [normalize(v) for v in acc]
        colours = []
        for i in range(nv):
            vc = [1.0, 1.0, 1.0, 1.0]
            if col:
                vc[:len(col[i])] = col[i]
            colours.append([srgb(f32(f32(base[k] * vc[k]) + emis[k])) for k in range(3)] +
                           [f32(base[3] * vc[3])])
        uvs = [[u[0], f32(1.0 - u[1])] for u in uv] if uv else [[0.0, 1.0]] * nv
        return {"node": node_i, "skin": skin, "tex": tex, "blend": blend, "cutoff": cutoff,
                "unlit": unlit, "double": double, "pos": pos, "nrm": nrm, "uv": uvs,
                "col": colours, "jw": jw, "idx": tri}

    def clip(self, an):
        g, j = self.g, self.g.j
        chans, length = [], 0.0
        for ch in an.get("channels", []):
            tgt = ch.get("target", {})
            path = {"translation": PATH_T, "rotation": PATH_R, "scale": PATH_S}.get(tgt.get("path"))
            if path is None or "node" not in tgt:
                continue
            sm = an["samplers"][ch["sampler"]]
            interp = {"STEP": INTERP_STEP, "CUBICSPLINE": INTERP_CUBIC}.get(
                sm.get("interpolation", "LINEAR"), INTERP_LINEAR)
            times = [e[0] for e in g.read(sm["input"])]
            vals = g.read(sm["output"])
            comps = 4 if path == PATH_R else 3
            per = 3 if interp == INTERP_CUBIC else 1
            if not times or len(vals[0]) != comps or len(vals) != len(times) * per:
                continue
            chans.append((tgt["node"], path, interp, times, [x for v in vals for x in v]))
            length = max(length, times[-1])
        if not chans:
            return None
        return (an.get("name", "clip"), length, chans)

    def write(self, out: Path):
        b = bytearray(b"G3DM" + struct.pack("<I", 1))
        b += struct.pack("<I", len(self.textures))
        for t in self.textures:
            b += t.record()
        b += struct.pack("<I", len(self.nodes))
        for name, parent, t, r, s in self.nodes:
            b += name.encode("utf-8")[:31].ljust(32, b"\0")
            b += struct.pack("<i10f", parent, *t, *r, *s)
        b += struct.pack("<I", len(self.skins))
        for joints, ibm in self.skins:
            b += struct.pack("<I%di" % len(joints), len(joints), *joints)
            for m in ibm:
                b += struct.pack("<16f", *[x for row in m for x in row])
        b += struct.pack("<I", len(self.parts))
        for p in self.parts:
            nv, ni = len(p["pos"]), len(p["idx"])
            b += struct.pack("<3i4B2I", p["node"], p["skin"], p["tex"], p["blend"], p["cutoff"],
                             1 if p["unlit"] else 0, 1 if p["double"] else 0, nv, ni)
            for key in ("pos", "nrm", "uv", "col"):
                flat = [x for v in p[key] for x in v]
                b += struct.pack("<%df" % len(flat), *flat)
            if p["skin"] >= 0:
                b += pad4(bytes(x for v in p["jw"] for x in v))
            b += pad4(struct.pack("<%dH" % ni, *p["idx"]))
        b += struct.pack("<I", len(self.clips))
        for name, length, chans in self.clips:
            b += name.encode("utf-8")[:31].ljust(32, b"\0")
            b += struct.pack("<fI", length, len(chans))
            for node, path, interp, times, vals in chans:
                b += struct.pack("<i4BI", node, path, interp, 0, 0, len(times))
                b += struct.pack("<%df" % len(times), *times)
                b += struct.pack("<%df" % len(vals), *vals)
        out.write_bytes(bytes(b))


# ---- Command line ------------------------------------------------------------

MODEL_EXT = {".glb", ".gltf"}
IMAGE_EXT = {".png", ".jpg", ".jpeg", ".bmp", ".gif", ".tga", ".webp"}


def convert(src: Path, out: Path | None, sharp: bool, clamp: bool, quiet: bool,
            two_d: bool = False) -> Path:
    ext = src.suffix.lower()
    if ext in MODEL_EXT:
        out = out or src.with_suffix(".g3d")
        m = Model(src)
        m.write(out)
        if not quiet:
            tris = sum(len(p["idx"]) for p in m.parts) // 3
            print(f"{src} -> {out}: {len(m.parts)} parts, {tris} triangles, "
                  f"{len(m.textures)} textures, {len(m.skins)} skins, {len(m.clips)} clips")
        return out
    if ext in IMAGE_EXT:
        out = out or src.with_suffix(".g3t")
        w, h, px = image_pixels(src.read_bytes())
        t = Texture(w, h, px, not clamp, not clamp, not sharp, two_d)
        out.write_bytes(b"G3DT" + struct.pack("<I", 1) + t.record())
        if not quiet:
            how = "on" if two_d else "as"
            print(f"{src} -> {out}: {w}x{h} {how} {t.w}x{t.h}, {t.levels} mipmaps")
        return out
    raise ConvError(f"{src}: not a .glb, .gltf or picture")


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description="glTF models and pictures to the SDK's .g3d and .g3t files")
    ap.add_argument("inputs", nargs="+", help=".glb/.gltf models, pictures, or folders of them")
    ap.add_argument("-o", "--output", help="the output file (one input only)")
    ap.add_argument("--sharp", action="store_true", help="pictures: sharp pixels when magnified")
    ap.add_argument("--clamp", action="store_true", help="pictures: stretch the edges instead of repeating")
    ap.add_argument("--2d", dest="two_d", action="store_true",
                    help="pictures: for g2d_ drawing: not stretched, every pixel exact (implies --sharp --clamp)")
    ap.add_argument("-q", "--quiet", action="store_true")
    ap.add_argument("--version", action="version", version="g3dconv " + __version__)
    a = ap.parse_args(argv)
    files = []
    for item in a.inputs:
        p = Path(item)
        if p.is_dir():
            files += sorted(f for f in p.rglob("*") if f.suffix.lower() in MODEL_EXT | IMAGE_EXT)
        else:
            files.append(p)
    if a.output and len(files) != 1:
        print("-o needs exactly one input", file=sys.stderr)
        return 2
    status = 0
    for f in files:
        try:
            convert(f, Path(a.output) if a.output else None, a.sharp, a.clamp, a.quiet, a.two_d)
        except (ConvError, OSError, KeyError, IndexError, struct.error, ValueError) as e:
            print(f"{f}: {e}", file=sys.stderr)
            status = 1
    return status


if __name__ == "__main__":
    sys.exit(main())
