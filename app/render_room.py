#!/usr/bin/env python3
"""
render_room.py — "музыка из соседней комнаты".

Берёт любой аудиофайл (mp3/wav/flac/ogg/m4a) и рендерит его так, как он звучал бы
сквозь стену/дверь: глухо, тихо, с ревербом помещения, в котором ты находишься.

Физика в основе (не просто эквалайзер):
  1. Стена/дверь = масса-пружина: сильный ФНЧ + резонанс на низах + потеря ВЧ.
  2. Щель под дверью = тихая утечка ВЧ (опционально).
  3. Помещение слушателя = свёртка с импульсным откликом (ранние отражения + хвост).
  4. Прохождение стены убивает стереокартинку -> сужение стерео.
  5. Падение уровня (расстояние + изоляция).

Примеры:
    python render_room.py track.mp3 out.wav --preset bathroom
    python render_room.py track.mp3 out.wav --preset bathroom --open 0.6
    python render_room.py track.mp3 out.wav --preset kitchen --png before_after.png
    python render_room.py track.mp3 out_dir --all

Все параметры пресета можно переопределить флагами (--cutoff, --tail, --width, ...).
"""
from __future__ import annotations

import argparse
import json
import sys
from dataclasses import dataclass, replace
from pathlib import Path

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")

import numpy as np
import soundfile as sf
from scipy import signal

# --------------------------------------------------------------------------
# Пресеты. Значения подобраны под ощущение "я в этом помещении, а вечеринка рядом".
# --------------------------------------------------------------------------
PRESETS: dict[str, dict] = {
    # Туалет на вечеринке: маленькое кафельное помещение, дверь закрыта.
    "bathroom": dict(
        cutoff=640, order=2, shelf_hz=1100, shelf_db=10.0, hp=55, diffuse=0.40,
        wall_res_hz=190, wall_res_db=3.5,
        predelay_ms=6, tail=0.80, room_size=0.35, flutter=0.55,
        width=0.18, level_db=-11.0, wet=0.95, leak_db=-30.0, bright=3200,
    ),
    # Кухня: чуть ближе к залу, стена тоньше, больше середины.
    "kitchen": dict(
        cutoff=860, order=2, shelf_hz=1400, shelf_db=8.0, hp=60, diffuse=0.35,
        wall_res_hz=210, wall_res_db=2.5,
        predelay_ms=4, tail=0.50, room_size=0.25, flutter=0.25,
        width=0.28, level_db=-9.0, wet=0.85, leak_db=-36.0, bright=4000,
    ),
    # Коридор/холл: длинный, гулкий, дверь приоткрыта.
    "hallway": dict(
        cutoff=1050, order=2, shelf_hz=1600, shelf_db=7.0, hp=50, diffuse=0.65,
        wall_res_hz=180, wall_res_db=2.0,
        predelay_ms=9, tail=1.40, room_size=0.55, flutter=0.15,
        width=0.35, level_db=-8.0, wet=1.00, leak_db=-28.0, bright=4500,
    ),
    # Сосед за стеной: максимальная изоляция, почти только низ.
    "neighbor_wall": dict(
        cutoff=440, order=4, shelf_hz=900, shelf_db=12.0, hp=45, diffuse=0.30,
        wall_res_hz=170, wall_res_db=4.5,
        predelay_ms=14, tail=0.85, room_size=0.45, flutter=0.10,
        width=0.10, level_db=-14.0, wet=1.00, leak_db=-99.0, bright=2200,
    ),
    # Ночной клуб, ты в туалете: кафель, "жестяной" флаттер, сильный низ.
    "club_toilet": dict(
        cutoff=560, order=2, shelf_hz=1000, shelf_db=9.0, hp=48, diffuse=0.45,
        wall_res_hz=165, wall_res_db=5.0,
        predelay_ms=7, tail=1.05, room_size=0.40, flutter=0.75,
        width=0.14, level_db=-12.0, wet=1.00, leak_db=-32.0, bright=3000,
    ),
}

DEFAULT_PRESET = "neighbor_wall"


# --------------------------------------------------------------------------
# Фильтры (RBJ / Butterworth)
# --------------------------------------------------------------------------
def _peak_biquad(fs: float, f0: float, gain_db: float, q: float) -> np.ndarray:
    """Пиковый EQ (RBJ). Возвращает коэффициенты в виде sos-строки."""
    a_lin = 10.0 ** (gain_db / 40.0)
    w0 = 2.0 * np.pi * f0 / fs
    alpha = np.sin(w0) / (2.0 * q)
    cw = np.cos(w0)
    b0 = 1.0 + alpha * a_lin
    b1 = -2.0 * cw
    b2 = 1.0 - alpha * a_lin
    a0 = 1.0 + alpha / a_lin
    a1 = -2.0 * cw
    a2 = 1.0 - alpha / a_lin
    return np.array([[b0 / a0, b1 / a0, b2 / a0, 1.0, a1 / a0, a2 / a0]])


def _butter(fs: float, fc: float, order: int, btype: str) -> np.ndarray:
    return signal.butter(order, fc, btype=btype, fs=fs, output="sos")


def _shelf_biquad(fs: float, f0: float, gain_db: float, high: bool = True) -> np.ndarray:
    """Полка (RBJ, slope=1): high=True — верхняя, False — нижняя."""
    a_lin = 10.0 ** (gain_db / 40.0)
    w0 = 2.0 * np.pi * f0 / fs
    alpha = np.sin(w0) / 2.0 * np.sqrt((a_lin + 1.0 / a_lin) * (1.0 / 1.0 - 1.0) + 2.0)
    cw = np.cos(w0)
    tsa = 2.0 * np.sqrt(a_lin) * alpha
    if high:
        b0 = a_lin * ((a_lin + 1) + (a_lin - 1) * cw + tsa)
        b1 = -2 * a_lin * ((a_lin - 1) + (a_lin + 1) * cw)
        b2 = a_lin * ((a_lin + 1) + (a_lin - 1) * cw - tsa)
        a0 = (a_lin + 1) - (a_lin - 1) * cw + tsa
        a1 = 2 * ((a_lin - 1) - (a_lin + 1) * cw)
        a2 = (a_lin + 1) - (a_lin - 1) * cw - tsa
    else:
        b0 = a_lin * ((a_lin + 1) - (a_lin - 1) * cw + tsa)
        b1 = 2 * a_lin * ((a_lin - 1) - (a_lin + 1) * cw)
        b2 = a_lin * ((a_lin + 1) - (a_lin - 1) * cw - tsa)
        a0 = (a_lin + 1) + (a_lin - 1) * cw + tsa
        a1 = -2 * ((a_lin - 1) + (a_lin + 1) * cw)
        a2 = (a_lin + 1) + (a_lin - 1) * cw - tsa
    return np.array([[b0 / a0, b1 / a0, b2 / a0, 1.0, a1 / a0, a2 / a0]])


def _apply(sos: np.ndarray, x: np.ndarray) -> np.ndarray:
    return signal.sosfilt(sos, x, axis=0)


def transmission_chain(cfg: dict, fs: float):
    """
    'Стена' как физическая модель, а не один ФНЧ:
      ФВЧ (убрать гул) -> ФНЧ 2-го порядка (основное глушение)
      -> верхняя полка (потеря присутствия) -> ФНЧ 2-го на 3.2*cutoff (убить 'воздух')
      -> резонанс стены на низах.
    """
    chain = [
        _butter(fs, cfg["hp"], 2, "highpass"),
        _butter(fs, min(cfg["cutoff"], fs * 0.45), 2, "lowpass"),
        _shelf_biquad(fs, min(cfg.get("shelf_hz", 1200), fs * 0.45),
                      -abs(cfg.get("shelf_db", 8.0)), high=True),
        _butter(fs, min(cfg["cutoff"] * 3.2, fs * 0.45), 2, "lowpass"),
    ]
    if cfg.get("order", 2) > 2:
        # дополнительная крутизна для «толстой» стены
        chain.insert(2, _butter(fs, min(cfg["cutoff"], fs * 0.45), cfg["order"] - 2, "lowpass"))
    chain.append(_peak_biquad(fs, cfg["wall_res_hz"], cfg["wall_res_db"], 1.4))
    return chain


def faithful_filters(cfg: dict, fs: float):
    """ФВЧ + ФНЧ, но без резонанса — для 'открытой двери' и утечки."""
    return [_butter(fs, cfg["hp"], 2, "highpass"),
            _butter(fs, min(cfg["cutoff"], fs * 0.45), cfg["order"], "lowpass")]


# --------------------------------------------------------------------------
# Импульсный отклик помещения
# --------------------------------------------------------------------------
def build_ir(cfg: dict, fs: float, seed: int, side: int) -> np.ndarray:
    """
    Синтетический IR: ранние отражения + кафельный флаттер + диффузный хвост.
    side=0/1 -> немного разные отражения/шум для L/R (декорреляция реверба).
    """
    rng = np.random.default_rng(seed + side * 7919)
    pre = cfg["predelay_ms"] / 1000.0
    tail = cfg["tail"]
    n_pre = int(round(pre * fs))
    n_tail = int(round(tail * fs))
    ir = np.zeros(n_pre + n_tail, dtype=np.float64)

    # Прямой проход через дверь — неполный, с задержкой (звук идёт по коридору).
    ir[n_pre] += 0.55

    # Ранние отражения: масштабируются "размером" комнаты.
    size = cfg["room_size"]
    early = [(0.0031, 0.50), (0.0054, 0.38), (0.0079, 0.30),
             (0.0112, 0.24), (0.0146, 0.18), (0.0198, 0.13)]
    for k, (t, g) in enumerate(early):
        idx = n_pre + int(round(t * size * 2.4 * fs))
        if idx < len(ir):
            # чередование сторон создаёт ощущение объёма
            ir[idx] += g * (1.0 if (k + side) % 2 == 0 else 0.75)

    # Флаттер (кафель): почти периодические отражения -> металлический призвук.
    fl = cfg["flutter"]
    if fl > 0.01:
        period = int(round(0.0102 * fs * (0.8 + 0.4 * size)))
        g = 0.42 * fl
        idx = n_pre + period
        while idx < len(ir) - 1 and g > 1e-4:
            ir[idx] += g * (0.8 if (idx // period + side) % 2 == 0 else 0.55)
            g *= 0.72
            idx += period

    # Диффузный хвост: шум с экспоненциальным спадом, приглушённый (кафель/штукатурка).
    # Часть шума общая для L/R (когерентность комнаты), часть — своя (диффузность).
    t = np.arange(n_tail, dtype=np.float64) / fs
    env = np.exp(-6.9078 * t / tail)  # -60 dB к концу хвоста
    lp = _butter(fs, min(cfg["bright"], fs * 0.45), 2, "lowpass")
    common = signal.sosfilt(lp, np.random.default_rng(seed + 12345).standard_normal(n_tail))
    own = signal.sosfilt(lp, rng.standard_normal(n_tail))
    d = float(np.clip(cfg.get("diffuse", 0.45), 0.0, 1.0))
    noise = np.sqrt(1.0 - d) * common + np.sqrt(d) * own
    ir[n_pre:] += noise * env * 0.55

    # Нормируем по усилению на низах (сумма коэффициентов), а не по энергии:
    # после ФНЧ стены в сигнале почти только низ, и нормировка по энергии
    # давала бы +10…12 дБ лишнего усиления на реальной музыке.
    s = float(np.sum(ir))
    if abs(s) > 1e-9:
        ir /= s
    return ir


# --------------------------------------------------------------------------
# Утилиты сигнала
# --------------------------------------------------------------------------
def db(x: float) -> float:
    return 20.0 * np.log10(max(x, 1e-12))


def rms(x: np.ndarray) -> float:
    return float(np.sqrt(np.mean(np.square(x))))


def to_mid_side(x: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    mid = (x[:, 0] + x[:, 1]) * 0.5
    side = (x[:, 0] - x[:, 1]) * 0.5
    return mid, side


def from_mid_side(mid: np.ndarray, side: np.ndarray) -> np.ndarray:
    return np.stack([mid + side, mid - side], axis=1)


def narrow_stereo(x: np.ndarray, width: float) -> np.ndarray:
    """width=0 -> моно, 1 -> как было."""
    if x.shape[1] < 2:
        return np.repeat(x[:, :1], 2, axis=1)
    mid, side = to_mid_side(x)
    return from_mid_side(mid, side * float(np.clip(width, 0.0, 1.5)))


def load_audio(path: Path) -> tuple[np.ndarray, int]:
    data, fs = sf.read(str(path), always_2d=True, dtype="float64")
    if data.shape[1] == 1:
        data = np.repeat(data, 2, axis=1)
    elif data.shape[1] > 2:
        data = data[:, :2]
    # убираем DC
    data = data - np.mean(data, axis=0, keepdims=True)
    return data, int(fs)


def save_audio(path: Path, x: np.ndarray, fs: int) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    peak = float(np.max(np.abs(x))) if x.size else 0.0
    if peak > 0.999:
        x = x * (0.999 / peak)
    sf.write(str(path), x, fs, subtype="PCM_24")


# --------------------------------------------------------------------------
# Основной рендер
# --------------------------------------------------------------------------
def render(x: np.ndarray, fs: float, cfg: dict, seed: int = 1234) -> np.ndarray:
    """Применяет всю цепочку. x: (n, 2) float64."""
    # 1. Сужаем стерео ДО обработки: сквозь стену стерео не живёт.
    x = narrow_stereo(x, cfg["width"])

    # 2. Стена: ФВЧ + ФНЧ + резонанс.
    y = x.copy()
    for sos in transmission_chain(cfg, fs):
        y = _apply(sos, y)

    # 3. Помещение: свёртка с IR (свой для L/R — реверб шире сухого звука).
    wet = np.zeros_like(y)
    for ch in range(2):
        ir = build_ir(cfg, fs, seed, ch)
        wet[:, ch] = signal.fftconvolve(y[:, ch], ir, mode="full")[: len(y)]
    wet *= rms(y) / max(rms(wet), 1e-12)

    mix = cfg["wet"] * wet + (1.0 - cfg["wet"]) * y
    mix /= max(rms(mix), 1e-12)

    # 4. Утечка через щель под дверью: тихие ВЧ из ОРИГИНАЛА (они реально проходят),
    #    добавляем ПОСЛЕ комнаты, чтобы уровень утечки не «съедался» нормировкой.
    if cfg.get("leak_db", -99) > -90:
        leak = signal.sosfilt(_butter(fs, 1100, 2, "highpass"), x, axis=0)
        leak = signal.sosfilt(_butter(fs, min(5600, fs * 0.45), 2, "lowpass"), leak, axis=0)
        mix = mix + leak * (rms(mix) * 10.0 ** (cfg["leak_db"] / 20.0) / max(rms(leak), 1e-12))

    # 5. Нормируем по пику и мягко подрезаем только то, что вылезает за 0.7,
    #    чтобы громкие моменты не «звенели» и не клипповали.
    peak = float(np.max(np.abs(mix)))
    if peak > 0:
        mix = mix * (0.7 / peak)
    mix = soft_clip(mix, knee=0.55)

    # 6. Уровень: насколько тише это всё слышно.
    mix *= 10.0 ** (cfg["level_db"] / 20.0)
    return mix


def soft_clip(x: np.ndarray, knee: float = 0.7) -> np.ndarray:
    """Мягкое ограничение выше порога, линейно ниже (без изменений тихих мест)."""
    a = np.abs(x)
    y = x.copy()
    over = a > knee
    if np.any(over):
        y[over] = np.sign(x[over]) * (knee + (1.0 - knee) * np.tanh((a[over] - knee) / (1.0 - knee)))
    return y


def rms_normalize(x: np.ndarray, target_db: float = -23.0) -> np.ndarray:
    r = rms(x)
    if r <= 0:
        return x
    return x * (10.0 ** (target_db / 20.0) / r)


def doctor(cfg: dict, **over) -> dict:
    return replace_dict(cfg, over)


def replace_dict(cfg: dict, over: dict) -> dict:
    out = dict(cfg)
    for k, v in over.items():
        if v is not None:
            out[k] = v
    return out


# --------------------------------------------------------------------------
# Диагностика: что стало со спектром
# --------------------------------------------------------------------------
def spectrum_stats(x: np.ndarray, fs: int) -> dict:
    mono = x.mean(axis=1)
    n = 1 << int(np.ceil(np.log2(min(len(mono), 2 ** 18))))
    seg = mono[:n] if len(mono) >= n else np.pad(mono, (0, n - len(mono)))
    win = np.hanning(len(seg))
    spec = np.abs(np.fft.rfft(seg * win)) ** 2
    freqs = np.fft.rfftfreq(len(seg), 1.0 / fs)
    spec /= max(spec.sum(), 1e-30)

    def band(lo, hi):
        m = (freqs >= lo) & (freqs < hi)
        return float(spec[m].sum()) if m.any() else 0.0

    centroid = float((freqs * spec).sum() / max(spec.sum(), 1e-30))
    bands = {}
    for c in (31.5, 63, 125, 250, 500, 1000, 2000, 4000, 8000, 16000):
        m = (freqs >= c / np.sqrt(2)) & (freqs < c * np.sqrt(2))
        if m.any():
            bands[c] = 10.0 * np.log10(max(float(spec[m].sum()), 1e-30))
    if bands:
        ref = max(bands.values())
        bands = {k: round(v - ref, 1) for k, v in bands.items()}
    return {
        "centroid_hz": centroid,
        "bands_db": bands,
        "low_20_120_pct": 100.0 * band(20, 120),
        "mid_120_1k_pct": 100.0 * band(120, 1000),
        "high_1k_6k_pct": 100.0 * band(1000, 6000),
        "air_6k_16k_pct": 100.0 * band(6000, 16000),
        "rms_db": db(rms(x)),
        "peak_db": db(float(np.max(np.abs(x)))),
    }


def spectrogram_png(before: np.ndarray, after: np.ndarray, fs: int, out: Path) -> None:
    """Картинка 'спектр до/после' на общей шкале — без matplotlib, numpy + Pillow."""
    from PIL import Image, ImageDraw

    def spec_db(x: np.ndarray) -> np.ndarray:
        mono = x.mean(axis=1)
        nperseg, hop = 2048, 512
        win = np.hanning(nperseg)
        frames = []
        for i in range(0, max(len(mono) - nperseg, 1), hop):
            frames.append(np.abs(np.fft.rfft(mono[i:i + nperseg] * win)) ** 2)
        s = np.array(frames).T
        f = np.fft.rfftfreq(nperseg, 1.0 / fs)
        rows = 300
        fl = np.geomspace(42, min(16000, fs / 2 - 200), rows)  # логарифмическая ось
        idx = np.array([int(np.argmin(np.abs(f - v))) for v in fl[::-1]])
        return 10.0 * np.log10(s[idx] + 1e-12)

    a, b = spec_db(before), spec_db(after)
    top = max(a.max(), b.max())
    lo, hi_db = top - 78.0, top

    def color(db: np.ndarray) -> np.ndarray:
        v = np.clip((db - lo) / (hi_db - lo), 0, 1)
        r = np.clip(1.65 * v - 0.30, 0, 1) ** 0.85
        g = np.clip(1.55 * v - 0.88, 0, 1) ** 1.15
        bl = np.clip(1.45 * v - 0.10, 0, 1) * np.clip(1.35 - 1.6 * v, 0, 1) + 0.05
        return (np.stack([r, g, bl], axis=-1) * 255).astype(np.uint8)

    ca, cb = color(a), color(b)
    h, w = ca.shape[0], ca.shape[1]
    gap, left = 10, 54
    canvas = np.zeros((h * 2 + gap, w + left, 3), dtype=np.uint8)
    canvas[:h, left:] = ca
    canvas[h + gap:, left:] = cb

    img = Image.fromarray(canvas).resize((canvas.shape[1] * 2, canvas.shape[0] * 2), Image.NEAREST)
    d = ImageDraw.Draw(img)
    for freq in (100, 1000, 10000):
        frac = (np.log(freq) - np.log(42)) / (np.log(min(16000, fs / 2 - 200)) - np.log(42))
        y = int((1.0 - frac) * (h * 2))
        for panel in (0, h * 2 + gap * 2):
            d.line([(left * 2, panel + y), (left * 2 + 8, panel + y)], fill=(230, 230, 230))
            d.text((4, panel + y - 5), f"{freq if freq < 1000 else str(freq // 1000) + 'k'}",
                   fill=(210, 210, 210))
    d.text((left * 2 + 10, 6), "ДО", fill=(255, 255, 255))
    d.text((left * 2 + 10, h * 2 + gap * 2 + 6), "ПОСЛЕ", fill=(255, 255, 255))
    out.parent.mkdir(parents=True, exist_ok=True)
    img.save(out)


# --------------------------------------------------------------------------
# CLI
# --------------------------------------------------------------------------
def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    p = argparse.ArgumentParser(
        description="Рендер музыки так, как она слышна из соседней комнаты.",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog="Пресеты: " + ", ".join(PRESETS),
    )
    p.add_argument("input", type=Path, nargs="?", help="входной аудиофайл (mp3/wav/flac/ogg)")
    p.add_argument("output", type=Path, nargs="?", help="выходной .wav (или папка с --all)")
    p.add_argument("-p", "--preset", default=DEFAULT_PRESET, choices=list(PRESETS),
                   help=f"пресет (по умолчанию {DEFAULT_PRESET})")
    p.add_argument("--all", action="store_true", help="отрендерить все пресеты в папку output")
    p.add_argument("--open", type=float, default=0.0, metavar="0..1",
                   help="насколько приоткрыта дверь (0 = закрыта, 1 = открыта)")
    p.add_argument("--cutoff", type=float, help="срез ФНЧ стены, Гц (меньше = глуше)")
    p.add_argument("--tail", type=float, help="длина реверба, с")
    p.add_argument("--width", type=float, help="ширина стерео 0..1")
    p.add_argument("--level", type=float, help="итоговая громкость, дБ")
    p.add_argument("--leak", type=float, help="утечка ВЧ через щель, дБ (например -34)")
    p.add_argument("--wet", type=float, help="доля реверба 0..1")
    p.add_argument("--diffuse", type=float, help="диффузность реверба 0..1 (1 = широко)")
    p.add_argument("--normalize", type=float, default=-23.0, metavar="DBFS",
                   help="нормировать RMS к уровню (по умолчанию -23, 0 = выключить)")
    p.add_argument("--png", type=Path, help="сохранить спектрограмму до/после")
    p.add_argument("--seed", type=int, default=1234)
    p.add_argument("--json", action="store_true", help="вывести метрики в JSON")
    p.add_argument("--list-presets", action="store_true")
    return p.parse_args(argv)


def render_one(x: np.ndarray, fs: int, cfg: dict, open_amt: float, seed: int) -> tuple[np.ndarray, dict]:
    """Рендер с плавным «открыванием двери»: кроссфейд закрытой и открытой версий."""
    closed = dict(cfg)
    opened = replace_dict(cfg, {
        "cutoff": min(cfg["cutoff"] * 5.0, fs * 0.45),
        "order": max(2, cfg["order"] - 1),
        "wall_res_db": max(0.0, cfg["wall_res_db"] - 2.0),
        "width": min(1.0, cfg["width"] + 0.55),
        "level_db": cfg["level_db"] + 6.0,
        "wet": max(0.55, cfg["wet"] - 0.15),
        "predelay_ms": max(2.0, cfg["predelay_ms"] * 0.6),
        "leak_db": min(0.0, cfg.get("leak_db", -99) + 10.0) if cfg.get("leak_db", -99) > -90 else cfg.get("leak_db", -99),
    })
    a = render(x, fs, closed, seed)
    if open_amt <= 1e-6:
        return a, closed
    b = render(x, fs, opened, seed + 1)
    n = min(len(a), len(b))
    t = np.linspace(0.0, 1.0, n)[:, None] ** 0.9
    mix = a[:n] * (1.0 - t) + b[:n] * t
    return mix, opened


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    if args.list_presets:
        for name, cfg in PRESETS.items():
            print(f"{name:14s} cutoff={cfg['cutoff']}Hz  tail={cfg['tail']}s  "
                  f"width={cfg['width']}  level={cfg['level_db']}dB")
        return 0

    if not args.input:
        print("Нужен входной файл (или --list-presets)", file=sys.stderr)
        return 2
    if not args.input.exists():
        print(f"Нет файла: {args.input}", file=sys.stderr)
        return 2
    if args.output is None and not args.all:
        print("Укажи выходной файл или --all", file=sys.stderr)
        return 2

    x, fs = load_audio(args.input)
    src = spectrum_stats(x, fs)
    print(f"вход: {args.input.name}  {len(x) / fs:.1f} с, {fs} Гц  "
          f"RMS {src['rms_db']:.1f} dBFS, пик {src['peak_db']:.1f} dBFS, "
          f"центроид {src['centroid_hz']:.0f} Гц")
    base_cfg = dict(PRESETS[args.preset])
    base_cfg = replace_dict(base_cfg, {
        "cutoff": args.cutoff, "tail": args.tail, "width": args.width,
        "level_db": args.level, "leak_db": args.leak, "wet": args.wet,
        "diffuse": args.diffuse,
    })
    open_amt = float(np.clip(args.open, 0.0, 1.0))

    jobs: list[tuple[str, Path]] = []
    if args.all:
        outdir = args.output
        for name in PRESETS:
            jobs.append((name, outdir / f"{args.input.stem}_{name}.wav"))
    else:
        jobs.append((args.preset, args.output))

    results = {}
    for name, out_path in jobs:
        cfg = dict(PRESETS[name])
        if name == args.preset:
            cfg = base_cfg
        y, _ = render_one(x, fs, cfg, open_amt, args.seed)
        if args.normalize:
            y = rms_normalize(y, args.normalize)
        save_audio(out_path, y, fs)
        across = _loudness(y, fs)
        results[name] = across
        print(f"[{name:13s}] -> {out_path}   RMS {across['rms_db']:.1f} dBFS, "
              f"потолок {across['peak_db']:.1f} dBFS, центроид {across['centroid_hz']:.0f} Hz")
        if args.png and name == args.preset:
            spectrogram_png(x, y, fs, args.png)
            print(f"  спектрограмма: {args.png}")
        print(f"  спектр: низ {across['low_20_120_pct']:.0f}% • середина {across['mid_120_1k_pct']:.0f}% • "
              f"верх 1-6k {across['high_1k_6k_pct']:.1f}% • воздух 6-16k {across['air_6k_16k_pct']:.2f}%")
        print("  октавы, дБ: " + "  ".join(
            f"{k:g}:{v:+.0f}" for k, v in across["bands_db"].items()))

    if args.json:
        print(json.dumps(results, indent=2, ensure_ascii=False))
    return 0


def _loudness(x: np.ndarray, fs: int) -> dict:
    return spectrum_stats(x, fs)


if __name__ == "__main__":
    raise SystemExit(main())
