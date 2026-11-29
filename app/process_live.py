"""process_live.py — бездрайверный живой тракт для одного приложения.

Работает без установки VB-Cable:
  1. Захватывает звук выбранного процесса через native/capture.exe (WASAPI Process Loopback).
  2. Убирает «двойной звук» оригинала, приглушая громкость сессии до 0.5%
     и компенсируя +46 дБ перед DSP. При остановке исходная громкость возвращается.
  3. Обрабатывает поток через NativeRoomDsp (native/closet_dsp.dll) и выводит в
     основные динамики/наушники через PortAudio (pyaudiowpatch).

Весь горячий путь — сырые float32-блоки и нативный C++; NumPy/SciPy в рантайме
не используются.
"""
from __future__ import annotations

import atexit
import json
import math
import os
import queue
import signal
import subprocess
import sys
import threading
import time
from dataclasses import dataclass
from pathlib import Path

import comtypes
import pyaudiowpatch as pyaudio
from pycaw.constants import EDataFlow, ERole
from pycaw.pycaw import AudioUtilities, IAudioMeterInformation

from native_dsp import NativeRoomDsp, find_native_path

FS = 44100
CHANNELS = 2
# 4096 кадров ≈ 93 мс. Крупный блок в 4 раза дешевле по FFT, чем 1024,
# и для музыки «из-за стены» задержка незаметна.
BLOCK = 4096
DUCK_VOL = 0.005  # -46 дБ: оригинал полностью неслышим, 32-bit float сохраняет разрядность

_SILENT_HINTS = ("hdmi", "displayport", "nvidia", "amd high definition", "spdif", "digital", "s/pdif")
_PLAYER_HINTS = ("yandex", "яндекс", "spotify", "vk", "music", "chrome", "msedge", "firefox", "opera", "brave", "foobar", "aimp", "vlc")
_ACTIVE_ENGINE: ProcessLiveEngine | None = None
_STATE_FILE = Path(os.environ.get("LOCALAPPDATA", str(Path.home()))) / "ClosetMusic" / "ducked_state.json"


def _save_duck_state(process_name: str, restore_volume: float) -> None:
    try:
        _STATE_FILE.parent.mkdir(parents=True, exist_ok=True)
        _STATE_FILE.write_text(
            json.dumps({"process_name": process_name, "restore_volume": restore_volume}),
            encoding="utf-8",
        )
    except OSError:
        pass


def _clear_duck_state() -> None:
    try:
        if _STATE_FILE.exists():
            _STATE_FILE.unlink()
    except OSError:
        pass


def recover_ducked_volume() -> bool:
    """Если прошлый запуск завершился аварийно/при перезагрузке ПК, восстанавливает громкость плеера."""
    if _ACTIVE_ENGINE is not None and _ACTIVE_ENGINE.running:
        return False
    if not _STATE_FILE.exists():
        return False
    try:
        data = json.loads(_STATE_FILE.read_text(encoding="utf-8"))
        proc_name = str(data.get("process_name") or "")
        vol = float(data.get("restore_volume") or 1.0)
        if not proc_name:
            _clear_duck_state()
            return False
        sessions = _find_matching_sessions(0, proc_name)
        if not sessions:
            return False
        for s in sessions:
            if float(s.SimpleAudioVolume.GetMasterVolume()) <= 0.02:
                _set_session_volume(s, vol if vol > 0.02 else 1.0)
        _clear_duck_state()
        return True
    except Exception:  # noqa: BLE001
        return False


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
    recover_ducked_volume()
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
    """Возвращает активные CoreAudio endpoint'ы вывода."""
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


def _find_matching_sessions(pid: int, process_name: str = "") -> list:
    """Возвращает все аудиосессии процесса (по PID или имени процесса)."""
    comtypes.CoInitialize()
    norm_target = process_name.lower().strip()
    out = []
    for s in AudioUtilities.GetAllSessions():
        if s.Process is None:
            continue
        if int(s.ProcessId) == pid or (norm_target and s.Process.name().lower() == norm_target):
            out.append(s)
    return out


def _set_session_volume(session, vol: float) -> None:
    session.SimpleAudioVolume.SetMute(0, None)
    session.SimpleAudioVolume.SetMasterVolume(max(0.001, min(1.0, vol)), None)


def _pick_speakers_output() -> int | None:
    """Индекс реальных колонок/наушников, не виртуального кабеля."""
    p = pyaudio.PyAudio()
    try:
        cands = [
            i for i in range(p.get_device_count())
            if (info := p.get_device_info_by_index(i))["maxOutputChannels"] > 0
            and "cable" not in info["name"].lower()
            and "voicemeeter" not in info["name"].lower()
        ]
        if not cands:
            return None
        try:
            default_out = int(p.get_default_output_device_info()["index"])
        except Exception:  # noqa: BLE001
            default_out = -1
        if default_out in cands:
            return default_out
        for i in cands:
            n = p.get_device_info_by_index(i)["name"].lower()
            if any(k in n for k in ("realtek", "динамики", "speakers", "наушники", "headphones")):
                return i
        return cands[0]
    finally:
        p.terminate()


def _cleanup_on_exit(*_args) -> None:
    if _ACTIVE_ENGINE is not None:
        _ACTIVE_ENGINE.stop()


atexit.register(_cleanup_on_exit)
for _sig in (signal.SIGTERM, signal.SIGINT):
    try:
        signal.signal(_sig, _cleanup_on_exit)
    except Exception:  # noqa: BLE001
        pass


class ProcessLiveEngine:
    """Движок бездрайверного перехвата процесса и вывода обработанного звука."""

    def __init__(self) -> None:
        self.running = False
        self.error = ""
        self.pid = 0
        self.process_name = ""
        self.output_name = ""
        self.isolation_mode = ""
        self.dsp: NativeRoomDsp | None = None

        self._proc: subprocess.Popen | None = None
        self._pa = None
        self._stream = None
        self._q: queue.Queue = queue.Queue(maxsize=8)
        self._stop = threading.Event()
        self._lock = threading.Lock()
        self._restore_volume: float | None = None
        self._comp_db = 0.0
        self._last_lufs = -70.0
        self._frame_bytes = BLOCK * CHANNELS * 4
        self._out_buf = bytearray()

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
        self._comp_db = 0.0
        self._last_lufs = -70.0

        try:
            self._pa = pyaudio.PyAudio()
            out_info = self._pa.get_device_info_by_index(out_dev)
        except Exception as exc:  # noqa: BLE001
            self.error = f"Аудиоустройство недоступно: {exc}"
            self.stop()
            return False
        self.output_name = str(out_info["name"])

        # 1. Изолируем оригинал: приглушаем все аудиосессии выбранного приложения
        #    до 0.5% (-46 дБ) и компенсируем +46 дБ перед DSP.
        self._restore_volume = None
        sessions = _find_matching_sessions(pid, process_name)
        if not sessions:
            self.error = f"Аудиосессия процесса {process_name} (pid {pid}) не найдена."
            self.stop()
            return False

        vols = [float(s.SimpleAudioVolume.GetMasterVolume()) for s in sessions]
        max_vol = max(vols) if vols else 1.0
        self._restore_volume = max_vol if max_vol > 0.02 else 1.0
        self._comp_db = -20.0 * math.log10(DUCK_VOL)
        _save_duck_state(process_name, self._restore_volume)
        for s in sessions:
            _set_session_volume(s, DUCK_VOL)
        self.isolation_mode = "оригинал приглушён (−46 дБ)"

        # 2. DSP и захват процесса.
        self._stop.clear()
        self.dsp = NativeRoomDsp(preset=preset, fs=FS, channels=CHANNELS)
        self.dsp.update(preset=preset, level_db=-abs(float(level_db)), enabled=True)
        self.dsp.set_input_gain_db(self._comp_db)

        self._proc = subprocess.Popen(
            [str(capture_exe), str(pid)],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            bufsize=0,
            creationflags=subprocess.CREATE_NO_WINDOW,
        )

        def reader() -> None:
            buf = b""
            assert self._proc is not None and self._proc.stdout is not None
            try:
                while not self._stop.is_set():
                    chunk = self._proc.stdout.read(65536)
                    if not chunk:
                        break
                    buf += chunk
                    while len(buf) >= self._frame_bytes:
                        raw, buf = buf[:self._frame_bytes], buf[self._frame_bytes:]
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

        def watchdog() -> None:
            # Держим COM-сессии и проверяем только их громкость. Полный перебор
            # сессий — раз в 4 секунды, чтобы поймать новую сессию плеера.
            held = sessions
            tick = 0
            while not self._stop.is_set():
                tick += 1
                try:
                    for s in held:
                        if abs(float(s.SimpleAudioVolume.GetMasterVolume()) - DUCK_VOL) > 0.001:
                            _set_session_volume(s, DUCK_VOL)
                except Exception:  # noqa: BLE001
                    held = []
                if tick % 8 == 0 or not held:
                    try:
                        held = _find_matching_sessions(pid, process_name) or held
                    except Exception:  # noqa: BLE001
                        pass
                self._stop.wait(0.5)

        threading.Thread(target=watchdog, daemon=True).start()

        def out_cb(_in_data, frames, _time_info, status):  # noqa: ANN001
            need = frames * CHANNELS * 4
            while len(self._out_buf) < need:
                try:
                    self._out_buf += self._q.get_nowait()
                except queue.Empty:
                    break
            if len(self._out_buf) < need:
                self._out_buf += b"\x00" * (need - len(self._out_buf))
            data = bytearray(self._out_buf[:need])
            del self._out_buf[:need]
            with self._lock:
                dsp = self.dsp
                if dsp is None:
                    return (b"\x00" * need, pyaudio.paContinue)
                dsp.process(data, frames, CHANNELS)
                self._last_lufs = dsp.last_src_lufs
            return (bytes(data), pyaudio.paContinue)

        try:
            self._stream = self._pa.open(
                format=pyaudio.paFloat32,
                channels=CHANNELS,
                rate=FS,
                output=True,
                output_device_index=out_dev,
                frames_per_buffer=BLOCK,
                stream_callback=out_cb,
            )
            self._stream.start_stream()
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

        if self._stream is not None:
            try:
                self._stream.stop_stream()
                self._stream.close()
            except Exception:  # noqa: BLE001
                pass
            self._stream = None

        if self._pa is not None:
            try:
                self._pa.terminate()
            except Exception:  # noqa: BLE001
                pass
            self._pa = None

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

        if self._restore_volume is not None and self.pid:
            try:
                for s in _find_matching_sessions(self.pid, self.process_name):
                    _set_session_volume(s, self._restore_volume)
            except Exception:  # noqa: BLE001
                pass
            else:
                # Удаляем запись только после успешного возврата громкости:
                # иначе следующий запуск сможет восстановить её из состояния.
                _clear_duck_state()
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
        self._out_buf.clear()

        if _ACTIVE_ENGINE is self:
            _ACTIVE_ENGINE = None
