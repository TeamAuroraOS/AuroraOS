"""Writes the Music example's two songs into romfs/ as .qoa files (they are
already there; run this only to change them). Both are made here from
nothing: square, triangle and sine waves and noise, so they are the SDK's
own, free to use.

    py sdk/examples/music/make_music.py

blip.wav: a short sound effect (WAV, for snd_load()).

comet.qoa: upbeat, 128 BPM; four bars of intro, then eight that loop (the
loop start is stored in the file, so music_play() goes back to bar five).
orbit.qoa: calm, 84 BPM; twelve bars that loop whole.

Needs numpy (py -m pip install numpy). Each song goes through
sdk/qoaconv.py's encoder, as any song would.
"""
import sys
from pathlib import Path

try:
    import numpy as np
except ImportError:
    sys.exit("make_music.py needs numpy: py -m pip install numpy")

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[1]))
import qoaconv  # noqa: E402

RATE = qoaconv.CONSOLE_RATE
NOTES = {"C": 0, "C#": 1, "D": 2, "D#": 3, "E": 4, "F": 5, "F#": 6, "G": 7,
         "G#": 8, "A": 9, "A#": 10, "B": 11}


def hz(name: str) -> float:
    """'A4' -> 440.0."""
    n, octave = name[:-1], int(name[-1])
    return 440.0 * 2 ** ((NOTES[n] + 12 * (octave - 4) - 9) / 12)


class Mix:
    def __init__(self, seconds: float):
        self.l = np.zeros(int(seconds * RATE) + RATE)
        self.r = np.zeros_like(self.l)

    def add(self, at: float, wave, pan: float = 0.0, gain: float = 1.0):
        i = int(at * RATE)
        n = min(len(wave), len(self.l) - i)
        if n <= 0:
            return
        self.l[i:i + n] += wave[:n] * gain * (1 - max(0.0, pan))
        self.r[i:i + n] += wave[:n] * gain * (1 + min(0.0, pan))

    def render(self, seconds: float):
        n = int(seconds * RATE)
        x = np.stack([self.l[:n], self.r[:n]], 1)
        x = x / max(1e-9, float(np.max(np.abs(x)))) * 0.89
        return (x * 32767).astype(np.int16)


def env(n: int, attack: float, decay: float, sustain: float = 0.0):
    t = np.arange(n) / RATE
    e = np.minimum(1.0, t / max(attack, 1e-4))
    return e * (sustain + (1 - sustain) * np.exp(-t / max(decay, 1e-4)))


def square(f: float, secs: float, duty: float = 0.5):
    t = np.arange(int(secs * RATE)) / RATE
    return np.where((t * f) % 1.0 < duty, 1.0, -1.0)


def triangle(f: float, secs: float):
    t = np.arange(int(secs * RATE)) / RATE
    return 4 * np.abs((t * f) % 1.0 - 0.5) - 1


def sine(f: float, secs: float, detune: float = 0.0):
    t = np.arange(int(secs * RATE)) / RATE
    return np.sin(2 * np.pi * f * t) + (np.sin(2 * np.pi * f * (1 + detune) * t) if detune else 0)


_rng = np.random.default_rng(7)


def noise(secs: float):
    return _rng.uniform(-1, 1, int(secs * RATE))


# ---- comet: A minor, 128 BPM ------------------------------------------------

def comet():
    beat = 60 / 128
    bar = 4 * beat
    bars_intro, bars_loop = 4, 8
    total = (bars_intro + bars_loop) * bar
    m = Mix(total + 2)
    chords = [("A2", ["A3", "C4", "E4"]), ("F2", ["F3", "A3", "C4"]),
              ("C3", ["C4", "E4", "G4"]), ("G2", ["G3", "B3", "D4"])]
    lead = ["E5", "-", "C5", "D5", "E5", "-", "G5", "E5",
            "F5", "-", "E5", "C5", "A4", "-", "-", "-",
            "G4", "-", "C5", "E5", "G5", "-", "F5", "E5",
            "D5", "-", "B4", "G4", "B4", "C5", "D5", "-"]
    for b in range(bars_intro + bars_loop):
        t0 = b * bar
        root, triad = chords[b % 4]
        # bass: eighths on the root, an octave jump on the off beats
        for k in range(8):
            f = hz(root) * (2 if k % 2 else 1)
            n = triangle(f, beat / 2) * env(int(beat / 2 * RATE), 0.004, 0.12, 0.5)
            m.add(t0 + k * beat / 2, n, 0.0, 0.55)
        # drums
        for k in range(4):
            d = 0.25
            tt = np.arange(int(d * RATE)) / RATE
            if k in (0, 2):
                kick = np.sin(2 * np.pi * (50 * tt + 6 * (1 - np.exp(-tt * 35)))) * np.exp(-tt * 14)
                m.add(t0 + k * beat, kick, 0.0, 0.7)
            else:
                m.add(t0 + k * beat, noise(0.18) * env(int(0.18 * RATE), 0.001, 0.06), 0.1, 0.35)
        for k in range(8):
            m.add(t0 + k * beat / 2, noise(0.04) * env(int(0.04 * RATE), 0.0005, 0.012), -0.3, 0.12)
        if b < bars_intro:
            # the intro: the chord as soft stabs, coming in
            for k in (0, 1.5, 2.5):
                for i, note in enumerate(triad):
                    s = square(hz(note), beat * 0.4, 0.25) * env(int(beat * 0.4 * RATE), 0.003, 0.09)
                    m.add(t0 + k * beat, s, -0.4 + 0.4 * i, 0.07 * (b + 1) / bars_intro)
            continue
        # the loop: chords held, and the lead over them
        for i, note in enumerate(triad):
            s = square(hz(note), bar, 0.25) * env(int(bar * RATE), 0.01, 0.6, 0.35)
            m.add(t0, s, -0.5 + 0.5 * i, 0.05)
        phrase = lead[((b - bars_intro) % 4) * 8:((b - bars_intro) % 4) * 8 + 8]
        for k, note in enumerate(phrase):
            if note == "-":
                continue
            held = 1  # eighths, through the rests after it
            while k + held < 8 and phrase[k + held] == "-" and held < 4:
                held += 1
            length = held * beat / 2
            f = hz(note)
            t = np.arange(int(length * RATE)) / RATE
            vib = np.sin(2 * np.pi * 6 * t) * 0.004 * np.minimum(1, t / 0.15)
            s = np.where((np.cumsum(f * (1 + vib)) / RATE) % 1 < 0.5, 1.0, -1.0)
            m.add(t0 + k * beat / 2, s * env(len(s), 0.005, 0.25, 0.6), 0.25, 0.2)
    return fold(m.render(total + 2), total, bars_intro * bar), bars_intro * bar


def fold(x, end: float, loop_start: float):
    """What rings on past the loop's end goes over the loop's start, where
    playback goes next, so the seam carries on without a click."""
    e, a = int(end * RATE), int(loop_start * RATE)
    tail = x[e:].astype(np.int32)
    head = x[:e].astype(np.int32)
    head[a:a + len(tail)] += tail
    return np.clip(head, -32768, 32767).astype(np.int16)


# ---- orbit: D major, 84 BPM ---------------------------------------------------

def orbit():
    beat = 60 / 84
    bar = 4 * beat
    bars = 12
    total = bars * bar
    m = Mix(total + 2)
    prog = [["D3", "F#3", "A3", "D4"], ["A2", "E3", "A3", "C#4"],
            ["B2", "F#3", "B3", "D4"], ["G2", "D3", "G3", "B3"]]
    for b in range(bars):
        t0 = b * bar
        chord = prog[b % 4]
        # pad: detuned sines, slow in and out, a little longer than the bar
        for i, note in enumerate(chord[1:]):
            n = int((bar + 0.6) * RATE)
            p = sine(hz(note), bar + 0.6, 0.004) * env(n, 0.6, 3.0, 0.3)
            p *= np.minimum(1, (n - np.arange(n)) / (0.6 * RATE))
            m.add(t0, p, -0.6 + 0.6 * i, 0.05)
        m.add(t0, sine(hz(chord[0]) / 2, bar) * env(int(bar * RATE), 0.05, 1.5, 0.4), 0.0, 0.22)
        # arpeggio: sixteenths up and down the chord, side to side
        order = [1, 2, 3, 2, 1, 2, 3, 2]
        for k in range(16):
            note = chord[order[k % 8]]
            f = hz(note) * 2
            d = beat / 4 * 1.5
            s = (sine(f, d) + 0.3 * sine(2 * f, d)) * env(int(d * RATE), 0.003, 0.18)
            m.add(t0 + k * beat / 4, s, -0.5 if k % 2 else 0.5, 0.09)
        # a soft shaker on the off beats
        for k in range(4):
            m.add(t0 + k * beat + beat / 2, noise(0.06) * env(int(0.06 * RATE), 0.01, 0.02), 0.2, 0.05)
    return fold(m.render(total + 2), total, 0.0), None


def save(name: str, pcm, loop_start):
    import array
    smp = array.array("h", pcm.ravel().tobytes())
    loop = (int(round(loop_start * RATE)), 0) if loop_start else None
    q = qoaconv.encode(smp, 2, RATE, loop)
    out = HERE / "romfs" / f"{name}.qoa"
    out.parent.mkdir(exist_ok=True)
    out.write_bytes(q)
    print(f"{out.name}: {len(pcm) / RATE:.1f} s, {len(q) / 1048576:.2f} MB"
          + (f", loops from {loop_start:.2f} s" if loop_start else ""))


def blip():
    """A short sound effect, to hear effects play over the music."""
    import wave
    d = 0.14
    t = np.arange(int(d * RATE)) / RATE
    f = 880 + 900 * t / d
    s = np.sin(2 * np.pi * np.cumsum(f) / RATE) * np.exp(-t * 18) * 0.8
    out = HERE / "romfs" / "blip.wav"
    with wave.open(str(out), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes((s * 32767).astype("<i2").tobytes())
    print(f"{out.name}: {d:.2f} s")


def main():
    save("comet", *comet())
    save("orbit", *orbit())
    blip()


if __name__ == "__main__":
    main()
