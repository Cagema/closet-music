#!/usr/bin/env python3
"""
live_dsp.py — та же цепочка, что в render_room, но потоково, блоками.

Ключевое отличие от офлайн-версии: фильтры хранят состояние между блоками,
свёртка с IR делается overlap-add'ом, а громкость задаётся фиксированным
усилением, а не нормировкой по всему файлу.
"""
from __future__ import annotations

import sys
from pathlib import Path

import numpy as np
from scipy import signal

sys.path.insert(0, str(Path(__file__).parent))
from render_room import (_butter, build_ir, soft_clip, transmission_chain)  # noqa: E402


class StreamRoom:
    """Обработчик «комната» для реального времени."""

    def __init__(self, cfg: dict, fs: int = 44100, seed: int = 1234,
                 match: bool = True):
        self.cfg = dict(cfg)
        self.fs = fs
        self.match = match
        self._agc_frames = 0
        # статическая поправка (пользовательский level)
        self.post_gain = 1.0

        # выравнивание громкости по источнику (LUFS)
        from loudness import _k_weighting
        (b1, a1), (b2, a2) = _k_weighting(fs)
        self.sos_k = np.vstack([signal.tf2sos(b1, a1), signal.tf2sos(b2, a2)])
        self.zi_ks = np.zeros((2, 2, 2))
        self.zi_ko = np.zeros((2, 2, 2))
        self.ms_src = 0.0
        self.ms_out = 0.0
        self.match_gain = 1.0
        self.match_tau = 4.0
        self.last_src_lufs = -70.0
        self.lim_gain = 1.0

        # основная цепочка стены (ФВЧ, ФНЧ, полка, ФНЧ, резонанс)
        chain = transmission_chain(self.cfg, fs)
        self.sos = np.vstack(chain)
        self.zi = np.zeros((self.sos.shape[0], 2, 2))

        # утечка через щель (полосовой из исходного сигнала)
        self.sos_leak = np.vstack([
            _butter(fs, 1100, 2, "highpass"),
            _butter(fs, min(5600, fs * 0.45), 2, "lowpass"),
        ])
        self.zi_leak = np.zeros((self.sos_leak.shape[0], 2, 2))

        # IR помещения (свой для L/R)
        self.ir = [build_ir(self.cfg, fs, seed, ch) for ch in range(2)]
        self.overlap = [np.zeros(len(self.ir[ch]) - 1) for ch in range(2)]

        self.rms_dry = 1e-6
        self.rms_leak = 1e-6

    # ------------------------------------------------------------------
    def _ola(self, x: np.ndarray) -> np.ndarray:
        n = len(x)
        out = np.zeros_like(x)
        for ch in range(2):
            y = signal.fftconvolve(x[:, ch], self.ir[ch])
            y[: len(self.overlap[ch])] += self.overlap[ch]
            out[:, ch] = y[:n]
            self.overlap[ch] = y[n:]
        return out

    # ------------------------------------------------------------------
    def process(self, x: np.ndarray, comp_db: float = 0.0) -> np.ndarray:
        """x: (n, 2) float64. comp_db — компенсация нашей же тишины в сессии."""
        # 0. вернуть источнику его настоящий уровень (мы сами его приглушили на 40 дБ)
        x = x * (10.0 ** (comp_db / 20.0))

        # 1. сужение стерео
        mid = (x[:, 0] + x[:, 1]) * 0.5
        side = (x[:, 0] - x[:, 1]) * 0.5 * float(np.clip(self.cfg["width"], 0.0, 1.5))
        x = np.stack([mid + side, mid - side], axis=1)

        # 2. стена
        dry, self.zi = signal.sosfilt(self.sos, x, axis=0, zi=self.zi)

        # 3. утечка (для пресетов, где она включена)
        leak = np.zeros_like(x)
        if self.cfg.get("leak_db", -99) > -90:
            leak, self.zi_leak = signal.sosfilt(self.sos_leak, x, axis=0, zi=self.zi_leak)

        # 4. помещение
        wet = self._ola(dry)

        # 5. микс
        mix = self.cfg["wet"] * wet + (1.0 - self.cfg["wet"]) * dry

        # 6. утечка приводится к уровню микса по текущему RMS
        if self.cfg.get("leak_db", -99) > -90:
            self.rms_dry = 0.98 * self.rms_dry + 0.02 * float(np.sqrt(np.mean(dry ** 2)))
            self.rms_leak = 0.98 * self.rms_leak + 0.02 * float(np.sqrt(np.mean(leak ** 2)))
            g = (self.rms_dry / max(self.rms_leak, 1e-9)) * 10.0 ** (self.cfg["leak_db"] / 20.0)
            mix = mix + leak * float(np.clip(g, 0.0, 1.0))

        # 7. выравнивание громкости по источнику (K-взвешенная громкость, LUFS)
        if self.match:
            self._match_loudness(x, mix)

        # 8. пользовательская поправка (по умолчанию 0 дБ)
        mix = mix * self.match_gain * self.post_gain

        # 9. мягкий лимитер: громкий источник не должен упираться в 0 dBFS.
        #    Атака мгновенная, восстановление плавное, внутри блока — линейный рамп.
        peak = float(np.max(np.abs(mix))) if mix.size else 0.0
        prev = self.lim_gain
        if peak > 0.89:
            new = min(prev, 0.89 / peak)
        else:
            new = min(1.0, prev * 1.05)
        if abs(new - prev) > 1e-4:
            mix = mix * np.linspace(prev, new, len(mix))[:, None]
        self.lim_gain = new

        mix = soft_clip(mix, knee=0.95)
        return mix

    def _match_loudness(self, src: np.ndarray, mix: np.ndarray) -> None:
        ks, self.zi_ks = signal.sosfilt(self.sos_k, src, axis=0, zi=self.zi_ks)
        ko, self.zi_ko = signal.sosfilt(self.sos_k, mix, axis=0, zi=self.zi_ko)
        ms_s = float(np.mean(ks ** 2))
        ms_o = float(np.mean(ko ** 2))

        if ms_s < 1e-12:  # тишина в источнике — ничего не меняем
            return

        self.last_src_lufs = -0.691 + 10.0 * np.log10(ms_s + 1e-15)
        # быстрая сходимость в начале, потом плавно
        tau = 0.6 if self._agc_frames < 3 * self.fs else self.match_tau
        a = 1.0 - float(np.exp(-len(mix) / (self.fs * tau)))
        self.ms_src = ms_s if self.ms_src == 0.0 else (1 - a) * self.ms_src + a * ms_s
        self.ms_out = ms_o if self.ms_out == 0.0 else (1 - a) * self.ms_out + a * ms_o
        self._agc_frames += len(mix)

        if self.ms_out > 1e-14:
            target = float(np.sqrt(self.ms_src / self.ms_out))
            target = float(np.clip(target, 0.25, 6.0))
            self.match_gain += (target - self.match_gain) * (1.0 - float(np.exp(-len(mix) / (self.fs * 0.8))))


def process_offline_file(path_in: Path, path_out: Path, cfg: dict, block: int = 4096) -> None:
    """Проверка потокового тракта: прогнать файл блоками и записать результат."""
    import soundfile as sf

    x, fs = sf.read(str(path_in), always_2d=True, dtype="float64")
    room = StreamRoom(cfg, fs)
    out = np.zeros_like(x)
    for i in range(0, len(x), block):
        out[i:i + block] = room.process(x[i:i + block])
    sf.write(str(path_out), out, fs, subtype="PCM_24")
