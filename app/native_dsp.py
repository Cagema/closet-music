"""native_dsp.py — тонкая обёртка над native/closet_dsp.dll.

В собранном приложении используется только нативный DSP: Python не держит
NumPy/SciPy в памяти и не делает покадровую обработку. Буферы — interleaved
float32, поэтому вызывающий код может отдавать сырые блоки из PortAudio.
"""
from __future__ import annotations

import ctypes
import sys
from pathlib import Path

PRESET_IDS = {
    "bathroom": 0,
    "kitchen": 1,
    "hallway": 2,
    "neighbor_wall": 3,
    "club_toilet": 4,
}


def find_native_path(filename: str) -> Path:
    """Ищет нативный бинарник в native/ рядом с проектом или внутри PyInstaller bundle."""
    base = Path(getattr(sys, "_MEIPASS", Path(__file__).parent.parent))
    p = base / "native" / filename
    if p.exists():
        return p
    return Path(__file__).parent.parent / "native" / filename


def _load_dll():
    dll_path = find_native_path("closet_dsp.dll")
    if not dll_path.exists():
        raise RuntimeError(f"Не найден {dll_path}")
    lib = ctypes.CDLL(str(dll_path))
    lib.closet_dsp_create.argtypes = [ctypes.c_int32, ctypes.c_int32, ctypes.c_int32]
    lib.closet_dsp_create.restype = ctypes.c_void_p
    lib.closet_dsp_destroy.argtypes = [ctypes.c_void_p]
    lib.closet_dsp_destroy.restype = None
    lib.closet_dsp_set_params.argtypes = [
        ctypes.c_void_p, ctypes.c_int32, ctypes.c_float, ctypes.c_int32, ctypes.c_int32
    ]
    lib.closet_dsp_set_params.restype = None
    lib.closet_dsp_set_input_gain_db.argtypes = [ctypes.c_void_p, ctypes.c_float]
    lib.closet_dsp_set_input_gain_db.restype = None
    lib.closet_dsp_process_f32.argtypes = [
        ctypes.c_void_p, ctypes.POINTER(ctypes.c_float), ctypes.c_int32, ctypes.c_int32
    ]
    lib.closet_dsp_process_f32.restype = None
    lib.closet_dsp_last_src_lufs.argtypes = [ctypes.c_void_p]
    lib.closet_dsp_last_src_lufs.restype = ctypes.c_float
    return lib


_DLL = _load_dll()


class NativeRoomDsp:
    """Потоковый DSP на базе C++ closet_dsp.dll."""

    def __init__(self, preset: str = "neighbor_wall", fs: int = 44100, channels: int = 2) -> None:
        self.fs = fs
        self.channels = max(1, int(channels))
        self.preset = preset
        self.level_db = 0.0
        self.enabled = True
        self._handle = _DLL.closet_dsp_create(
            int(fs), int(self.channels), int(PRESET_IDS.get(preset, 3))
        )
        if not self._handle:
            raise RuntimeError("closet_dsp_create вернул NULL")

    @property
    def is_native(self) -> bool:
        return True

    def update(self, preset: str, level_db: float, enabled: bool = True) -> None:
        self.preset = preset
        self.level_db = float(level_db)
        self.enabled = bool(enabled)
        _DLL.closet_dsp_set_params(
            self._handle, int(PRESET_IDS.get(preset, 3)), float(level_db), int(enabled), 1
        )

    def set_input_gain_db(self, comp_db: float) -> None:
        """Компенсация приглушённого источника (например, +46 дБ при 0.5%)."""
        _DLL.closet_dsp_set_input_gain_db(self._handle, float(comp_db))

    def process(self, data: bytearray, frames: int, channels: int | None = None) -> None:
        """Обрабатывает interleaved float32 на месте.

        data должен содержать ровно frames * channels * 4 байта.
        """
        ch = self.channels if channels is None else int(channels)
        n = int(frames) * ch
        if n <= 0:
            return
        ptr = (ctypes.c_float * n).from_buffer(data)
        _DLL.closet_dsp_process_f32(self._handle, ptr, int(frames), ch)

    @property
    def last_src_lufs(self) -> float:
        return float(_DLL.closet_dsp_last_src_lufs(self._handle))

    def close(self) -> None:
        if self._handle:
            _DLL.closet_dsp_destroy(self._handle)
            self._handle = None
