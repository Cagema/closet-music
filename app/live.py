#!/usr/bin/env python3
"""
live.py — живой тракт: звук приложения → «за стеной» → колонки.

    python live.py --process YandexMusic
    python live.py --process YandexMusic --preset neighbor_wall --record out.wav
    python live.py --list

Как это работает:
  1. находим аудиосессию процесса и запоминаем её громкость;
  2. ставим громкость сессии ~1 % — оригинал становится неслышимым;
  3. native/capture.exe снимает звук только этого процесса (WASAPI Process Loopback);
  4. DSP применяет стену и помещение, компенсируя −40 дБ;
  5. результат играет в устройство вывода по умолчанию;
  6. по Ctrl+C громкость сессии возвращается.
"""
from __future__ import annotations

import argparse
import queue
import subprocess
import sys
import threading
import time
from pathlib import Path

import numpy as np
import sounddevice as sd
import soundfile as sf

sys.path.insert(0, str(Path(__file__).parent))
from live_dsp import StreamRoom  # noqa: E402
from render_room import PRESETS  # noqa: E402

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")

FS = 44100
CHANNELS = 2
BLOCK = 1024          # 23 мс
CAPTURE_EXE = Path(__file__).parent.parent / "native" / "capture.exe"


# ----------------------------------------------------------------------
# аудиосессии
# ----------------------------------------------------------------------
def list_sessions() -> list[tuple[int, str, float, bool]]:
    import comtypes
    from pycaw.pycaw import AudioUtilities

    comtypes.CoInitialize()
    out = []
    for s in AudioUtilities.GetAllSessions():
        if s.Process is None:
            continue
        out.append((s.ProcessId, s.Process.name(), s.SimpleAudioVolume.GetMasterVolume(),
                    bool(s.SimpleAudioVolume.GetMute())))
    return out


def _norm(s: str) -> str:
    """Нормализация имени: нижний регистр, без пробелов/точек/дефисов/расширения."""
    s = s.lower().replace(".exe", "")
    return "".join(ch for ch in s if ch.isalnum())


# псевдонимы: имя процесса может быть и латиницей, и кириллицей
ALIASES = {
    "yandexmusic": ("яндексмузыка", "яндекс", "yandex"),
    "яндексмузыка": ("яндексмузыка", "яндекс", "yandex"),
    "spotify": ("spotify",),
    "vk": ("vkmusic", "vk"),
}


def find_session(process: str | None, pid: int | None):
    import comtypes
    from pycaw.pycaw import AudioUtilities

    comtypes.CoInitialize()
    sessions = [s for s in AudioUtilities.GetAllSessions() if s.Process is not None]

    if pid:
        for s in sessions:
            if s.ProcessId == pid:
                return s
        return None

    q = _norm(process or "")
    needles = ALIASES.get(q, (q,))
    for s in sessions:
        n = _norm(s.Process.name())
        if any(nd and nd in n for nd in needles):
            return s
    return None


def set_volume(session, volume: float) -> None:
    session.SimpleAudioVolume.SetMute(0, None)
    session.SimpleAudioVolume.SetMasterVolume(max(0.001, min(1.0, volume)), None)


def _preset_cfg(args) -> dict:
    cfg = dict(PRESETS[args.preset])
    # при калибровке уровень задаётся отдельно (по умолчанию — паритет с источником)
    cfg["level_db"] = 0.0 if not args.no_match else cfg["level_db"]
    return cfg


# ----------------------------------------------------------------------
def main() -> int:
    p = argparse.ArgumentParser(description="Слушать музыку приложения «из-за стены».")
    p.add_argument("--process", "-P", help="подстрока имени процесса, напр. YandexMusic")
    p.add_argument("--pid", type=int, help="PID процесса")
    p.add_argument("--preset", default="neighbor_wall", choices=list(PRESETS))
    p.add_argument("--volume", type=float, default=0.01,
                   help="громкость сессии источника, пока играем (по умолчанию 0.01)")
    p.add_argument("--duck", action="store_true",
                   help="ОСТОРОЖНО: приглушать оригинал через громкость сессии. "
                        "Chromium-плееры (Яндекс.Музыка) запоминают это как свою громкость! "
                        "Лучше использовать кабель: listen_cable.cmd")
    p.add_argument("--device", help="устройство вывода (индекс или имя)")
    p.add_argument("--level", type=float,
                   help="насколько тише приложения, дБ (по умолчанию 0 — ровно как у тебя; "
                        "-6 / -12 — заметно тише)")
    p.add_argument("--no-match", action="store_true",
                   help="не подстраивать громкость под источник (тогда работает level пресета)")
    p.add_argument("--record", type=Path, help="писать результат в WAV")
    p.add_argument("--duration", type=float, default=0, help="остановиться через N секунд")
    p.add_argument("--list", action="store_true", help="показать активные аудиосессии")
    args = p.parse_args()

    if args.list:
        print(f"{'PID':>7}  {'процесс':32s} {'громк.':>7}  mute")
        for pid, name, vol, muted in list_sessions():
            print(f"{pid:>7}  {name[:32]:32s} {vol:>7.2f}  {'да' if muted else ''}")
        return 0

    if not args.process and not args.pid:
        print("Укажи --process или --pid (--list покажет, что играет)", file=sys.stderr)
        return 2
    if not CAPTURE_EXE.exists():
        print(f"Нет {CAPTURE_EXE}. Собери: csc /target:exe /platform:x64 "
              f"/out:native\\capture.exe native\\CaptureStream.cs", file=sys.stderr)
        return 2

    session = find_session(args.process, args.pid)
    if session is None:
        print(f"Не нашёл аудиосессию по '{args.process or args.pid}'.", file=sys.stderr)
        print("Сейчас играют:", file=sys.stderr)
        for pid, name, vol, muted in list_sessions():
            print(f"  pid {pid:6d}  {name}  (громк. {vol:.2f}{', mute' if muted else ''})",
                  file=sys.stderr)
        print("\nМожно запустить по PID:  listen.cmd --pid <pid>", file=sys.stderr)
        return 3

    pid = session.ProcessId
    name = session.Process.name()
    old_volume = session.SimpleAudioVolume.GetMasterVolume()
    # если приложение уже стоит на «нашей» громкости — значит предыдущий запуск
    # завершился аварийно; восстанавливаем нормальную, а не оставляем тишину
    restore_volume = old_volume if old_volume > 0.02 else 1.0
    comp_db = -20.0 * np.log10(max(args.volume, 1e-4)) if args.duck else 0.0

    print(f"источник: {name} (pid {pid}), громкость сессии {old_volume:.2f} → "
          f"{('%.2f' % args.volume) if args.duck else 'не трогаю'}, компенсация {comp_db:+.1f} дБ")
    print(f"пресет: {args.preset}")

    if not args.duck:
        print("ВНИМАНИЕ: оригинал не приглушён — будет слышно и его. "
              "Для чистого результата используй кабель: listen_cable.cmd", file=sys.stderr)

    if args.duck:
        set_volume(session, args.volume)

    proc = subprocess.Popen(
        [str(CAPTURE_EXE), str(pid)],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0,
    )
    print(f"перехват запущен: {CAPTURE_EXE.name} pid={proc.pid}")

    audio_q: queue.Queue = queue.Queue(maxsize=24)
    stop = threading.Event()
    record_q: queue.Queue = queue.Queue()

    def reader() -> None:
        frame_bytes = BLOCK * 8  # 32-bit float stereo
        buf = b""
        try:
            while not stop.is_set():
                chunk = proc.stdout.read(65536)
                if not chunk:
                    break
                buf += chunk
                while len(buf) >= frame_bytes:
                    raw, buf = buf[:frame_bytes], buf[frame_bytes:]
                    if audio_q.full():
                        try:
                            audio_q.get_nowait()
                        except queue.Empty:
                            pass
                    audio_q.put(raw)
        except Exception as exc:  # noqa: BLE001
            print(f"reader: {exc}", file=sys.stderr)

    threading.Thread(target=reader, daemon=True).start()

    # Сторож: если плеер пересоздаст сессию или пользователь двинет слайдер,
    # громкость вернётся к целевой — иначе компенсация +40 дБ даст резкий скачок.
    def watchdog() -> None:
        while not stop.is_set():
            try:
                if abs(session.SimpleAudioVolume.GetMasterVolume() - args.volume) > 0.002:
                    set_volume(session, args.volume)
            except Exception:  # noqa: BLE001
                pass
            time.sleep(0.5)

    if args.duck:
        threading.Thread(target=watchdog, daemon=True).start()

    room = StreamRoom(_preset_cfg(args), FS, match=not args.no_match)
    room.post_gain = 10.0 ** ((args.level or 0.0) / 20.0)
    if not args.no_match:
        print("громкость подстраивается под источник (LUFS), не выше него")

    fade = 0.0
    stats = {"blocks": 0, "drops": 0, "peak": 0.0, "in_db": -120.0}

    def callback(outdata, frames, time_info, status) -> None:
        nonlocal fade
        try:
            raw = audio_q.get_nowait()
            data = np.frombuffer(raw, dtype="<f4").astype(np.float64).reshape(-1, 2)
        except queue.Empty:
            data = np.zeros((frames, 2))
            stats["drops"] += 1
        if len(data) < frames:
            data = np.pad(data, ((0, frames - len(data)), (0, 0)))
        r = float(np.sqrt(np.mean(data ** 2)))
        if r > 1e-7:
            stats["in_db"] = 0.9 * stats["in_db"] + 0.1 * (20 * np.log10(r)) if stats["in_db"] > -119 else 20 * np.log10(r)
        y = room.process(data[:frames], comp_db)
        if fade < 1.0:
            fade = min(1.0, fade + frames / (0.3 * FS))
            y *= fade
        stats["blocks"] += 1
        stats["peak"] = max(stats["peak"], float(np.max(np.abs(y))))
        outdata[:] = y.astype(np.float32)
        if args.record:
            record_q.put(y.astype(np.float32))

    def writer() -> None:
        with sf.SoundFile(str(args.record), mode="w", samplerate=FS,
                          channels=2, subtype="PCM_24") as f:
            while not stop.is_set() or not record_q.empty():
                try:
                    f.write(record_q.get(timeout=0.2).astype(np.float32))
                except queue.Empty:
                    continue

    if args.record:
        threading.Thread(target=writer, daemon=True).start()

    stream = sd.OutputStream(samplerate=FS, channels=CHANNELS, dtype="float32",
                             blocksize=BLOCK, device=args.device, callback=callback,
                             latency="high")
    stream.start()

    started = time.time()
    try:
        while stream.active:
            time.sleep(0.5)
            elapsed = time.time() - started
            print(f"\r{elapsed:6.1f} с  источник {room.last_src_lufs:6.1f} LUFS  "
                  f"пик выхода {20 * np.log10(max(stats['peak'], 1e-6)):6.1f} dBFS  "
                  f"пропусков {stats['drops']}", end="")
            if args.duration and elapsed >= args.duration:
                break
    except KeyboardInterrupt:
        pass
    finally:
        print()
        stop.set()
        stream.stop()
        stream.close()
        proc.terminate()
        try:
            proc.wait(timeout=2)
        except Exception:  # noqa: BLE001
            proc.kill()
        if args.duck:
            set_volume(session, restore_volume)
            print(f"громкость сессии возвращена: {restore_volume:.2f}")
        print(f"готово: блоков {stats['blocks']}, пропусков {stats['drops']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
