import sys
from pathlib import Path

import numpy as np
import soundfile as sf

sys.path.insert(0, str(Path(__file__).parent))
from render_room import PRESETS, load_audio, render  # noqa: E402

SRC = Path("demo/src/cole_porter.ogg")
TOUR = Path("demo/preset_tour.wav")
START, LEN = 12.0, 6.0  # параметры, с которыми собран preset_tour


def spec(x, fs, n=4096):
    x = x.mean(axis=1)
    if len(x) < n:
        x = np.pad(x, (0, n - len(x)))
    x = x[:n] * np.hanning(n)
    return 10 * np.log10(np.abs(np.fft.rfft(x)) ** 2 + 1e-12)


def main():
    tour, fs = sf.read(str(TOUR), always_2d=True, dtype="float64")
    total = len(tour) / fs
    print(f"preset_tour.wav: {total:.2f} с, {fs} Гц")

    # точные границы по логике make_compare.py
    t = 0.15
    bounds = {}
    for name in PRESETS:
        bounds[name] = (t, t + LEN)
        t += LEN + 0.5
    print("границы сегментов:")
    for name, (a, b) in bounds.items():
        mark = " <-- 20..25 c" if (a <= 20.0 and b >= 25.0) else ""
        print(f"  {name:14s} {a:6.2f} .. {b:6.2f}{mark}")

    # окно, которое понравилось
    a, b = int(20.0 * fs), int(25.0 * fs)
    fav = tour[a:b]
    S = spec(fav, fs)

    # свежие рендеры всех пресетов того же фрагмента
    x, fs_src = load_audio(SRC)
    src = x[int(START * fs_src): int((START + LEN) * fs_src)]
    print("\nсходство окна 20..25 c с пресетами (корреляция лог-спектров):")
    best = None
    for name, cfg in PRESETS.items():
        y = render(src.copy(), fs_src, dict(cfg), 1234)
        y = sf.resample(y, len(y) * fs // fs_src, axis=0) if fs != fs_src else y
        s = spec(y[int(5.0 * fs): int(9.0 * fs)], fs)
        n = min(len(S), len(s))
        c = float(np.corrcoef(S[:n], s[:n])[0, 1])
        print(f"  {name:14s} r = {c:.4f}")
        if best is None or c > best[1]:
            best = (name, c)
    print(f"\nлучшее совпадение: {best[0]} (r={best[1]:.4f})")


if __name__ == "__main__":
    main()
