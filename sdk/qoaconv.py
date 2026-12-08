"""qoaconv: turns songs into .qoa files for the SDK's music_ calls (SDK 1.11).

    py sdk/qoaconv.py song.wav                  # song.qoa beside it
    py sdk/qoaconv.py song.mp3 -o romfs/song.qoa
    py sdk/qoaconv.py boss.ogg --loop-start 12.5  # an intro, then loops from 12.5 s
    py sdk/qoaconv.py voice.wav --mono --rate 22050

QOA ("Quite OK Audio", https://qoaformat.org) keeps 20 samples in 8 bytes, a
fifth of 16-bit PCM, and decodes with a few integer operations a sample, which
the console's ARM9 can do as a song plays (sdk/runtime/app_music.c). A
3-minute stereo song at the console's own rate is about 4.7 MB.

Reads WAV files itself (8, 16, 24 or 32-bit, or float). Anything else (MP3,
OGG, FLAC, M4A...) goes through ffmpeg, which must be on the PATH. Songs over
32,728 Hz, the rate the 3DS's sound hardware mixes at, are brought down to it
(with ffmpeg if it is there, else here); more than two channels become
stereo.

--loop-start (and --loop-end) store where music_play() loops, in a 12-byte
trailer after the frames: the start and end sample, big-endian, then "AULP".
Players that stop at the header's sample count ignore it.

With numpy (py -m pip install numpy) a song converts in seconds: QOA keeps
the predictor's state at the top of each frame, so every frame is encoded at
once, three times over, each pass starting every frame from where the pass
before ended the frame before it (within a quarter of a decibel of the
reference encoder). Without numpy each sample is done in turn, as
the reference encoder does, which takes minutes for a song.
"""
from __future__ import annotations

import argparse
import array
import math
import shutil
import struct
import subprocess
import sys
import time
from pathlib import Path

__version__ = "1.0"

try:
    import numpy as np
except ImportError:  # works without it, slowly
    np = None

# The reference tables (qoa.h, MIT, Dominic Szablewski).
SLICE_LEN = 20
SLICES_PER_FRAME = 256
FRAME_LEN = SLICE_LEN * SLICES_PER_FRAME
QUANT_TAB = (7, 7, 7, 5, 5, 3, 3, 1, 0, 0, 2, 2, 4, 4, 6, 6, 6)
RECIPROCAL_TAB = (65536, 9363, 3121, 1457, 781, 475, 311, 216, 156, 117, 90, 71,
                  57, 47, 39, 32)
SCALEFACTOR_TAB = (1, 7, 21, 45, 84, 138, 211, 304, 421, 562, 731, 928, 1157,
                   1419, 1715, 2048)
_DQT = (0.75, -0.75, 2.5, -2.5, 4.5, -4.5, 7.0, -7.0)


def _round_away(x: float) -> int:
    return int(math.floor(abs(x) + 0.5)) * (1 if x >= 0 else -1)


DEQUANT_TAB = tuple(tuple(_round_away(sf * d) for d in _DQT) for sf in SCALEFACTOR_TAB)
LOOP_MAGIC = b"AULP"
CONSOLE_RATE = 32728  # what the 3DS's CSND mixes at: no resampling there
WEIGHTS_START = (0, 0, -(1 << 13), 1 << 14)  # the reference encoder's


class ConvError(Exception):
    pass


def frame_size(channels: int, slices: int) -> int:
    return 8 + 16 * channels + 8 * slices * channels


def wrap32(v: int) -> int:
    return ((v + 0x80000000) & 0xFFFFFFFF) - 0x80000000


def clamp16(v: int) -> int:
    return -32768 if v < -32768 else 32767 if v > 32767 else v


# ---- Reading ---------------------------------------------------------------

def read_wav(data: bytes):
    """(rate, channels, int16 samples interleaved) from a RIFF WAVE file."""
    if len(data) < 12 or data[:4] != b"RIFF" or data[8:12] != b"WAVE":
        raise ConvError("not a WAV file")
    pos, fmt, pcm = 12, None, None
    while pos + 8 <= len(data):
        cid, size = data[pos:pos + 4], struct.unpack_from("<I", data, pos + 4)[0]
        body = data[pos + 8:pos + 8 + size]
        if cid == b"fmt ":
            fmt = body
        elif cid == b"data":
            pcm = body  # a size of 0xFFFFFFFF (from a pipe) takes the rest
            break
        pos += 8 + size + (size & 1)
    if fmt is None or pcm is None:
        raise ConvError("the WAV file has no fmt or data chunk")
    tag, channels, rate = struct.unpack_from("<HHI", fmt, 0)
    bits = struct.unpack_from("<H", fmt, 14)[0]
    if tag == 0xFFFE and len(fmt) >= 26:
        tag = struct.unpack_from("<H", fmt, 24)[0]
    if channels < 1 or rate < 1:
        raise ConvError("the WAV file has no channels or no rate")
    width = bits // 8
    n = len(pcm) // (width * channels) * channels
    pcm = pcm[:n * width]
    if tag == 1 and bits == 16:
        out = array.array("h")
        out.frombytes(pcm)
        if sys.byteorder == "big":
            out.byteswap()
    elif tag == 1 and bits == 8:
        out = array.array("h", ((b - 128) << 8 for b in pcm))
    elif tag == 1 and bits in (24, 32):
        out = array.array("h", (int.from_bytes(pcm[i + width - 2:i + width], "little", signed=True)
                                for i in range(0, len(pcm), width)))
    elif tag == 3 and bits in (32, 64):
        f = "<%d%s" % (n, "f" if bits == 32 else "d")
        out = array.array("h", (clamp16(int(round(v * 32767.0))) for v in struct.unpack(f, pcm)))
    else:
        raise ConvError(f"WAV format {tag} at {bits} bits is not supported: try ffmpeg")
    return rate, channels, out


def ffmpeg_decode(path: Path, rate: int | None, mono: bool):
    exe = shutil.which("ffmpeg")
    if not exe:
        raise ConvError(f"{path.name}: only WAV files are read without ffmpeg "
                        "(https://ffmpeg.org; put ffmpeg on the PATH)")
    if rate is None:
        rate = CONSOLE_RATE
        probe = shutil.which("ffprobe")
        if probe:
            r = subprocess.run([probe, "-v", "error", "-select_streams", "a:0",
                                "-show_entries", "stream=sample_rate", "-of", "csv=p=0",
                                str(path)], capture_output=True, text=True)
            try:
                rate = min(int(r.stdout.strip().splitlines()[0]), CONSOLE_RATE)
            except (ValueError, IndexError):
                pass
    layouts = "mono" if mono else "mono|stereo"
    cmd = [exe, "-nostdin", "-v", "error", "-i", str(path), "-vn",
           "-af", f"aformat=sample_fmts=s16:channel_layouts={layouts}",
           "-ar", str(rate), "-f", "wav", "-"]
    r = subprocess.run(cmd, capture_output=True)
    if r.returncode or not r.stdout:
        raise ConvError(f"ffmpeg could not read {path.name}: "
                        f"{r.stderr.decode(errors='replace').strip()}")
    return read_wav(r.stdout)


def to_channels(samples, channels: int, mono: bool):
    """Interleaved samples, mono or stereo."""
    want = 1 if mono or channels == 1 else 2
    if channels == want:
        return samples, want
    n = len(samples) // channels
    if want == 1:
        return array.array("h", (clamp16(sum(samples[i * channels:(i + 1) * channels]) // channels)
                                 for i in range(n))), 1
    out = array.array("h", bytes(4 * n))  # the first two of several channels
    for i in range(n):
        out[2 * i] = samples[i * channels]
        out[2 * i + 1] = samples[i * channels + 1]
    return out, 2


def resample(samples, channels: int, src: int, dst: int):
    """Here, when ffmpeg did not: by FFT with numpy, else linearly."""
    n = len(samples) // channels
    m = max(1, int(round(n * dst / src)))
    if np is not None:
        x = np.asarray(samples, dtype=np.float64).reshape(n, channels)
        f = np.fft.rfft(x, axis=0)
        keep = m // 2 + 1
        g = np.zeros((keep, channels), dtype=complex)
        k = min(keep, f.shape[0])
        g[:k] = f[:k]
        y = np.fft.irfft(g, n=m, axis=0) * (m / n)
        return array.array("h", np.clip(np.round(y), -32768, 32767).astype(np.int16).ravel().tobytes())
    out = array.array("h", bytes(2 * m * channels))
    for j in range(m):
        t = j * (n - 1) / max(1, m - 1)
        i = int(t)
        a = t - i
        i2 = min(i + 1, n - 1)
        for c in range(channels):
            out[j * channels + c] = clamp16(int(round(
                samples[i * channels + c] * (1 - a) + samples[i2 * channels + c] * a)))
    return out


# ---- Encoding, one sample at a time (the reference's way) --------------------

def encode_frame_scalar(frame, channels: int, lms):
    """One frame: `frame` interleaved samples, `lms` [history, weights] per
    channel, which it moves on. As qoa.h's qoa_encode_frame()."""
    flen = len(frame) // channels
    slices = (flen + SLICE_LEN - 1) // SLICE_LEN
    out = bytearray(struct.pack(">Q", (channels << 56) | (RATE[0] << 32) |
                                (flen << 16) | frame_size(channels, slices)))
    for c in range(channels):
        # The header holds 16-bit weights; going on from anything else would
        # leave the decoder behind.
        lms[c][1] = [max(-32768, min(32767, v)) for v in lms[c][1]]
        h, w = lms[c]
        out += struct.pack(">4h4h", *h, *w)
    prev_sf = [0] * channels
    for start in range(0, flen, SLICE_LEN):
        slice_len = min(SLICE_LEN, flen - start)
        for c in range(channels):
            best_rank, best = None, None
            for sfi in range(16):
                sf = (sfi + prev_sf[c]) & 15
                h, w = list(lms[c][0]), list(lms[c][1])
                code, rank = sf, 0
                recip, deq = RECIPROCAL_TAB[sf], DEQUANT_TAB[sf]
                for i in range(start, start + slice_len):
                    s = frame[i * channels + c]
                    pred = wrap32(w[0] * h[0] + w[1] * h[1] + w[2] * h[2] + w[3] * h[3]) >> 13
                    r = s - pred
                    n = (r * recip + 32768) >> 16
                    n += (r > 0) - (r < 0) - ((n > 0) - (n < 0))
                    q = QUANT_TAB[(-8 if n < -8 else 8 if n > 8 else n) + 8]
                    d = deq[q]
                    rec = clamp16(pred + d)
                    pen = ((w[0] * w[0] + w[1] * w[1] + w[2] * w[2] + w[3] * w[3]) >> 18) - 0x8FF
                    if pen < 0:
                        pen = 0
                    e = s - rec
                    rank += e * e + pen * pen
                    if best_rank is not None and rank > best_rank:
                        break
                    delta = d >> 4
                    w = [w[k] - delta if h[k] < 0 else w[k] + delta for k in range(4)]
                    h = [h[1], h[2], h[3], rec]
                    code = (code << 3) | q
                else:
                    if best_rank is None or rank < best_rank:
                        best_rank, best = rank, (code, h, w, sf)
            code, h, w, sf = best
            prev_sf[c] = sf
            lms[c] = [h, w]
            out += struct.pack(">Q", code << ((SLICE_LEN - slice_len) * 3))
    return bytes(out)


RATE = [0]  # the rate the frame headers carry


def start_state(samples, channels, frame_index):
    """A frame's starting state from the original samples before it."""
    lms = []
    for c in range(channels):
        h = []
        for k in range(4, 0, -1):
            i = frame_index * FRAME_LEN - k
            h.append(samples[i * channels + c] if i >= 0 else 0)
        lms.append([h, list(WEIGHTS_START)])
    return lms


def encode_scalar(samples, channels: int, progress) -> list:
    n = len(samples) // channels
    lms = start_state(samples, channels, 0)
    frames = []
    for f, start in enumerate(range(0, n, FRAME_LEN)):
        end = min(n, start + FRAME_LEN)
        frames.append(encode_frame_scalar(samples[start * channels:end * channels], channels, lms))
        progress(end, n)
    return frames


# ---- Encoding, every frame at once (numpy) ------------------------------------

def _np_pass(x, h, w):
    """Every lane (a frame of one channel) through its 256 slices, each slice
    tried with all 16 scale factors side by side. x: lanes x 5120 int32;
    h, w: lanes x 4 start states. Returns (codes, h, w) at the frames' ends."""
    lanes = x.shape[0]
    i32 = np.int32
    sfc = np.arange(16, dtype=i32)[None, :]
    recip = np.array(RECIPROCAL_TAB, dtype=np.int64)[None, :]
    deq_flat = np.array(DEQUANT_TAB, dtype=i32).ravel()
    quant = np.array(QUANT_TAB, dtype=i32)
    sf8 = sfc * 8
    codes = np.zeros((lanes, SLICES_PER_FRAME), dtype=np.uint64)
    hb = [h[:, k].astype(i32) for k in range(4)]
    wb = [w[:, k].astype(i32) for k in range(4)]
    rows = np.arange(lanes)
    shifts = np.array([57 - 3 * i for i in range(SLICE_LEN)], dtype=np.uint64)
    for s in range(SLICES_PER_FRAME):
        h0, h1, h2, h3 = (np.repeat(v[:, None], 16, axis=1) for v in hb)
        w0, w1, w2, w3 = (np.repeat(v[:, None], 16, axis=1) for v in wb)
        rank = np.zeros((lanes, 16), dtype=np.int64)
        qs = np.empty((lanes, 16, SLICE_LEN), dtype=np.uint64)
        for i in range(SLICE_LEN):
            smp = x[:, s * SLICE_LEN + i][:, None]
            with np.errstate(over="ignore"):
                pred = (w0 * h0 + w1 * h1 + w2 * h2 + w3 * h3) >> 13  # wraps as C's int
            r = (smp - pred).astype(np.int64)
            n = (r * recip + 32768) >> 16
            n += np.sign(r) - np.sign(n)
            q = quant[np.clip(n, -8, 8) + 8]
            d = deq_flat[sf8 + q]
            rec = np.clip(pred + d, -32768, 32767).astype(i32)
            w0l, w1l, w2l, w3l = (v.astype(np.int64) for v in (w0, w1, w2, w3))
            pen = np.maximum(((w0l * w0l + w1l * w1l + w2l * w2l + w3l * w3l) >> 18) - 0x8FF, 0)
            e = (smp - rec).astype(np.int64)
            rank += e * e + pen * pen
            delta = d >> 4
            w0 = w0 + delta * ((h0 >> 31) * 2 + 1)
            w1 = w1 + delta * ((h1 >> 31) * 2 + 1)
            w2 = w2 + delta * ((h2 >> 31) * 2 + 1)
            w3 = w3 + delta * ((h3 >> 31) * 2 + 1)
            h0, h1, h2, h3 = h1, h2, h3, rec
            qs[:, :, i] = q
        best = np.argmin(rank, axis=1)
        hb = [v[rows, best] for v in (h0, h1, h2, h3)]
        wb = [v[rows, best] for v in (w0, w1, w2, w3)]
        bits = (qs[rows, best, :] << shifts[None, :]).sum(axis=1, dtype=np.uint64)
        codes[:, s] = (best.astype(np.uint64) << np.uint64(60)) | bits
    return codes, np.stack(hb, 1), np.stack(wb, 1)


def encode_numpy(samples, channels: int, progress, passes: int = 3) -> list:
    n = len(samples) // channels
    full = n // FRAME_LEN
    x_all = np.frombuffer(samples.tobytes(), dtype=np.int16).reshape(n, channels)
    frames = []
    if full:
        x = x_all[:full * FRAME_LEN].reshape(full, FRAME_LEN, channels)
        x = x.transpose(0, 2, 1).reshape(full * channels, FRAME_LEN).astype(np.int32)
        # Pass 1: each frame from the original samples before it and the
        # reference's starting weights.
        h = np.zeros((full * channels, 4), dtype=np.int32)
        for k in range(4):
            idx = np.arange(full) * FRAME_LEN - (4 - k)
            ok = idx >= 0
            vals = np.zeros((full, channels), dtype=np.int32)
            vals[ok] = x_all[idx[ok]]
            h[:, k] = vals.reshape(-1)
        w = np.tile(np.array(WEIGHTS_START, dtype=np.int32), (full * channels, 1))
        for p in range(passes):
            codes, h_end, w_end = _np_pass(x, h, w)
            progress(p + 1, passes)
            if p + 1 < passes:
                # The next pass: each frame starts where this one left the
                # frame before it.
                h = np.roll(h_end.reshape(full, channels, 4), 1, axis=0).reshape(-1, 4)
                w = np.roll(w_end.reshape(full, channels, 4), 1, axis=0).reshape(-1, 4)
                h[:channels] = 0
                w[:channels] = WEIGHTS_START
                w = np.clip(w, -32768, 32767)
        hs = h.reshape(full, channels, 4)
        ws = w.reshape(full, channels, 4)
        cs = codes.reshape(full, channels, SLICES_PER_FRAME)
        head = (channels << 56) | (RATE[0] << 32) | (FRAME_LEN << 16) | \
            frame_size(channels, SLICES_PER_FRAME)
        for f in range(full):
            b = bytearray(struct.pack(">Q", head))
            for c in range(channels):
                b += struct.pack(">4h4h", *hs[f, c].tolist(), *ws[f, c].tolist())
            b += cs[f].T.astype(">u8").tobytes()  # slice-major, channels interleaved
            frames.append(bytes(b))
        lms = [[h_end.reshape(full, channels, 4)[-1, c].tolist(),
                np.clip(w_end.reshape(full, channels, 4)[-1, c], -32768, 32767).tolist()]
               for c in range(channels)]
    else:
        lms = start_state(samples, channels, 0)
    if n > full * FRAME_LEN:  # the short last frame, the reference's way
        frames.append(encode_frame_scalar(samples[full * FRAME_LEN * channels:], channels, lms))
    return frames


# ---- Decoding (for the report and the tests) ----------------------------------

def decode(data: bytes):
    """(rate, channels, samples interleaved as int16, loop) from .qoa bytes."""
    if len(data) < 16 or data[:4] != b"qoaf":
        raise ConvError("not a QOA file")
    total = struct.unpack_from(">I", data, 4)[0]
    head = struct.unpack_from(">Q", data, 8)[0]
    channels, rate = head >> 56, (head >> 32) & 0xFFFFFF
    out = array.array("h", bytes(2 * total * channels))
    pos, done = 8, 0
    while done < total:
        head = struct.unpack_from(">Q", data, pos)[0]
        flen, fsize = (head >> 16) & 0xFFFF, head & 0xFFFF
        p = pos + 8
        lms = []
        for c in range(channels):
            v = struct.unpack_from(">4h4h", data, p)
            lms.append([list(v[:4]), list(v[4:])])
            p += 16
        for start in range(0, flen, SLICE_LEN):
            for c in range(channels):
                code = struct.unpack_from(">Q", data, p)[0]
                p += 8
                deq = DEQUANT_TAB[code >> 60]
                h, w = lms[c]
                for i in range(start, min(flen, start + SLICE_LEN)):
                    q = (code >> 57) & 7
                    code = (code << 3) & 0xFFFFFFFFFFFFFFFF
                    pred = wrap32(w[0] * h[0] + w[1] * h[1] + w[2] * h[2] + w[3] * h[3]) >> 13
                    d = deq[q]
                    s = clamp16(pred + d)
                    delta = d >> 4
                    for k in range(4):
                        w[k] += -delta if h[k] < 0 else delta
                    h[0], h[1], h[2], h[3] = h[1], h[2], h[3], s
                    out[(done + i) * channels + c] = s
        done += flen
        pos += fsize
    loop = None
    if len(data) - pos == 12 and data[-4:] == LOOP_MAGIC:
        loop = struct.unpack_from(">II", data, pos)
    return rate, channels, out, loop


def decode_samples(data: bytes):
    """The samples alone, interleaved: every full frame at once with numpy."""
    if np is None or len(data) < 16:
        return decode(data)[2]
    total = struct.unpack_from(">I", data, 4)[0]
    channels = struct.unpack_from(">Q", data, 8)[0] >> 56
    fsize = frame_size(channels, SLICES_PER_FRAME)
    full = total // FRAME_LEN
    out = np.zeros((total, channels), dtype=np.int16)
    if full:
        raw = np.frombuffer(data, dtype=np.uint8, count=full * fsize, offset=8).reshape(full, fsize)
        st = raw[:, 8:8 + 16 * channels].copy().view(">i2").astype(np.int32).reshape(full * channels, 8)
        h = [st[:, k] for k in range(4)]
        w = [st[:, 4 + k] for k in range(4)]
        codes = raw[:, 8 + 16 * channels:].copy().view(">u8").reshape(full, SLICES_PER_FRAME, channels)
        codes = codes.transpose(0, 2, 1).reshape(full * channels, SLICES_PER_FRAME)
        deq = np.array(DEQUANT_TAB, dtype=np.int32)
        y = np.empty((full * channels, FRAME_LEN), dtype=np.int16)
        for s in range(SLICES_PER_FRAME):
            code = codes[:, s]
            sf = (code >> np.uint64(60)).astype(np.intp)
            for i in range(SLICE_LEN):
                q = ((code >> np.uint64(57 - 3 * i)) & np.uint64(7)).astype(np.intp)
                with np.errstate(over="ignore"):
                    pred = (w[0] * h[0] + w[1] * h[1] + w[2] * h[2] + w[3] * h[3]) >> 13
                d = deq[sf, q]
                smp = np.clip(pred + d, -32768, 32767).astype(np.int32)
                delta = d >> 4
                w = [w[k] + delta * ((h[k] >> 31) * 2 + 1) for k in range(4)]
                h = [h[1], h[2], h[3], smp]
                y[:, s * SLICE_LEN + i] = smp
        out[:full * FRAME_LEN] = y.reshape(full, channels, FRAME_LEN).transpose(0, 2, 1).reshape(-1, channels)
    if total > full * FRAME_LEN:  # the short last frame
        tail = decode(struct.pack(">4sI", b"qoaf", total - full * FRAME_LEN) + data[8 + full * fsize:])
        out[full * FRAME_LEN:] = np.frombuffer(tail[2].tobytes(), dtype=np.int16).reshape(-1, channels)[
            :total - full * FRAME_LEN]
    return array.array("h", out.ravel().tobytes())


def snr(a, b) -> float:
    if np is not None:
        x = np.frombuffer(a.tobytes(), dtype=np.int16).astype(np.float64)
        y = np.frombuffer(b.tobytes(), dtype=np.int16).astype(np.float64)
        sig, err = float(np.sum(x * x)), float(np.sum((x - y) ** 2))
    else:
        sig = float(sum(v * v for v in a))
        err = float(sum((u - v) ** 2 for u, v in zip(a, b)))
    return 99.0 if err == 0 else 10 * math.log10(max(sig, 1.0) / err)


# ---- The file -----------------------------------------------------------------

def encode(samples, channels: int, rate: int, loop=None, fast=False, progress=None) -> bytes:
    n = len(samples) // channels
    if n == 0:
        raise ConvError("the song is empty")
    if n > 0xFFFFFFFF:
        raise ConvError("the song is too long for QOA")
    progress = progress or (lambda done, total: None)
    RATE[0] = rate
    if np is not None:
        frames = encode_numpy(samples, channels, progress, 1 if fast else 3)
    else:
        frames = encode_scalar(samples, channels, progress)
    out = struct.pack(">4sI", b"qoaf", n) + b"".join(frames)
    if loop is not None:
        start, end = loop
        out += struct.pack(">II", start, end) + LOOP_MAGIC
    return out


def convert(src: Path, out: Path | None, rate: int | None, mono: bool, loop_start, loop_end,
            fast: bool, quiet: bool) -> Path:
    out = out or src.with_suffix(".qoa")
    t0 = time.time()
    data = src.read_bytes()
    if data[:4] == b"RIFF" and data[8:12] == b"WAVE":
        sr, ch, smp = read_wav(data)
        target = rate or min(sr, CONSOLE_RATE)
        if target != sr and shutil.which("ffmpeg"):
            sr, ch, smp = ffmpeg_decode(src, target, mono)
    else:
        sr, ch, smp = ffmpeg_decode(src, rate, mono)
        target = rate or sr
    smp, ch = to_channels(smp, ch, mono)
    if target != sr:
        smp = resample(smp, ch, sr, target)
        sr = target
    n = len(smp) // ch
    loop = None
    if loop_start is not None or loop_end is not None:
        a = int(round((loop_start or 0.0) * sr))
        b = int(round(loop_end * sr)) if loop_end else 0
        if not 0 <= a < n or (b and not a < b <= n):
            raise ConvError(f"the loop is outside the song ({n / sr:.2f} s)")
        loop = (a, b)

    def progress(done, total):
        if not quiet and sys.stdout.isatty():
            print(f"\r  {src.name}: {100 * done // total}%", end="", flush=True)

    q = encode(smp, ch, sr, loop, fast, progress)
    if not quiet and sys.stdout.isatty():
        print("\r", end="")
    out.write_bytes(q)
    if not quiet:
        what = f"{n / sr:.1f} s, {'stereo' if ch == 2 else 'mono'}, {sr} Hz"
        note = ""
        if np is not None:
            note = f", {snr(smp, decode_samples(q)):.1f} dB SNR"
        if loop:
            note += f", loops from {loop[0] / sr:.2f} s"
        print(f"{src} -> {out}: {what}, {len(q) / 1048576:.2f} MB "
              f"({2 * n * ch / len(q):.1f}:1){note}, {time.time() - t0:.1f} s")
    return out


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(prog="qoaconv", description=__doc__.split("\n\n")[0])
    ap.add_argument("inputs", nargs="+", help="songs: WAV, or anything ffmpeg reads")
    ap.add_argument("-o", "--output", help="output file (one input only)")
    ap.add_argument("--rate", type=int, help=f"sample rate (default: the song's, at most {CONSOLE_RATE})")
    ap.add_argument("--mono", action="store_true", help="one channel: half the size")
    ap.add_argument("--loop-start", type=float, metavar="SECONDS", help="where looping goes back to")
    ap.add_argument("--loop-end", type=float, metavar="SECONDS", help="where it loops (default: the end)")
    ap.add_argument("--fast", action="store_true", help="one numpy pass instead of three: quicker, about 1.5 dB worse")
    ap.add_argument("-q", "--quiet", action="store_true")
    ap.add_argument("--version", action="version", version=__version__)
    a = ap.parse_args(argv)
    if a.output and len(a.inputs) > 1:
        ap.error("-o takes one input")
    if a.rate is not None and not 1000 <= a.rate <= 48000:
        ap.error("--rate is 1000 to 48000")
    if np is None and not a.quiet:
        print("numpy is not installed: this will be slow (py -m pip install numpy)")
    ok = True
    for f in a.inputs:
        try:
            convert(Path(f), Path(a.output) if a.output else None, a.rate, a.mono,
                    a.loop_start, a.loop_end, a.fast, a.quiet)
        except (ConvError, OSError) as e:
            print(f"{f}: {e}", file=sys.stderr)
            ok = False
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
