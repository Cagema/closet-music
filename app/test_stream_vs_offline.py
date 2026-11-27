import sys
from pathlib import Path

import numpy as np
import soundfile as sf

sys.path.insert(0, str(Path(__file__).parent))
from live_dsp import StreamRoom  # noqa: E402
from render_room import PRESETS, render  # noqa: E402

x, fs = sf.read("demo/src/cole_porter.ogg", always_2d=True, dtype="float64")
x = x[int(12 * fs): int(17 * fs)]

for name in ("neighbor_wall", "bathroom"):
    cfg = dict(PRESETS[name])
    a = render(x.copy(), fs, dict(cfg))
    room = StreamRoom(cfg, fs)
    b = np.concatenate([room.process(x[i:i + 1024]) for i in range(0, len(x), 1024)])

    n = min(len(a), len(b))
    a, b = a[:n], b[:n]
    a = a / np.sqrt(np.mean(a ** 2))
    b = b / np.sqrt(np.mean(b ** 2))
    corr = float(np.corrcoef(a.mean(axis=1), b.mean(axis=1))[0, 1])
    err = float(20 * np.log10(np.sqrt(np.mean((a - b) ** 2)) + 1e-12))
    print(f"{name:14s} corr={corr:.5f}  residual={err:+.1f} dB  "
          f"peak(stream)={np.max(np.abs(b)):.2f}")
