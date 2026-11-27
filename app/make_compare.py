#!/usr/bin/env python3
"""
make_compare.py — собирает файлы для прослушивания: A/B и «тур по пресетам».

    python make_compare.py demo/src/cole_porter.ogg
    python make_compare.py track.mp3 --start 30 --len 8
"""
from __future__ import annotations

import argparse
import sys
from pathlib import Path

import numpy as np
import soundfile as sf

sys.path.insert(0, str(Path(__file__).parent))
from render_room import PRESETS, load_audio, render, rms_normalize  # noqa: E402

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")


def seg(x: np.ndarray, fs: int, start: float, length: float) -> np.ndarray:
    a = int(start * fs)
    b = min(a + int(length * fs), len(x))
    return x[a:b].copy()


def fade(x: np.ndarray, fs: int, ms: float = 12.0) -> np.ndarray:
    n = max(int(ms * fs / 1000), 1)
    n = min(n, len(x) // 2)
    if n < 1:
        return x
    ramp = np.linspace(0.0, 1.0, n)[:, None]
    x = x.copy()
    x[:n] *= ramp
    x[-n:] *= ramp[::-1]
    return x


def silence(fs: int, sec: float, ch: int = 2) -> np.ndarray:
    return np.zeros((int(sec * fs), ch))


def main() -> int:
    p = argparse.ArgumentParser()
    p.add_argument("input", type=Path)
    p.add_argument("--start", type=float, default=12.0)
    p.add_argument("--len", type=float, default=8.0)
    p.add_argument("--preset", default="neighbor_wall")
    p.add_argument("--open", type=float, default=0.0)
    p.add_argument("--outdir", type=Path, default=Path("demo"))
    args = p.parse_args()

    x, fs = load_audio(args.input)
    if args.start * fs >= len(x):
        print("Старт за пределами файла", file=sys.stderr)
        return 2
    a = seg(x, fs, args.start, args.len)
    a = rms_normalize(a, -23.0)
    dry = fade(a, fs)

    wet = render(a.copy(), fs, dict(PRESETS[args.preset]), 1234)
    wet = rms_normalize(wet, -23.0)
    wet = fade(wet, fs)

    args.outdir.mkdir(parents=True, exist_ok=True)
    ab = np.concatenate([dry, silence(fs, 0.8), wet, silence(fs, 0.4)], axis=0)
    ab_path = args.outdir / f"ab_{args.preset}.wav"
    sf.write(str(ab_path), ab, fs, subtype="PCM_24")
    print(f"A/B: {ab_path}  (сначала ДО, потом ПОСЛЕ)")

    # тур по пресетам: один и тот же фрагмент в каждом помещении
    chunks = [silence(fs, 0.15)]
    for name in PRESETS:
        s = seg(x, fs, args.start, min(args.len, 6.0))
        y = render(s.copy(), fs, dict(PRESETS[name]), 1234)
        y = rms_normalize(fade(y, fs), -23.0)
        chunks.append(y)
        chunks.append(silence(fs, 0.5))
        print(f"  + {name}")
    tour_path = args.outdir / "preset_tour.wav"
    sf.write(str(tour_path), np.concatenate(chunks, axis=0), fs, subtype="PCM_24")
    print(f"тур: {tour_path}")

    # «дверь приоткрылась»
    s = seg(x, fs, args.start, min(args.len, 10.0))
    closed = rms_normalize(render(s.copy(), fs, dict(PRESETS[args.preset]), 1234), -23.0)
    opened_cfg = dict(PRESETS[args.preset])
    opened_cfg.update({"cutoff": opened_cfg["cutoff"] * 4.5, "width": 0.75,
                       "level_db": opened_cfg["level_db"] + 6.0,
                       "wet": max(0.55, opened_cfg["wet"] - 0.2)})
    opened = rms_normalize(render(s.copy(), fs, opened_cfg, 1235), -23.0)
    n = min(len(closed), len(opened))
    t = np.linspace(0, 1, n)[:, None] ** 1.5
    door = closed[:n] * (1 - t) + opened[:n] * t
    door = np.concatenate([silence(fs, 0.2), fade(door, fs), silence(fs, 0.4)], axis=0)
    door_path = args.outdir / "door_opens.wav"
    sf.write(str(door_path), door, fs, subtype="PCM_24")
    print(f"дверь: {door_path}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
