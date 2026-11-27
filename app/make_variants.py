#!/usr/bin/env python3
"""
make_variants.py — тур по вариациям вокруг выбранного пресета.

    python make_variants.py demo/src/cole_porter.ogg --preset neighbor_wall --start 12 --len 5
"""
from __future__ import annotations

import argparse
import sys
from pathlib import Path

import numpy as np
import soundfile as sf

sys.path.insert(0, str(Path(__file__).parent))
from make_compare import fade, seg, silence  # noqa: E402
from render_room import PRESETS, load_audio, render, rms_normalize  # noqa: E402

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")

# (подпись, что меняем относительно базы)
VARIANTS = [
    ("база", {}),
    ("глуше (стена толще: 360 Гц, полка -14 дБ)", {"cutoff": 360, "shelf_db": 14.0}),
    ("чуть ярче (540 Гц, полка -10 дБ)", {"cutoff": 540, "shelf_db": 10.0}),
    ("больше середины (полка -7 дБ)", {"shelf_db": 7.0}),
    ("гулче (реверб 1.3 с)", {"tail": 1.30, "wet": 1.0}),
    ("суше и ближе (реверб 0.5 с, предзадержка 8 мс)", {"tail": 0.50, "predelay_ms": 8.0}),
]


def main() -> int:
    p = argparse.ArgumentParser()
    p.add_argument("input", type=Path)
    p.add_argument("--preset", default="neighbor_wall", choices=list(PRESETS))
    p.add_argument("--start", type=float, default=12.0)
    p.add_argument("--len", type=float, default=5.0)
    p.add_argument("--out", type=Path, default=Path("demo/variants.wav"))
    args = p.parse_args()

    x, fs = load_audio(args.input)
    base = dict(PRESETS[args.preset])
    chunks = [silence(fs, 0.2)]
    t = 0.2
    timeline = []

    for label, over in VARIANTS:
        cfg = dict(base)
        cfg.update(over)
        s = seg(x, fs, args.start, args.len)
        y = rms_normalize(fade(render(s.copy(), fs, cfg, 1234), fs), -23.0)
        chunks.append(y)
        chunks.append(silence(fs, 0.6))
        timeline.append((t, t + len(y) / fs, label, over))
        t += len(y) / fs + 0.6

    args.out.parent.mkdir(parents=True, exist_ok=True)
    sf.write(str(args.out), np.concatenate(chunks, axis=0), fs, subtype="PCM_24")
    print(f"файл: {args.out}  ({t:.1f} с)\n")
    print("время      вариант")
    for a, b, label, over in timeline:
        print(f"{a:5.1f}–{b:5.1f}  {label}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
