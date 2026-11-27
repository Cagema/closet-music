#!/usr/bin/env python3
"""
session_mute.py — управление громкостью/mute аудиосессии конкретного процесса.

    python session_mute.py <pid> status
    python session_mute.py <pid> mute
    python session_mute.py <pid> unmute
    python session_mute.py <pid> volume 0.01
"""
from __future__ import annotations

import sys

import comtypes
from pycaw.pycaw import AudioUtilities

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")


def find_session(pid: int):
    comtypes.CoInitialize()
    for s in AudioUtilities.GetAllSessions():
        if s.ProcessId == pid:
            return s
    return None


def main() -> int:
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    pid = int(sys.argv[1])
    action = sys.argv[2]
    s = find_session(pid)
    if s is None:
        print(f"сессия для pid {pid} не найдена (процесс не играет звук?)")
        return 1
    if action == "status":
        print(f"pid={pid} name={s.Process.name() if s.Process else '?'} "
              f"volume={s.SimpleAudioVolume.GetMasterVolume():.3f} "
              f"muted={bool(s.SimpleAudioVolume.GetMute())}")
    elif action == "mute":
        s.SimpleAudioVolume.SetMute(1, None)
        print("muted")
    elif action == "unmute":
        s.SimpleAudioVolume.SetMute(0, None)
        print("unmuted")
    elif action == "volume":
        v = float(sys.argv[3])
        s.SimpleAudioVolume.SetMasterVolume(v, None)
        print(f"volume={v}")
    else:
        print("unknown action")
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
