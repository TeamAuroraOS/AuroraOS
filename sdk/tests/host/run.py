"""Builds and runs the SDK runtime's host tests: the real runtime and OS
sources, compiled for the PC with devkitPro's msys gcc, against a model of the
ARM11 core, scripted servers and a FatFs RAM disk (see README.md).

    py sdk/tests/host/run.py [-v] [--keep] [TEST ...]

TEST names a test_*.c file without the prefix and suffix (sockets, dirent);
all of them run by default. The build goes to sdk/build/host.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
BUILD = ROOT / "sdk" / "build" / "host"
MSYS_BIN = Path(os.environ.get("MSYS_BIN", r"C:\devkitPro\msys2\usr\bin"))

GCC = MSYS_BIN / "gcc.exe"

# The real code under test, copied with its inline assembly taken out (cache
# and coprocessor operations, which mean nothing on a PC).
SOURCES = [
    "sdk/runtime/app_socket.c",
    "sdk/runtime/app_dirent.c",
    "sdk/runtime/app_net.c",
    "sdk/runtime/app_fs.c",
    "sdk/runtime/app_romfs.c",
    "sdk/runtime/app_music.c",
    "src/wavload.c",
    "src/os/AppNet.c",
    "src/os/WiFiTcp.c",
    "src/os/WiFiUdp.c",
    "src/os/Net11.c",
    "src/os/Uds.c",
    "src/os/Crypto.c",
    "src/ff.c",
    "src/ffunicode.c",
]
# Sources only one test links, alone: the ARM11 core's own code shares names
# with the app side (net_ping, for one), as two binaries may. The UDS codec
# and its crypto are a self-contained pair, so the uds test links just them.
ONLY = {"net11": ["Net11.c"], "tcp_listen": ["Net11.c"],
        "uds": ["Uds.c", "Crypto.c"]}
# The harness's own files: those standing in for the OS, and those standing
# in for runtime files it does not build (with the runtime's headers).
HARNESS = ["stubs.c", "core_model.c", "ramdisk.c"]
HARNESS_RT = ["stubs_rt.c"]
# Names the runtime defines that the PC's C library has too.
RENAMED = ["app_socket.c", "app_dirent.c"]

WARN = ["-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-pointer-to-int-cast",
        "-Wno-int-to-pointer-cast", "-Wno-unused-function"]


def strip_asm(text: str) -> str:
    """Removes every __asm__ statement, balancing its parentheses."""
    out, i = [], 0
    pat = re.compile(r"__asm__\s*(volatile\s*)?\(")
    while True:
        m = pat.search(text, i)
        if not m:
            out.append(text[i:])
            return "".join(out)
        out.append(text[i:m.start()])
        j, depth = m.end(), 1
        while depth:
            c = text[j]
            if c == '"':
                j += 1
                while text[j] != '"':
                    j += 2 if text[j] == "\\" else 1
            elif c == "(":
                depth += 1
            elif c == ")":
                depth -= 1
            j += 1
        # A statement ends with ';'; as an expression it leaves a 0.
        k = j
        while text[k] in " \t":
            k += 1
        if text[k] == ";":
            out.append(";")
            i = k + 1
        else:
            out.append("0")
            i = j


def devkitarm() -> Path:
    """devkitARM's folder. Its DEVKITARM variable is often an MSYS path such
    as /opt/devkitpro/devkitARM, which Windows Python cannot open."""
    gcc = shutil.which("arm-none-eabi-gcc")
    for c in (os.environ.get("DEVKITARM"), gcc and Path(gcc).parents[1],
              r"C:\devkitPro\devkitARM"):
        if c and (Path(c) / "arm-none-eabi" / "include" / "sys" /
                  "dirent.h").exists():
            return Path(c)
    raise SystemExit("devkitARM not found (set DEVKITARM)")


# --- A reference AES-128 and the UDS vectors, independent of the C under
# test, so a match proves the codec against a second implementation. ---

_SBOX = []
_RCON = [0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1B, 0x36]


def _aes_sbox():
    if _SBOX:
        return _SBOX
    p = q = 1
    sbox = [0] * 256
    while True:
        p = p ^ ((p << 1) & 0xFF) ^ (0x1B if p & 0x80 else 0)
        q ^= q << 1
        q ^= q << 2
        q ^= q << 4
        q &= 0xFF
        if q & 0x80:
            q ^= 0x09
        q &= 0xFF
        x = q ^ ((q << 1) | (q >> 7)) ^ ((q << 2) | (q >> 6)) ^ \
            ((q << 3) | (q >> 5)) ^ ((q << 4) | (q >> 4))
        sbox[p] = (x ^ 0x63) & 0xFF
        if p == 1:
            break
    sbox[0] = 0x63
    _SBOX.extend(sbox)
    return _SBOX


def _aes_expand(key):
    sbox = _aes_sbox()
    rk = [list(key[i * 4:i * 4 + 4]) for i in range(4)]
    for i in range(4, 44):
        t = list(rk[i - 1])
        if i % 4 == 0:
            t = t[1:] + t[:1]
            t = [sbox[b] for b in t]
            t[0] ^= _RCON[i // 4 - 1]
        rk.append([rk[i - 4][j] ^ t[j] for j in range(4)])
    return rk


def _xtime(a):
    return ((a << 1) ^ 0x1B) & 0xFF if a & 0x80 else (a << 1)


def _aes_encrypt_block(rk, blk):
    sbox = _aes_sbox()
    s = [[blk[r + 4 * c] for c in range(4)] for r in range(4)]

    def addrk(rnd):
        for c in range(4):
            for r in range(4):
                s[r][c] ^= rk[rnd * 4 + c][r]
    addrk(0)
    for rnd in range(1, 11):
        for r in range(4):
            for c in range(4):
                s[r][c] = sbox[s[r][c]]
        for r in range(1, 4):
            s[r] = s[r][r:] + s[r][:r]
        if rnd != 10:
            for c in range(4):
                a = [s[r][c] for r in range(4)]
                s[0][c] = _xtime(a[0]) ^ (_xtime(a[1]) ^ a[1]) ^ a[2] ^ a[3]
                s[1][c] = a[0] ^ _xtime(a[1]) ^ (_xtime(a[2]) ^ a[2]) ^ a[3]
                s[2][c] = a[0] ^ a[1] ^ _xtime(a[2]) ^ (_xtime(a[3]) ^ a[3])
                s[3][c] = (_xtime(a[0]) ^ a[0]) ^ a[1] ^ a[2] ^ _xtime(a[3])
                for r in range(4):
                    s[r][c] &= 0xFF
        addrk(rnd)
    return bytes(s[r][c] for c in range(4) for r in range(4))


def _aes_ctr(key, ctr, data):
    rk = _aes_expand(key)
    out = bytearray(len(data))
    c = bytearray(ctr)
    ks = b""
    for i in range(len(data)):
        if i % 16 == 0:
            ks = _aes_encrypt_block(rk, bytes(c))
            for j in range(15, -1, -1):
                c[j] = (c[j] + 1) & 0xFF
                if c[j]:
                    break
        out[i] = data[i] ^ ks[i % 16]
    return bytes(out)


def _md5(b):
    import hashlib
    return hashlib.md5(b).digest()


def _sha1(b):
    import hashlib
    return hashlib.sha1(b).digest()


def _beacon_ctr(mac, comm_id, nid, net_id):
    import struct
    return (bytes(mac) + struct.pack("<I", comm_id) + bytes([nid, 0]) +
            struct.pack("<I", net_id))


def _beacon_block(mac, comm_id, nid, net_id, nodes, key):
    import struct
    buf = bytearray(0x12)  # md5[16] + bitmask(0)
    for fcs, uname, node_id in nodes:
        rec = struct.pack(">Q", fcs)
        for u in uname:
            rec += struct.pack(">H", u)
        rec += struct.pack(">H", node_id)
        buf += rec
    buf[0:16] = _md5(bytes(buf[0x10:]))
    return _aes_ctr(key, _beacon_ctr(mac, comm_id, nid, net_id), bytes(buf))


def _netinfo_img(mac, chan, comm_id, nid, attrs, net_id, total, mx, app):
    import struct
    img = bytearray(0x108)
    img[0:6] = bytes(mac)
    img[6] = chan
    img[8] = 1
    img[0x0C:0x0F] = bytes([0x00, 0x1F, 0x32])
    img[0x0F] = 21
    img[0x10:0x14] = struct.pack(">I", comm_id)
    img[0x14] = nid
    img[0x16:0x18] = struct.pack(">H", attrs)
    img[0x18:0x1C] = struct.pack(">I", net_id)
    img[0x1C] = total
    img[0x1D] = mx
    img[0x3F] = len(app)
    img[0x40:0x40 + len(app)] = app
    return bytes(img)


def _beacon_build(mac, chan, comm_id, nid, attrs, net_id, total, mx, app,
                  nodes, key):
    img = _netinfo_img(mac, chan, comm_id, nid, attrs, net_id, total, mx, app)
    out = bytearray()
    # Dummy tag
    out += bytes([221, 7, 0x00, 0x1F, 0x32, 20, 0x0A, 0x00, 0x00])
    # NetworkInfo tag
    ni_body = bytearray(img[0x0C:0x0C + 0x1F]) + bytes(0x14) + \
        bytes([len(app)]) + app
    ni_body[0x1F:0x1F + 0x14] = _sha1(bytes(ni_body))
    out += bytes([221, len(ni_body)]) + bytes(ni_body)
    # Encrypted tags
    block = _beacon_block(mac, comm_id, nid, net_id, nodes, key)
    p0 = min(0xFA, len(block))
    out += bytes([221, 4 + p0, 0x00, 0x1F, 0x32, 24]) + block[:p0]
    if len(block) > 0xFA:
        p1 = len(block) - 0xFA
        out += bytes([221, 4 + p1, 0x00, 0x1F, 0x32, 25]) + block[0xFA:]
    return bytes(out)


def _data_ctr(mac, comm_id, nid, net_id):
    import struct
    return _md5(struct.pack("<I", comm_id) + struct.pack("<I", net_id) +
                bytes(mac) + struct.pack("<H", nid))


def _ccmp_key(key2d, passwd, mac, comm_id, nid, net_id):
    return _aes_ctr(key2d, _data_ctr(mac, comm_id, nid, net_id), _md5(passwd))


def _dlp_checksum(pkt, seed):
    h = 0
    words = len(pkt) // 4
    for i in range(words):
        w = list(pkt[i * 4:i * 4 + 4])
        if i == 2:
            w = [0, 0, 0, 0]
        h = (h + ((w[0] << 24) | (w[1] << 16) | (w[2] << 8) | w[3])) & 0xFFFFFFFF
    rem = len(pkt) & 3
    if rem:
        w = list(pkt[len(pkt) - rem:]) + [0] * (4 - rem)
        h = (h + ((w[0] << 24) | (w[1] << 16) | (w[2] << 8) | w[3])) & 0xFFFFFFFF
    nex = ((seed >> 24) & 7) + 2
    nsh = ((seed >> 16) & 15) + 4
    aes_swap = (((seed & 0xFF) << 24) | (((seed >> 8) & 0xFF) << 16) |
                (((seed >> 16) & 0xFF) << 8) | ((seed >> 24) & 0xFF))
    for _ in range(nex):
        h = (((h >> nsh) | (h << nsh)) & 0xFFFFFFFF) ^ aes_swap
        h &= 0xFFFFFFFF
    return (((h & 0xFF) << 24) | (((h >> 8) & 0xFF) << 16) |
            (((h >> 16) & 0xFF) << 8) | ((h >> 24) & 0xFF))


def _dlp_seed(mac, key39, iv):
    ctr = bytes((mac[i % 6] ^ iv[i]) & 0xFF for i in range(16))
    out = _aes_ctr(key39, ctr, b"\0\0\0\0")
    return out[0] | (out[1] << 8) | (out[2] << 16) | (out[3] << 24)


def uds_vectors(inc) -> None:
    """Writes uds_vectors.h for test_uds.c: values computed here (hashlib
    MD5/SHA-1, the reference AES above) that the C codec must reproduce."""
    def carr(name, data):
        body = ", ".join(str(b) for b in bytes(data))
        return f"static const uint8_t {name}[] = {{{body}}};\n"

    mac = [0x04, 0x03, 0xD6, 0x11, 0x22, 0x33]
    comm_id, nid, net_id = 0x0A413245, 0x07, 0x89ABCDEF
    md5_lens = [0, 3, 55, 56, 64, 120]
    md5_in = [bytes((i * 7 + k) & 0xFF for i in range(n))
              for k, n in enumerate(md5_lens)]
    ctr_key = bytes(range(16))
    ctr_ctr = bytes((i * 11 + 1) & 0xFF for i in range(16))
    ctr_in = bytes((i * 5 + 2) & 0xFF for i in range(40))
    key2d = bytes((i * 3 + 1) & 0xFF for i in range(16))
    passwd = b"testpass"
    beacon_key = bytes(range(16))
    app = bytes(range(10))
    nodes = [(0x1122334455667788, [0x41, 0x62] + [0] * 8, 1),
             (0x99AABBCCDDEEFF00, [0x5A] + [0] * 9, 2),
             (0, [0] * 10, 0)]
    beacon = _beacon_build(mac, 11, comm_id, nid, 0x1234, net_id, 2, 3, app,
                           nodes, beacon_key)
    dlp_pkt = bytes((i * 13 + 7) & 0xFF for i in range(0x14))
    dlp_seed_val = 0x12345678
    key39 = bytes((i * 5 + 2) & 0xFF for i in range(16))
    dlp_iv = bytes((i * 9 + 3) & 0xFF for i in range(16))

    out = ["/* Generated by run.py for test_uds.c; do not edit. */\n",
           "#ifndef UDS_VECTORS_H\n#define UDS_VECTORS_H\n",
           "#include <stdint.h>\n",
           f"#define UDS_VEC_MAXLEN 128\n",
           f"#define UDS_VEC_MD5_N {len(md5_lens)}\n"]
    rows = []
    for i, b in enumerate(md5_in):
        rows.append("{" + ", ".join(str(x) for x in (b + bytes(128 - len(b)))) +
                    "}")
    out.append("static const uint8_t uds_vec_md5_in[UDS_VEC_MD5_N]"
               "[UDS_VEC_MAXLEN] = {\n  " + ",\n  ".join(rows) + "};\n")
    out.append("static const uint32_t uds_vec_md5_len[UDS_VEC_MD5_N] = {" +
               ", ".join(str(n) for n in md5_lens) + "};\n")
    hrows = ["{" + ", ".join(str(x) for x in _md5(b)) + "}" for b in md5_in]
    out.append("static const uint8_t uds_vec_md5_out[UDS_VEC_MD5_N][16] = {\n  "
               + ",\n  ".join(hrows) + "};\n")
    out.append(carr("uds_vec_ctr_key", ctr_key))
    out.append(carr("uds_vec_ctr_ctr", ctr_ctr))
    out.append(carr("uds_vec_ctr_in", ctr_in))
    out.append(f"#define UDS_VEC_CTR_LEN {len(ctr_in)}\n")
    out.append(carr("uds_vec_ctr_out", _aes_ctr(ctr_key, ctr_ctr, ctr_in)))
    out.append(carr("uds_vec_host_mac", mac))
    out.append(f"#define UDS_VEC_COMM_ID 0x{comm_id:08X}u\n")
    out.append(f"#define UDS_VEC_ID {nid}u\n")
    out.append(f"#define UDS_VEC_NET_ID 0x{net_id:08X}u\n")
    out.append(carr("uds_vec_key2d", key2d))
    out.append(carr("uds_vec_pass", passwd))
    out.append(f"#define UDS_VEC_PASS_LEN {len(passwd)}u\n")
    out.append(carr("uds_vec_ccmp_key",
                    _ccmp_key(key2d, passwd, mac, comm_id, nid, net_id)))
    out.append(carr("uds_vec_beacon_key", beacon_key))
    out.append(carr("uds_vec_app_data", app))
    out.append(f"#define UDS_VEC_APP_LEN {len(app)}u\n")
    out.append(carr("uds_vec_beacon", beacon))
    out.append(f"#define UDS_VEC_BEACON_LEN {len(beacon)}u\n")
    out.append(carr("uds_vec_dlp_pkt", dlp_pkt))
    out.append(f"#define UDS_VEC_DLP_LEN {len(dlp_pkt)}u\n")
    out.append(f"#define UDS_VEC_DLP_SEED 0x{dlp_seed_val:08X}u\n")
    out.append(f"#define UDS_VEC_DLP_CKSUM 0x{_dlp_checksum(dlp_pkt, dlp_seed_val):08X}u\n")
    out.append(carr("uds_vec_key39", key39))
    out.append(carr("uds_vec_dlp_iv", dlp_iv))
    out.append(f"#define UDS_VEC_DLP_SEED2 0x{_dlp_seed(mac, key39, dlp_iv):08X}u\n")
    out.append("#endif\n")
    (inc / "uds_vectors.h").write_bytes("".join(out).encode("ascii"))


def prepare() -> None:
    src = BUILD / "src"
    inc = BUILD / "include"
    src.mkdir(parents=True)
    (inc / "sys").mkdir(parents=True)
    for rel in SOURCES:
        p = ROOT / rel
        (src / p.name).write_bytes(strip_asm(p.read_bytes().decode("ascii"))
                                   .encode("ascii"))
    # FatFs with f_mkfs, for the RAM disk. ff.h comes along so its
    # "ffconf.h" is this one.
    conf = (ROOT / "include" / "ffconf.h").read_bytes().decode("ascii")
    conf, n = re.subn(r"#define FF_USE_MKFS\s+0", "#define FF_USE_MKFS 1", conf)
    if n != 1:
        raise SystemExit("ffconf.h: FF_USE_MKFS not found")
    (inc / "ffconf.h").write_bytes(conf.encode("ascii"))
    shutil.copy(ROOT / "include" / "ff.h", inc / "ff.h")
    # devkitARM's <dirent.h> (libsysbase's DIR), which app_dirent.c fills in,
    # with DIR_ITER lifted out of its iosupport.h: the rest of that header is
    # newlib's locks and devoptab, which the PC's C library does not have.
    dk = devkitarm() / "arm-none-eabi" / "include" / "sys"
    dirent = (dk / "dirent.h").read_bytes().decode("ascii")
    io = (dk / "iosupport.h").read_bytes().decode("ascii")
    m = re.search(r"typedef struct \{[^}]*\} DIR_ITER;", io)
    if not m or "#include <sys/iosupport.h>" not in dirent:
        raise SystemExit("devkitARM's dirent.h is not as expected")
    dirent = dirent.replace("#include <sys/iosupport.h>", m.group(0))
    dirent = dirent.replace("#include <sys/syslimits.h>",
                            "#include <limits.h>")
    (inc / "sys" / "dirent.h").write_bytes(dirent.encode("ascii"))
    (inc / "dirent.h").write_bytes(b"#include <sys/dirent.h>\n")
    romfs_fixture(BUILD / "romfs_test.bin")
    music_fixtures(BUILD / "music")
    uds_vectors(inc)


def music_fixtures(out: Path) -> None:
    """Songs made by sdk/qoaconv.py for test_music.c, each with its samples
    as qoaconv.py decodes them (.raw, 16-bit, channels interleaved): what the
    speakers should play. The tones change all the time, so any sample out
    of place shows."""
    import array
    import math
    sys.path.insert(0, str(ROOT / "sdk"))
    import qoaconv
    import romfs
    out.mkdir(parents=True, exist_ok=True)

    def tone(rate, secs, channels, seed):
        n = int(rate * secs)
        a = array.array("h", bytes(2 * n * channels))
        for i in range(n):
            t = i / rate
            for c in range(channels):
                f = 180.0 + 90.0 * c + 60.0 * t + seed
                v = 0.45 * math.sin(2 * math.pi * f * t) + \
                    0.2 * math.sin(2 * math.pi * (f * 2.01 + 7 * c) * t + seed)
                a[i * channels + c] = int(v * 32767 * (0.6 + 0.4 * math.sin(3.1 * t + c)))
        return a

    songs = {
        "song": (tone(32728, 3.3, 2, 0), 2, 32728, None),
        "loop": (tone(32728, 2.5, 2, 3), 2, 32728, (32728, 65456)),  # 1.0 to 2.0 s
        "mono": (tone(22050, 1.5, 1, 5), 1, 22050, None),
    }
    for name, (smp, ch, rate, loop) in songs.items():
        q = qoaconv.encode(smp, ch, rate, loop)
        (out / f"{name}.qoa").write_bytes(q)
        (out / f"{name}.raw").write_bytes(qoaconv.decode_samples(q).tobytes())
    app = (b"AURC" + struct_pack_header() + b"\0" * 300 + b"AIC1" + b"\0" * 2052)
    (out / "app.bin").write_bytes(
        romfs.attach(app, romfs.make([("music/song.qoa", (out / "song.qoa").read_bytes())])))


def struct_pack_header() -> bytes:
    import struct
    return struct.pack("<8I", 36, 300, 0x22000000, 0x22000000, 0, 0, 0, 0)


def romfs_fixture(out: Path) -> None:
    """An app with a colour icon and a romfs pack made by sdk/romfs.py, for
    test_romfs.c: the files it holds are the test's expectations."""
    import struct
    sys.path.insert(0, str(ROOT / "sdk"))
    import romfs
    big = bytes((i * 7 + (i >> 8)) & 0xFF for i in range(70000))
    level = bytes((i * 13) & 0xFF for i in range(5000))
    pcm = bytes((i * 3) & 0xFF for i in range(400))  # 8-bit mono
    wav = (b"RIFF" + struct.pack("<I", 36 + len(pcm)) + b"WAVE" +
           b"fmt " + struct.pack("<IHHIIHH", 16, 1, 1, 8000, 8000, 1, 8) +
           b"data" + struct.pack("<I", len(pcm)) + pcm)
    pack = romfs.make([("hello.txt", b"Hello from romfs\n"),
                       ("Models/Level.g3d", level), ("big.bin", big),
                       ("empty.txt", b""), ("a/b.txt", b"b"),
                       ("a/b/c.txt", b"cc"), ("sounds/beep.wav", wav)])
    payload = b"\0" * 300
    app = (b"AURC" + struct.pack("<8I", 36, len(payload), 0x22000000,
                                 0x22000000, 0, 0, 0, 0) + payload +
           b"AIC1" + b"\0" * 2052)
    out.write_bytes(romfs.attach(app, pack))


def mp(p) -> str:
    """A path as msys gcc takes it everywhere, -include included: /d/..."""
    s = Path(p).as_posix()
    return "/" + s[0].lower() + s[2:] if len(s) > 1 and s[1] == ":" else s


def env() -> dict:
    e = dict(os.environ)
    e["PATH"] = str(MSYS_BIN) + os.pathsep + e.get("PATH", "")
    e["ROMFS_FIXTURE"] = str(BUILD / "romfs_test.bin")
    e["MUSIC_FIXTURES"] = str(BUILD / "music")
    tmp = BUILD / "tmp"
    tmp.mkdir(exist_ok=True)
    for k in ("TMP", "TEMP", "TMPDIR"):
        e[k] = str(tmp)
    return e


def cc(args: list, verbose: bool) -> None:
    cmd = [str(GCC)] + args
    if verbose:
        print(" ".join(cmd))
    r = subprocess.run(cmd, env=env(), capture_output=True, text=True)
    if r.stdout or r.stderr:
        sys.stdout.write(r.stdout + r.stderr)
    if r.returncode:
        raise SystemExit(f"compile failed: {args[-1]}")


def build(tests: list, verbose: bool) -> list:
    b = mp(BUILD)
    os_inc = ["-I" + mp(BUILD / "include"),
              "-I" + mp(ROOT / "include"),
              "-I" + mp(ROOT / "src" / "os")]
    sdk_inc = ["-I" + mp(HERE),
               "-I" + mp(ROOT / "sdk" / "include"),
               "-I" + mp(ROOT / "sdk" / "runtime")]
    base = ["-c", "-O1", "-g", "-std=gnu11", "-DAURORA_HOST_TEST"] + WARN
    objs = []
    for name in [Path(s).name for s in SOURCES]:
        o = f"{b}/{name}.o"
        extra = ["-include", mp(HERE / "rename.h")] \
            if name in RENAMED else []
        # The runtime's own headers first, as aurcc.py builds it.
        cc(base + extra + os_inc[:1] + sdk_inc + os_inc[1:] +
           [f"{b}/src/{name}", "-o", o], verbose)
        objs.append(o)
    for name in HARNESS:
        o = f"{b}/{name}.o"
        cc(base + os_inc + ["-I" + mp(HERE),
                            mp(HERE / name), "-o", o], verbose)
        objs.append(o)
    for name in HARNESS_RT:
        o = f"{b}/{name}.o"
        cc(base + os_inc[:1] + sdk_inc + os_inc[1:] +
           [mp(HERE / name), "-o", o], verbose)
        objs.append(o)
    exes = []
    for t in tests:
        o = f"{b}/test_{t}.o"
        cc(base + ["-include", mp(HERE / "rename.h")] + os_inc[:1] +
           sdk_inc + os_inc[1:] + [mp(HERE / f"test_{t}.c"), "-o", o],
           verbose)
        exe = BUILD / f"test_{t}.exe"
        mine = ONLY.get(t, [])
        held = {n for names in ONLY.values() for n in names} - set(mine)
        # A core test links the core's code alone.
        use = [x for x in objs
               if (Path(x).name[:-2] in mine if mine
                   else Path(x).name[:-2] not in held)]
        cmd = [str(GCC), o] + use + ["-o", mp(exe)]
        if verbose:
            print(" ".join(cmd))
        r = subprocess.run(cmd, env=env(), capture_output=True, text=True)
        if r.returncode:
            sys.stdout.write(r.stdout + r.stderr)
            raise SystemExit(f"link failed: test_{t}")
        exes.append((t, str(exe)))
    return exes


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("tests", nargs="*")
    ap.add_argument("-v", "--verbose", action="store_true")
    ap.add_argument("--keep", action="store_true",
                    help="keep the build folder from the last run")
    a = ap.parse_args(argv)
    if not GCC.exists():
        print(f"msys gcc not found at {GCC} (set MSYS_BIN)")
        return 2
    known = sorted(p.stem[5:] for p in HERE.glob("test_*.c"))
    tests = a.tests or known
    for t in tests:
        if t not in known:
            print(f"no test called {t}; there are: {', '.join(known)}")
            return 2
    if BUILD.exists() and not a.keep:
        shutil.rmtree(BUILD)
    if not BUILD.exists():
        prepare()
    failed = 0
    for t, exe in build(tests, a.verbose):
        # Each test is its own process, so one cannot leave state for another.
        r = subprocess.run([exe], env=env(), capture_output=True, text=True,
                           timeout=600)
        sys.stdout.write(r.stdout + r.stderr)
        if r.returncode:
            failed += 1
            print(f"test_{t}: FAILED (exit {r.returncode})")
    print("all host tests passed" if not failed else f"{failed} test(s) failed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
