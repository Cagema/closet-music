"""process_live.py — бездрайверный живой тракт для одного приложения.

Работает без установки VB-Cable:
  1. Захватывает звук выбранного процесса через native/capture.exe (WASAPI Process Loopback).
  2. Убирает «двойной звук» оригинала одним из двух способов:
     - route: перенаправляет процесс на свободный неиспользуемый штатный выход
       (HDMI/DisplayPort/S/PDIF) через native/route.exe — громкость плеера не трогается;
     - duck: если свободного выхода нет, приглушает громкость сессии до 1% и
       компенсирует +40 дБ перед DSP, а при остановке возвращает исходную громкость.
  3. Обрабатывает поток через NativeRoomDsp (native/closet_dsp.dll) и выводит в
     основные динамики/наушники.
"""
from __future__ import annotations

import atexit
import os
import queue
import subprocess
import sys
import threading
import time
from dataclasses import dataclass

import comtypes
import numpy as np
import sounddevice as sd
from pycaw.constants import EDataFlow, ERole
from pycaw.pycaw import AudioUtilities, IAudioMeterInformation

from native_dsp import NativeRoomDsp, find_native_path

FS = 44100
CHANNELS = 2
BLOCK = 1024  # ~23 мс
DUCK_VOL = 0.01

_SILENT_HINTS = ("hdmi", "displayport", "nvidia", "amd high definition", "spdif", "digital", "s/pdif")
_PLAYER_HINTS = ("yandex", "яндекс", "spotify", "vk", "music", "chrome", "msedge", "firefox", "opera", "brave", "foobar", "aimp", "vlc")
_ACTIVE_ENGINE: ProcessLiveEngine | None = None


@dataclass
class AudioSessionInfo:
    pid: int
    name: str
    volume: float
    muted: bool
    peak: float = 0.0


@dataclass
class RenderEndpoint:
    device_id: str
    name: str
    is_default: bool


def list_audio_sessions() -> list[AudioSessionInfo]:
    """Возвращает список активных аудиосессий Windows (без самого ClosetMusic)."""
    comtypes.CoInitialize()
    self_pid = os.getpid()
    out: list[AudioSessionInfo] = []
    seen: set[int] = set()
    for s in AudioUtilities.GetAllSessions():
        if s.Process is None:
            continue
        pid = int(s.ProcessId)
        if pid == self_pid or pid in seen:
            continue
        name = s.Process.name()
        if "closetmusic" in name.lower():
            continue
        seen.add(pid)
        peak = 0.0
        try:
            meter = s._ctl.QueryInterface(IAudioMeterInformation)  # noqa: SLF001
            peak = float(meter.GetPeakValue())
        except Exception:  # noqa: BLE001
            pass
        out.append(AudioSessionInfo(
            pid=pid,
            name=name,
            volume=float(s.SimpleAudioVolume.GetMasterVolume()),
            muted=bool(s.SimpleAudioVolume.GetMute()),
            peak=peak,
        ))
    out.sort(key=lambda item: (
        item.peak <= 0.001,
        not any(h in item.name.lower() for h in _PLAYER_HINTS),
        item.name.lower(),
    ))
    return out


def list_render_endpoints() -> list[RenderEndpoint]:
    """Возвращает активные CoreAudio endpoint'ы вывода (для выбора тихого маршрута)."""
    import comtypes
    from pycaw.constants import EDataFlow, ERole
    from pycaw.pycaw import AudioUtilities

    comtypes.CoInitialize()
    enum = AudioUtilities.GetDeviceEnumerator()
    default_id = ""
    try:
        default_dev = enum.GetDefaultAudioEndpoint(EDataFlow.eRender.value, ERole.eMultimedia.value)
        default_id = default_dev.GetId()
    except Exception:  # noqa: BLE001
        pass

    endpoints: list[RenderEndpoint] = []
    try:
        # DEVICE_STATE_ACTIVE = 1
        col = enum.EnumAudioEndpoints(EDataFlow.eRender.value, 1)
        count = col.GetCount()
        for i in range(count):
            dev = col.Item(i)
            dev_id = dev.GetId()
            name = dev_id
            try:
                # pycaw CreateDevice wraps IMMDevice with FriendlyName
                wrapped = AudioUtilities.CreateDevice(dev)
                if wrapped and wrapped.FriendlyName:
                    name = wrapped.FriendlyName
            except Exception:  # noqa: BLE001
                pass
            endpoints.append(RenderEndpoint(
                device_id=dev_id,
                name=name,
                is_default=(dev_id == default_id),
            ))
    except Exception:  # noqa: BLE001
        pass
    return endpoints


def pick_silent_endpoint(exclude_default: bool = True) -> RenderEndpoint | None:
    """Ищет неиспользуемый штатный выход (HDMI/DisplayPort/S/PDIF), куда можно увести оригинал."""
    for ep in list_render_endpoints():
        if exclude_default and ep.is_default:
            continue
        low = ep.name.lower()
        if "cable" in low or "voicemeeter" in low:
            continue
        if any(h in low for h in _SILENT_HINTS):
            return ep
    return None


def _find_session_obj(pid: int):
    import comtypes
    from pycaw.pycaw import AudioUtilities

    comtypes.CoInitialize()
    for s in AudioUtilities.GetAllSessions():
        if s.Process is not None and int(s.ProcessId) == pid:
            return s
    return None


def _set_session_volume(session, vol: float) -> None:
    session.SimpleAudioVolume.SetMute(0, None)
    session.SimpleAudioVolume.SetMasterVolume(max(0.001, min(1.0, vol)), None)


def _pick_speakers_output() -> int | None:
    devs = sd.query_devices()
    cands = [
        i for i, d in enumerate(devs)
        if d["max_output_channels"] > 0
        and "cable" not in d["name"].lower()
        and "voicemeeter" not in d["name"].lower()
    ]
    if not cands:
        return None
    default_out = sd.default.device[1]
    if default_out in cands:
        return default_out
    for i in cands:
        n = devs[i]["name"].lower()
        if any(k in n for k in ("realtek", "динамики", "speakers", "наушники", "headphones")):
            return i
    return cands[0]


def _cleanup_on_exit() -> None:
    if _ACTIVE_ENGINE is not None:
        _ACTIVE_ENGINE.stop()


atexit.register(_cleanup_on_exit)


class ProcessLiveEngine:
    """Движок бездрайверного перехвата процесса и вывода обработанного звука."""

    def __init__(self) -> None:
        self.running = False
        self.error = ""
        self.pid = 0
        self.process_name = ""
        self.output_name = ""
        self.isolation_mode = ""  # "route" | "duck"
        self.dsp: NativeRoomDsp | None = None

        self._proc: subprocess.Popen | None = None
        self._out: sd.OutputStream | None = None
        self._q: queue.Queue = queue.Queue(maxsize=24)
        self._stop = threading.Event()
        self._lock = threading.Lock()
        self._restore_volume: float | None = None
        self._routed = False
        self._comp_db = 0.0
        self._last_lufs = -70.0

    def start(self, pid: int, process_name: str, preset: str, level_db: float) -> bool:
        global _ACTIVE_ENGINE
        self.stop()
        self.error = ""

        capture_exe = find_native_path("capture.exe")
        if not capture_exe.exists():
            self.error = f"Не найден {capture_exe}"
            return False

        out_dev = _pick_speakers_output()
        if out_dev is None:
            self.error = "Не найдено устройство вывода (динамики/наушники)."
            return False

        self.pid = pid
        self.process_name = process_name
        self.output_name = sd.query_devices(out_dev)["name"]

        # 1. Пробуем изолировать оригинал через неиспользуемый штатный выход (HDMI/S/PDIF)
        route_exe = find_native_path("route.exe")
        silent_ep = pick_silent_endpoint()
        self._routed = False
        self._restore_volume = None
        self._comp_db = 0.0

        if silent_ep is not None and route_exe.exists():
            res = subprocess.run(
                [str(route_exe), "set", str(pid), silent_ep.device_id],
                capture_output=True, text=True, creationflags=subprocess.CREATE_NO_WINDOW,
            )
            if res.returncode == 0:
                self._routed = True
                self.isolation_mode = f"маршрут → {silent_ep.name}"

        # 2. Fallback: приглушение сессии до 1% + компенсация +40 дБ
        session = None
        if not self._routed:
            session = _find_session_obj(pid)
            if session is None:
                self.error = f"Аудиосессия процесса {process_name} (pid {pid}) не найдена."
                return False
            old_vol = float(session.SimpleAudioVolume.GetMasterVolume())
            self._restore_volume = old_vol if old_vol > 0.02 else 1.0
            self._comp_db = -20.0 * float(np.log10(DUCK_VOL))
            _set_session_volume(session, DUCK_VOL)
            self.isolation_mode = "приглушение сессии (1% + компенсация)"

        # 3. Запускаем capture.exe (WASAPI Process Loopback)
        self._stop.clear()
        self.dsp = NativeRoomDsp(preset=preset, fs=FS, channels=CHANNELS)
        self.dsp.update(preset=preset, level_db=-abs(float(level_db)), enabled=True)

        self._proc = subprocess.Popen(
            [str(capture_exe), str(pid)],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            bufsize=0,
            creationflags=subprocess.CREATE_NO_WINDOW,
        )

        def reader() -> None:
            frame_bytes = BLOCK * 8  # 32-bit float stereo
            buf = b""
            assert self._proc is not None and self._proc.stdout is not None
            try:
                while not self._stop.is_set():
                    chunk = self._proc.stdout.read(32768)
                    if not chunk:
                        break
                    buf += chunk
                    while len(buf) >= frame_bytes:
                        raw, buf = buf[:frame_bytes], buf[frame_bytes:]
                        if self._q.full():
                            try:
                                self._q.get_nowait()
                            except queue.Empty:
                                pass
                        self._q.put(raw)
                if not self._stop.is_set() and self._proc is not None:
                    rc = self._proc.poll()
                    err_txt = ""
                    try:
                        if self._proc.stderr is not None:
                            err_txt = self._proc.stderr.read().decode("utf-8", "replace").strip()
                    except Exception:  # noqa: BLE001
                        pass
                    self.error = err_txt or f"capture.exe завершился (код {rc})"
                    self.running = False
            except Exception as exc:  # noqa: BLE001
                if not self._stop.is_set():
                    self.error = str(exc)
                    self.running = False

        threading.Thread(target=reader, daemon=True).start()

        if not self._routed and session is not None:
            def watchdog() -> None:
                while not self._stop.is_set():
                    try:
                        s = _find_session_obj(pid)
                        if s is not None and abs(float(s.SimpleAudioVolume.GetMasterVolume()) - DUCK_VOL) > 0.002:
                            _set_session_volume(s, DUCK_VOL)
                    except Exception:  # noqa: BLE001
                        pass
                    time.sleep(0.5)

            threading.Thread(target=watchdog, daemon=True).start()

        def out_cb(outdata, frames, time_info, status) -> None:  # noqa: ANN001
            try:
                raw = self._q.get_nowait()
                data = np.frombuffer(raw, dtype="<f4").reshape(-1, CHANNELS)
            except queue.Empty:
                outdata[:] = 0
                return
            if len(data) < frames:
                data = np.pad(data, ((0, frames - len(data)), (0, 0)))
            with self._lock:
                if self.dsp is None:
                    outdata[:] = 0
                    return
                y = self.dsp.process_f32(data[:frames], comp_db=self._comp_db)
                self._last_lufs = self.dsp.last_src_lufs
            outdata[:] = y[:frames]

        try:
            self._out = sd.OutputStream(
                samplerate=FS,
                channels=CHANNELS,
                dtype="float32",
                blocksize=BLOCK,
                device=out_dev,
                callback=out_cb,
                latency="high",
            )
            self._out.start()
        except Exception as exc:  # noqa: BLE001
            self.error = str(exc)
            self.stop()
            return False

        self.running = True
        _ACTIVE_ENGINE = self
        return True

    def update_params(self, preset: str, level_db: float) -> None:
        with self._lock:
            if self.dsp is not None:
                self.dsp.update(preset=preset, level_db=-abs(float(level_db)), enabled=True)

    @property
    def source_lufs(self) -> float:
        return self._last_lufs

    def stop(self) -> None:
        global _ACTIVE_ENGINE
        self.running = False
        self._stop.set()

        if self._out is not None:
            try:
                self._out.stop()
                self._out.close()
            except Exception:  # noqa: BLE001
                pass
            self._out = None

        if self._proc is not None:
            try:
                self._proc.terminate()
                self._proc.wait(timeout=1.0)
            except Exception:  # noqa: BLE001
                try:
                    self._proc.kill()
                except Exception:  # noqa: BLE001
                    pass
            self._proc = None

        if self._routed:
            route_exe = find_native_path("route.exe")
            if route_exe.exists():
                try:
                    subprocess.run(
                        [str(route_exe), "clear"],
                        capture_output=True, creationflags=subprocess.CREATE_NO_WINDOW,
                    )
                except Exception:  # noqa: BLE001
                    pass
            self._routed = False

        if self._restore_volume is not None and self.pid:
            try:
                s = _find_session_obj(self.pid)
                if s is not None:
                    _set_session_volume(s, self._restore_volume)
            except Exception:  # noqa: BLE001
                pass
            self._restore_volume = None

        with self._lock:
            if self.dsp is not None:
                self.dsp.close()
                self.dsp = None

        while not self._q.empty():
            try:
                self._q.get_nowait()
            except queue.Empty:
                break

        if _ACTIVE_ENGINE is self:
            _ACTIVE_ENGINE = None
