#!/usr/bin/env python3
"""
live_cable.py — «из-за стены» через виртуальный кабель (VB-Cable / Voicemeeter).

Зачем: у Chromium-плееров (Яндекс.Музыка, Spotify, браузеры) громкость сессии
синхронизирована с ползунком в приложении. Поэтому «заглушить оригинал» через
громкость сессии нельзя — приложение запомнит это как твою настройку.
Правильный способ: отправить плеер в виртуальный кабель, а оттуда снять звук.

Настройка (один раз):
  1. Поставить VB-Cable (https://vb-audio.com/Cable/) и перезагрузиться.
  2. Параметры → Система → Звук → Микшер громкости → у Яндекс.Музыки
     выбрать устройство вывода «CABLE Input».
  3. Запустить:  listen_cable.cmd

Проверить, что кабель виден:  python live_cable.py --list
"""
from __future__ import annotations

import argparse
import queue
import sys
import threading
import time
from pathlib import Path

import numpy as np
import soundfile as sf

sys.path.insert(0, str(Path(__file__).parent))
from live_dsp import StreamRoom  # noqa: E402
from loudness import lufs  # noqa: E402
from render_room import PRESETS  # noqa: E402

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")

BLOCK = 1024


def list_loopback_devices() -> list[dict]:
    import pyaudiowpatch as pyaudio

    p = pyaudio.PyAudio()
    try:
        return [d for d in p.get_loopback_device_info_generator()]
    finally:
        p.terminate()


def pick_device(pattern: str) -> dict | None:
    best = None
    for d in list_loopback_devices():
        if pattern.lower() in d["name"].lower():
            # предпочитаем output-кабель, а не микрофонный вход
            if "output" in d["name"].lower() or "cable" in d["name"].lower():
                return d
            best = best or d
    return best


def pick_output_device(exclude: str) -> int | None:
    """Выбрать реальные колонки, а не кабель (иначе получится петля сама на себя)."""
    import sounddevice as sd

    devs = sd.query_devices()
    cands = [i for i, d in enumerate(devs)
             if d["max_output_channels"] > 0 and exclude.lower() not in d["name"].lower()]
    if not cands:
        return None
    default_out = sd.default.device[1]
    if default_out in cands:
        return default_out
    for i in cands:
        n = devs[i]["name"].lower()
        if "realtek" in n or "динамики" in n or "speakers" in n:
            return i
    return cands[0]


def main() -> int:
    ap = argparse.ArgumentParser(description="Слушать звук из виртуального кабеля «из-за стены».")
    ap.add_argument("--cable", default="CABLE", help="подстрока имени устройства (по умолчанию CABLE)")
    ap.add_argument("--preset", default="neighbor_wall", choices=list(PRESETS))
    ap.add_argument("--level", type=float, default=0.0,
                    help="насколько тише кабеля, дБ (0 = ровно как есть)")
    ap.add_argument("--device", help="устройство вывода (индекс или имя)")
    ap.add_argument("--record", type=Path, help="писать результат в WAV")
    ap.add_argument("--no-play", action="store_true", help="не выводить звук (только запись/проверка)")
    ap.add_argument("--duration", type=float, default=0)
    ap.add_argument("--list", action="store_true", help="показать доступные loopback-устройства")
    ap.add_argument("--check", action="store_true",
                    help="проверить, идёт ли звук в кабель (3 секунды)")
    args = ap.parse_args()

    if args.list:
        for d in list_loopback_devices():
            print(f"  [{d['index']:2d}] {d['name']}  ({d['defaultSampleRate']:.0f} Гц, "
                  f"{d['maxInputChannels']} кан.)")
        return 0

    if args.check:
        import pyaudiowpatch as pyaudio

        dev = pick_device(args.cable)
        if dev is None:
            print(f"Кабель '{args.cable}' не найден. Запусти с --list")
            return 2
        pa = pyaudio.PyAudio()
        st = pa.open(format=pyaudio.paFloat32, channels=2, rate=int(dev["defaultSampleRate"]),
                     input=True, input_device_index=dev["index"], frames_per_buffer=1024)
        chunks = []
        for _ in range(int(dev["defaultSampleRate"] / 1024 * 3)):
            chunks.append(np.frombuffer(st.read(1024, exception_on_overflow=False),
                                        dtype=np.float32))
        st.stop_stream()
        st.close()
        pa.terminate()
        x = np.concatenate(chunks).astype(np.float64)
        rms = float(np.sqrt(np.mean(x ** 2)))
        db = 20 * np.log10(rms + 1e-12)
        print(f"кабель: {dev['name']}")
        print(f"уровень: {db:.1f} dBFS")
        if db > -60:
            print("звук идёт — можно запускать listen_cable.cmd")
        else:
            print("тишина. Проверь: 1) трек играет; "
                  "2) вывод Яндекс.Музыки переключён на CABLE Input")
        return 0

    dev = pick_device(args.cable)
    if dev is None:
        print(f"Не нашёл loopback-устройство по '{args.cable}'.", file=sys.stderr)
        print("Доступные:", file=sys.stderr)
        for d in list_loopback_devices():
            print(f"  {d['name']}", file=sys.stderr)
        return 2

    fs = int(dev["defaultSampleRate"])
    ch = min(2, int(dev["maxInputChannels"]))
    print(f"кабель: {dev['name']}  {fs} Гц, {ch} канала")

    import pyaudiowpatch as pyaudio

    audio_q: queue.Queue = queue.Queue(maxsize=32)
    stop = threading.Event()

    def cb(in_data, frame_count, time_info, status):  # noqa: ANN001
        data = np.frombuffer(in_data, dtype=np.float32).reshape(-1, ch).astype(np.float64)
        if ch == 1:
            data = np.repeat(data, 2, axis=1)
        if audio_q.full():
            try:
                audio_q.get_nowait()
            except queue.Empty:
                pass
        audio_q.put(data)
        return (None, pyaudio.paContinue)

    pa = pyaudio.PyAudio()
    stream = pa.open(format=pyaudio.paFloat32, channels=ch, rate=fs, input=True,
                     input_device_index=dev["index"], frames_per_buffer=BLOCK,
                     stream_callback=cb)

    room = StreamRoom(dict(PRESETS[args.preset]), fs)
    room.post_gain = 10.0 ** (args.level / 20.0)

    out_stream = None
    rec_file = None
    if args.record:
        rec_file = sf.SoundFile(str(args.record), mode="w", samplerate=fs, channels=2,
                                subtype="PCM_24")
    if not args.no_play:
        import sounddevice as sd

        out_dev = args.device if args.device is not None else pick_output_device(args.cable)
        if out_dev is None:
            print("Не нашёл устройства вывода, кроме кабеля.", file=sys.stderr)
            return 2
        name_out = sd.query_devices(out_dev)["name"]
        print(f"вывод: {name_out}")
        if "cable" in name_out.lower():
            print("ВНИМАНИЕ: вывод тоже кабель — будет петля. Укажи --device с колонками.",
                  file=sys.stderr)

        def out_cb(outdata, frames, time_info, status):  # noqa: ANN001
            try:
                data = audio_q.get_nowait()
            except queue.Empty:
                outdata[:] = 0
                return
            if len(data) < frames:
                data = np.pad(data, ((0, frames - len(data)), (0, 0)))
            y = room.process(data[:frames])
            outdata[:] = y.astype(np.float32)
            if rec_file is not None:
                rec_file.write(y.astype(np.float32))

        out_stream = sd.OutputStream(samplerate=fs, channels=2, dtype="float32",
                                     blocksize=BLOCK, device=out_dev,
                                     callback=out_cb, latency="high")
        out_stream.start()
    elif rec_file is not None:
        def rec_thread() -> None:
            while not stop.is_set():
                try:
                    data = audio_q.get(timeout=0.2)
                except queue.Empty:
                    continue
                y = room.process(data)
                rec_file.write(y.astype(np.float32))
        threading.Thread(target=rec_thread, daemon=True).start()

    started = time.time()
    try:
        while True:
            time.sleep(0.5)
            el = time.time() - started
            print(f"\r{el:6.1f} с   источник {room.last_src_lufs:6.1f} LUFS", end="")
            if args.duration and el >= args.duration:
                break
    except KeyboardInterrupt:
        pass
    finally:
        print()
        stop.set()
        stream.stop_stream()
        stream.close()
        pa.terminate()
        if out_stream is not None:
            out_stream.stop()
            out_stream.close()
        if rec_file is not None:
            rec_file.close()
        print("остановлено")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
