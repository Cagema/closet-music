"""
loudness.py — воспринимаемая громкость по ITU-R BS.1770 (LUFS), без внешних зависимостей.

RMS не годится для наших задач: после среза ВЧ энергия остаётся в низах, а ухо
на них мало реагирует, поэтому «равный RMS» звучит тише. K-взвешивание приближает
оценку к восприятию и позволяет выровнять громкость честно.
"""
from __future__ import annotations

import numpy as np
from scipy import signal


def _k_weighting(fs: float):
    """Два биквада K-взвешивания из BS.1770-4."""
    # 1. верхняя полка
    f0, gain_db, q = 1681.974450955533, 3.999843853973347, 0.7071752369554196
    a = 10.0 ** (gain_db / 40.0)
    w0 = 2.0 * np.pi * f0 / fs
    alpha = np.sin(w0) / (2.0 * q)
    cw = np.cos(w0)
    sq = 2.0 * np.sqrt(a) * alpha
    b0 = a * ((a + 1) + (a - 1) * cw + sq)
    b1 = -2 * a * ((a - 1) + (a + 1) * cw)
    b2 = a * ((a + 1) + (a - 1) * cw - sq)
    a0 = (a + 1) - (a - 1) * cw + sq
    a1 = 2 * ((a - 1) - (a + 1) * cw)
    a2 = (a + 1) - (a - 1) * cw - sq
    shelf = np.array([b0 / a0, b1 / a0, b2 / a0]), np.array([1.0, a1 / a0, a2 / a0])

    # 2. ФВЧ 38 Гц
    f0, q = 38.13547087602444, 0.5003270373238773
    w0 = 2.0 * np.pi * f0 / fs
    alpha = np.sin(w0) / (2.0 * q)
    cw = np.cos(w0)
    b = np.array([(1 + cw) / 2.0, -(1 + cw), (1 + cw) / 2.0])
    a = np.array([1 + alpha, -2 * cw, 1 - alpha])
    hp = b / a[0], a / a[0]
    return shelf, hp


def lufs(x: np.ndarray, fs: float) -> float:
    """Интегральная громкость (LUFS) для сигнала (n, channels) или (n,)."""
    if x.ndim == 1:
        x = x[:, None]
    (b1, a1), (b2, a2) = _k_weighting(fs)
    y = signal.lfilter(b1, a1, x, axis=0)
    y = signal.lfilter(b2, a2, y, axis=0)
    ms = np.mean(y ** 2, axis=0)          # средний квадрат по каналам
    total = float(np.sum(ms))             # сумма по каналам (BS.1770)
    if total <= 0:
        return -70.0
    return -0.691 + 10.0 * np.log10(total)


def gain_to_match(src: np.ndarray, dst: np.ndarray, fs: float,
                  max_db: float = 24.0) -> float:
    """Линейное усиление, при котором dst станет по громкости как src."""
    diff = lufs(src, fs) - lufs(dst, fs)
    diff = float(np.clip(diff, -max_db, max_db))
    return 10.0 ** (diff / 20.0)
