#!/usr/bin/env python3
"""
make_demo.py — синтетический «клубный» луп для проверки эффекта, когда под рукой нет трека.

Не музыка, а тест-сигнал с типичным содержимым танцевального трека:
бочка + бас + бочка-хэты + пэд + клэп. Именно на нём слышно, что делает стена:
хэты и клэп умирают, бочка и бас остаются.

    python make_demo.py demo_loop.wav
"""
from __future__ import annotations

import sys
from pathlib import Path

import numpy as np
import soundfile as sf

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")

SR = 48000
BPM = 124.0
BARS = 8
BEATS_PER_BAR = 4


def env(n: int, attack: float, decay: float) -> np.ndarray:
    t = np.arange(n) / SR
    a = np.clip(t / max(attack, 1e-4), 0, 1)
    return a * np.exp(-t / max(decay, 1e-4))


def kick() -> np.ndarray:
    n = int(0.45 * SR)
    t = np.arange(n) / SR
    freq = 118 * np.exp(-t * 32) + 44
    phase = 2 * np.pi * np.cumsum(freq) / SR
    body = np.sin(phase) * env(n, 0.002, 0.16)
    click = np.random.default_rng(1).standard_normal(n) * env(n, 0.0005, 0.008) * 0.25
    return (body + click) * 0.9


def hat(open_hat: bool = False) -> np.ndarray:
    n = int((0.12 if open_hat else 0.045) * SR)
    rng = np.random.default_rng(2 if not open_hat else 3)
    noise = rng.standard_normal(n)
    # грубый хайпасс: разность соседних сэмплов
    noise = np.diff(np.concatenate([[0], noise]))
    return noise * env(n, 0.0005, 0.03 if not open_hat else 0.09) * 0.35


def clap() -> np.ndarray:
    n = int(0.18 * SR)
    rng = np.random.default_rng(4)
    noise = rng.standard_normal(n)
    noise = np.convolve(noise, np.ones(3) / 3, mode="same")
    return noise * env(n, 0.001, 0.05) * 0.55


def bass_note(freq: float, dur: float) -> np.ndarray:
    n = int(dur * SR)
    t = np.arange(n) / SR
    saw = 2 * ((t * freq) % 1.0) - 1
    # мягкий срез верха, чтобы это был бас, а не пила
    from scipy import signal
    sos = signal.butter(2, 240, btype="lowpass", fs=SR, output="sos")
    return signal.sosfilt(sos, saw) * env(n, 0.005, dur * 0.9) * 0.5


def pad(freqs: list[float], dur: float) -> np.ndarray:
    n = int(dur * SR)
    t = np.arange(n) / SR
    x = np.zeros(n)
    for f in freqs:
        for det in (-0.6, 0.0, 0.6):
            x += 2 * (((t * (f + det)) % 1.0) - 0.5)
    x /= max(len(freqs) * 3, 1)
    from scipy import signal
    sos = signal.butter(2, 2200, btype="lowpass", fs=SR, output="sos")
    x = signal.sosfilt(sos, x)
    return x * np.minimum(env(n, 0.08, dur * 1.6), 1.0) * 0.35


def main(out: Path) -> int:
    beat = 60.0 / BPM
    bar_len = beat * BEATS_PER_BAR
    total = int(bar_len * BARS * SR) + SR
    mix = np.zeros((total, 2))
    rng = np.random.default_rng(10)

    # аккордовая последовательность: Am - F - C - G (A minor)
    chords = [
        [220.00, 261.63, 329.63],   # A C E
        [174.61, 220.00, 261.63],   # F A C
        [261.63, 329.63, 392.00],   # C E G
        [196.00, 246.94, 293.66],   # G B D
    ]
    roots = [55.0, 43.65, 65.41, 49.0]

    k = kick()
    h = hat()
    ho = hat(True)
    cl = clap()

    def place(buf: np.ndarray, sample: np.ndarray, pos: int, gain: float = 1.0,
              pan: float = 0.0) -> None:
        n = min(len(sample), len(buf) - pos)
        if n <= 0:
            return
        l = np.sqrt(0.5 * (1 - pan))
        r = np.sqrt(0.5 * (1 + pan))
        buf[pos:pos + n, 0] += sample[:n] * gain * l
        buf[pos:pos + n, 1] += sample[:n] * gain * r

    for bar in range(BARS):
        bar_pos = int(bar * bar_len * SR)
        chord = chords[bar % len(chords)]
        root = roots[bar % len(roots)]

        p = pad(chord, bar_len)
        place(mix, p, bar_pos, 0.9, 0.0)

        for b in range(BEATS_PER_BAR):
            pos = bar_pos + int(b * beat * SR)
            place(mix, k, pos, 0.95)
            if b % 2 == 1:
                place(mix, cl, pos, 0.7, 0.1)
            # бас на каждые пол-бита
            for half in range(2):
                bp = pos + int(half * beat / 2 * SR)
                place(mix, bass_note(root * 2, beat * 0.42), bp, 0.9)
            # хэты 8-е с акцентом на слабой доле
            for e in range(2):
                hp = pos + int((e * 0.5 + 0.25 * (e == 0)) * beat * SR)
                place(mix, ho if (b == 3 and e == 1) else h, hp, 0.5, 0.25 * (1 if e else -1))

        # лёгкий "свелл" на последнем такте
        if bar == BARS - 1:
            place(mix, h, bar_pos + int(bar_len * SR) - len(h), 0.7, 0.3)

    # мягкий лимитер и нормализация
    mix = np.tanh(mix * 1.2) / 1.2
    mix *= 0.89 / max(np.max(np.abs(mix)), 1e-9)
    out.parent.mkdir(parents=True, exist_ok=True)
    sf.write(str(out), mix, SR, subtype="PCM_24")
    print(f"готово: {out}  ({total / SR:.1f} с, {BPM:.0f} BPM)")
    return 0


if __name__ == "__main__":
    target = Path(sys.argv[1]) if len(sys.argv) > 1 else Path("demo_loop.wav")
    raise SystemExit(main(target))
