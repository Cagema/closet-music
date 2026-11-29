#!/usr/bin/env python3
"""dev_selftest.py — офлайн-проверка качества эффекта (только для разработки).

В собранное приложение не входит: использует NumPy/SciPy/soundfile.
    python app/dev_selftest.py demo/src/cole_porter.ogg
"""
from __future__ import annotations

import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).parent))

from loudness import gain_to_match, lufs  # noqa: E402
from render_room import PRESETS, load_audio, render, soft_clip  # noqa: E402


def process_track(x: np.ndarray, fs: int, preset: str) -> np.ndarray:
    y = render(x.copy(), fs, dict(PRESETS[preset]))
    y = y * gain_to_match(x, y, fs)
    return soft_clip(y, knee=0.95)


def selftest(path: Path, preset: str = "neighbor_wall", seconds: float = 6.0) -> int:
    x, fs = load_audio(path)
    n = min(len(x), int(seconds * fs))
    y = process_track(x[:n], fs, preset)
    lines = [
        f"файл: {path.name}  {len(x) / fs:.1f} с, {fs} Гц",
        f"оригинал: {lufs(x[:n].astype(float), fs):.1f} LUFS",
        f"обработано: {lufs(y.astype(float), fs):.1f} LUFS, "
        f"пик {20 * np.log10(max(np.max(np.abs(y)), 1e-9)):.1f} dBFS",
        "selftest OK",
    ]
    print("\n".join(lines))
    try:
        Path("selftest_report.txt").write_text("\n".join(lines), encoding="utf-8-sig")
    except OSError:
        pass
    return 0


def main() -> int:
    if len(sys.argv) < 2:
        print("usage: dev_selftest.py <audio file>", file=sys.stderr)
        return 2
    return selftest(Path(sys.argv[1]))


if __name__ == "__main__":
    raise SystemExit(main())
