"""native_dsp.py — обёртка над native/closet_dsp.dll (с fallback на StreamRoom)."""
from __future__ import annotations

import ctypes
import sys
from pathlib import Path

import numpy as np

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
        return None
    try:
        lib = ctypes.CDLL(str(dll_path))
        lib.closet_dsp_create.argtypes = [ctypes.c_int32, ctypes.c_int32, ctypes.c_int32]
        lib.closet_dsp_create.restype = ctypes.c_void_p
        lib.closet_dsp_destroy.argtypes = [ctypes.c_void_p]
        lib.closet_dsp_destroy.restype = None
        lib.closet_dsp_set_params.argtypes = [
            ctypes.c_void_p, ctypes.c_int32, ctypes.c_float, ctypes.c_int32, ctypes.c_int32
        ]
        lib.closet_dsp_set_params.restype = None
        lib.closet_dsp_process_f32.argtypes = [
            ctypes.c_void_p, ctypes.POINTER(ctypes.c_float), ctypes.c_int32, ctypes.c_int32
        ]
        lib.closet_dsp_process_f32.restype = None
        lib.closet_dsp_last_src_lufs.argtypes = [ctypes.c_void_p]
        lib.closet_dsp_last_src_lufs.restype = ctypes.c_float
        return lib
    except OSError:
        return None


_DLL = _load_dll()


class NativeRoomDsp:
    """Потоковый DSP на базе C++ closet_dsp.dll (или Python StreamRoom как fallback)."""

    def __init__(self, preset: str = "neighbor_wall", fs: int = 44100, channels: int = 2) -> None:
        self.fs = fs
        self.channels = channels
        self.preset = preset
        self.level_db = 0.0
        self.enabled = True
        self._handle = None
        self._py_room = None

        if _DLL is not None:
            pid = PRESET_IDS.get(preset, 3)
            self._handle = _DLL.closet_dsp_create(int(fs), int(channels), int(pid))
        else:
            from live_dsp import StreamRoom
            from render_room import PRESETS

            self._py_room = StreamRoom(dict(PRESETS[preset]), fs)

    @property
    def is_native(self) -> bool:
        return self._handle is not None

    def update(self, preset: str, level_db: float, enabled: bool = True) -> None:
        self.preset = preset
        self.level_db = float(level_db)
        self.enabled = bool(enabled)
        if self._handle is not None:
            pid = PRESET_IDS.get(preset, 3)
            _DLL.closet_dsp_set_params(
                self._handle, int(pid), float(level_db), int(enabled), 1
            )
        elif self._py_room is not None:
            self._py_room.post_gain = 10.0 ** (level_db / 20.0)

    def process_f32(self, buf: np.ndarray, comp_db: float = 0.0) -> np.ndarray:
        """buf: (frames, 2) float32 C-contiguous. Обрабатывает и возвращает float32."""
        if comp_db != 0.0:
            buf = buf * np.float32(10.0 ** (comp_db / 20.0))
        if self._handle is not None:
            out = np.ascontiguousarray(buf, dtype=np.float32)
            _DLL.closet_dsp_process_f32(
                self._handle,
                out.ctypes.data_as(ctypes.POINTER(ctypes.c_float)),
                int(out.shape[0]),
                int(out.shape[1]),
            )
            return out
        y = self._py_room.process(buf.astype(np.float64), comp_db=0.0)
        return y.astype(np.float32)

    @property
    def last_src_lufs(self) -> float:
        if self._handle is not None:
            return float(_DLL.closet_dsp_last_src_lufs(self._handle))
        if self._py_room is not None:
            return float(self._py_room.last_src_lufs)
        return -70.0

    def close(self) -> None:
        if self._handle is not None:
            _DLL.closet_dsp_destroy(self._handle)
            self._handle = None
