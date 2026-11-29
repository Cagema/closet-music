#!/usr/bin/env python3
"""
closet_gui.py — окно «музыка из соседней комнаты» (режим реального времени).

    python closet_gui.py
    python closet_gui.py --selftest track.mp3     (проверка без окна)
"""
from __future__ import annotations

import os
import queue
import subprocess
import sys
import threading
import webbrowser
from pathlib import Path

import numpy as np
import soundfile as sf

sys.path.insert(0, str(Path(__file__).parent))

from live_dsp import StreamRoom  # noqa: E402
from loudness import gain_to_match  # noqa: E402
from process_live import ProcessLiveEngine, list_audio_sessions, recover_ducked_volume  # noqa: E402
from render_room import PRESETS, load_audio, render, soft_clip  # noqa: E402
from updater import (apply_update, can_self_update, cleanup_old, download_update,  # noqa: E402
                     latest_release)
from version import __version__  # noqa: E402

APP_TITLE = "Closet Music — музыка из соседней комнаты"

PRESET_LABELS = {
    "bathroom": ("Туалет на вечеринке", "кафель, дверь закрыта"),
    "kitchen": ("Кухня", "ближе к залу, больше середины"),
    "hallway": ("Коридор", "гулко, дверь приоткрыта"),
    "neighbor_wall": ("Сосед за стеной", "максимальная изоляция"),
    "club_toilet": ("Клуб, туалет", "кафель и жестяной призвук"),
}


# ----------------------------------------------------------------------
# обработка файла
# ----------------------------------------------------------------------
def process_track(x: np.ndarray, fs: int, preset: str) -> np.ndarray:
    y = render(x.copy(), fs, dict(PRESETS[preset]))
    y = y * gain_to_match(x, y, fs)
    return soft_clip(y, knee=0.95)


def selftest(path: Path, preset: str = "neighbor_wall", seconds: float = 6.0) -> int:
    from loudness import lufs

    x, fs = load_audio(path)
    n = min(len(x), int(seconds * fs))
    y = process_track(x[:n], fs, preset)
    lines = [
        f"файл: {path.name}  {len(x) / fs:.1f} с, {fs} Гц",
        f"оригинал: {lufs(x[:n].astype(float), fs):.1f} LUFS",
        f"обработано: {lufs(y.astype(float), fs):.1f} LUFS, "
        f"пик {20 * np.log10(max(np.max(np.abs(y)), 1e-9)):.1f} dBFS",
        "selftest OK",
    ]
    print("\n".join(lines))
    try:
        Path("selftest_report.txt").write_text("\n".join(lines), encoding="utf-8-sig")
    except OSError:
        pass
    return 0


# ----------------------------------------------------------------------
# живой тракт из кабеля
# ----------------------------------------------------------------------
class LiveEngine:
    """Читает звук из loopback-устройства (кабель) и играет обработанный."""

    def __init__(self) -> None:
        self.running = False
        self.error = ""
        self.room: StreamRoom | None = None
        self.fs = 48000
        self.source_name = ""
        self.output_name = ""
        self._q: queue.Queue = queue.Queue(maxsize=24)
        self._pa = None
        self._in = None
        self._out = None
        self._last_lufs = -70.0
        self._quiet_blocks = 0

    # ------------------------------------------------------------------
    @staticmethod
    def loopback_devices() -> list[str]:
        import pyaudiowpatch as pyaudio

        p = pyaudio.PyAudio()
        try:
            return [d["name"] for d in p.get_loopback_device_info_generator()]
        finally:
            p.terminate()

    @staticmethod
    def pick_output_device(exclude: str) -> int | None:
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

    # ------------------------------------------------------------------
    def start(self, device_substr: str, preset: str, level_db: float) -> bool:
        import pyaudiowpatch as pyaudio
        import sounddevice as sd

        self.stop()
        self.error = ""
        try:
            self._pa = pyaudio.PyAudio()
            devs = [d for d in self._pa.get_loopback_device_info_generator()
                    if device_substr.lower() in d["name"].lower()]
            if not devs:
                self.error = f"не нашёл устройство «{device_substr}»"
                return False
            dev = devs[0]
            self.source_name = dev["name"]
            self.fs = int(dev["defaultSampleRate"])
            ch = min(2, int(dev["maxInputChannels"]))

            self.room = StreamRoom(dict(PRESETS[preset]), self.fs)
            self.room.post_gain = 10.0 ** (level_db / 20.0)

            out_dev = self.pick_output_device(device_substr)
            if out_dev is None:
                self.error = "не нашёл колонок для вывода"
                return False
            self.output_name = sd.query_devices(out_dev)["name"]

            def in_cb(in_data, frames, time_info, status):  # noqa: ANN001
                data = np.frombuffer(in_data, dtype=np.float32).reshape(-1, ch)
                if ch == 1:
                    data = np.repeat(data, 2, axis=1)
                data = data.astype(np.float64)
                if self._q.full():
                    try:
                        self._q.get_nowait()
                    except queue.Empty:
                        pass
                self._q.put(data)
                return None, pyaudio.paContinue

            self._in = self._pa.open(
                format=pyaudio.paFloat32, channels=ch, rate=self.fs, input=True,
                input_device_index=dev["index"], frames_per_buffer=1024,
                stream_callback=in_cb)

            def out_cb(outdata, frames, time_info, status):  # noqa: ANN001
                try:
                    data = self._q.get_nowait()
                except queue.Empty:
                    outdata[:] = 0
                    return
                if len(data) < frames:
                    data = np.pad(data, ((0, frames - len(data)), (0, 0)))
                y = self.room.process(data[:frames])
                outdata[:] = y.astype(np.float32)
                self._last_lufs = self.room.last_src_lufs

            self._out = sd.OutputStream(samplerate=self.fs, channels=2, dtype="float32",
                                        blocksize=1024, device=out_dev, callback=out_cb,
                                        latency="high")
            self._out.start()
            self.running = True
            return True
        except Exception as exc:  # noqa: BLE001
            self.error = str(exc)
            self.stop()
            return False

    def stop(self) -> None:
        self.running = False
        try:
            if self._out is not None:
                self._out.stop()
                self._out.close()
        except Exception:  # noqa: BLE001
            pass
        try:
            if self._in is not None:
                self._in.stop_stream()
                self._in.close()
        except Exception:  # noqa: BLE001
            pass
        try:
            if self._pa is not None:
                self._pa.terminate()
        except Exception:  # noqa: BLE001
            pass
        self._out = self._in = self._pa = None
        while not self._q.empty():
            try:
                self._q.get_nowait()
            except queue.Empty:
                break

    @property
    def source_lufs(self) -> float:
        return self._last_lufs


# ----------------------------------------------------------------------
def _spawn_updated() -> None:
    """Запускает обновлённый exe полностью независимо от текущего процесса PyInstaller."""
    env = {k: v for k, v in os.environ.items() if not k.startswith(("_PYI_", "_MEIPASS"))}
    flags = getattr(subprocess, "DETACHED_PROCESS", 0) | getattr(subprocess, "CREATE_NEW_PROCESS_GROUP", 0)
    subprocess.Popen(
        [sys.executable, "--updated"],
        env=env,
        cwd=str(Path(sys.executable).parent),
        close_fds=True,
        creationflags=flags,
    )


def self_update(no_restart: bool = False) -> int:
    """Обновить приложение из последнего релиза (для запуска из консоли)."""
    rel = latest_release()
    if rel is None:
        print("не удалось проверить обновления (нет сети или репозитория)")
        return 1
    if not rel.get("newer"):
        print(f"уже последняя версия: {__version__}")
        return 0

    print(f"обновление: {__version__} -> {rel['version']}")
    state = {"pct": -1}

    def progress(f: float) -> None:
        pct = int(f * 100)
        if pct != state["pct"]:
            state["pct"] = pct
            print(f"\r  {pct:3d}%", end="", flush=True)

    try:
        new_exe = download_update(rel, progress=progress)
        apply_update(new_exe)
    except Exception as exc:  # noqa: BLE001
        print(f"\nошибка: {exc}")
        return 1

    print("\nготово")
    if not no_restart:
        _spawn_updated()
    return 0


def main() -> int:
    if "--version" in sys.argv:
        print(__version__)
        return 0
    if "--self-update" in sys.argv:
        return self_update(no_restart="--no-restart" in sys.argv)
    if "--updated" in sys.argv:
        cleanup_old()

    if len(sys.argv) > 2 and sys.argv[1] == "--selftest":
        return selftest(Path(sys.argv[2]))
    if len(sys.argv) > 1 and sys.argv[1] == "--selftest-live":
        import time

        eng = LiveEngine()
        ok = eng.start("CABLE", "neighbor_wall", 0.0)
        line = f"start={ok} err={eng.error} src={eng.source_name} out={eng.output_name}"
        if ok:
            time.sleep(3.5)
            line += f" lufs={eng.source_lufs:.1f}"
            eng.stop()
        print(line)
        try:
            Path("selftest_live.txt").write_text(line, encoding="utf-8-sig")
        except OSError:
            pass
        return 0 if ok else 1

    import tkinter as tk
    from tkinter import messagebox, ttk

    class App(tk.Tk):
        def __init__(self) -> None:
            super().__init__()
            self.title(APP_TITLE)
            self.geometry("760x500")
            self.minsize(680, 450)
            self.configure(bg="#1e1e24")

            self.live = LiveEngine()
            self.proc_live = ProcessLiveEngine()
            self._sessions: list = []

            style = ttk.Style(self)
            style.theme_use("clam")
            style.configure("TLabel", background="#1e1e24", foreground="#e6e6ea",
                            font=("Segoe UI", 10))
            style.configure("Title.TLabel", font=("Segoe UI Semibold", 16),
                            foreground="#ffffff")
            style.configure("Hint.TLabel", foreground="#9aa0aa", font=("Segoe UI", 9))
            style.configure("TButton", font=("Segoe UI", 10), padding=6)
            style.configure("Accent.TButton", font=("Segoe UI Semibold", 11))
            style.configure("TFrame", background="#1e1e24")
            style.configure("TRadiobutton", background="#1e1e24", foreground="#e6e6ea",
                            font=("Segoe UI", 10))

            ttk.Label(self, text="Музыка из соседней комнаты", style="Title.TLabel") \
                .pack(anchor="w", padx=16, pady=(14, 2))
            ttk.Label(self, text="Вечеринка в соседнем зале, а ты — в туалете, на кухне или за стеной.",
                      style="Hint.TLabel").pack(anchor="w", padx=16, pady=(0, 8))

            self.tab_live = ttk.Frame(self)
            self.tab_live.pack(fill="both", expand=True, padx=4, pady=(0, 8))
            self._build_live_tab()

            foot = ttk.Frame(self)
            foot.pack(fill="x", padx=16, pady=(0, 10))
            self.ver_lbl = ttk.Label(foot, text=f"v{__version__}", style="Hint.TLabel",
                                     cursor="hand2")
            self.ver_lbl.pack(side="left")
            self.ver_lbl.bind("<Button-1>", self._recheck_updates)
            self._rel: dict | None = None
            self._upd_mode = ""
            self._upd_progress = 0.0
            self._updating = False
            self.upd_lbl = ttk.Label(foot, text="", style="Hint.TLabel", cursor="hand2")
            self.upd_lbl.pack(side="right")
            self.upd_lbl.bind("<Button-1>", self._open_update)

            self.protocol("WM_DELETE_WINDOW", self._on_close)
            self._install_shutdown_hook()
            recover_ducked_volume()
            threading.Thread(target=self._check_updates, daemon=True).start()
            self.after(250, self._poll_update_ui)

        def _install_shutdown_hook(self) -> None:
            """Восстанавливает громкость при завершении сеанса/перезагрузке Windows (WM_ENDSESSION)."""
            try:
                import ctypes
                from ctypes import wintypes

                self.update_idletasks()
                hwnd = int(self.wm_frame(), 16)
                GWLP_WNDPROC = -4
                WM_QUERYENDSESSION = 0x0011
                WM_ENDSESSION = 0x0016

                WNDPROC = ctypes.WINFUNCTYPE(
                    ctypes.c_ssize_t, wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM
                )
                user32 = ctypes.windll.user32
                user32.CallWindowProcW.argtypes = [
                    ctypes.c_void_p, wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM
                ]
                user32.CallWindowProcW.restype = ctypes.c_ssize_t
                user32.SetWindowLongPtrW.argtypes = [wintypes.HWND, ctypes.c_int, ctypes.c_void_p]
                user32.SetWindowLongPtrW.restype = ctypes.c_void_p

                old_proc = None

                def wnd_proc(h, msg, wp, lp):
                    if msg in (WM_QUERYENDSESSION, WM_ENDSESSION):
                        self.proc_live.stop()
                        self.live.stop()
                    return user32.CallWindowProcW(old_proc, h, msg, wp, lp)

                self._wnd_proc_ref = WNDPROC(wnd_proc)
                old_proc = user32.SetWindowLongPtrW(
                    hwnd, GWLP_WNDPROC, ctypes.cast(self._wnd_proc_ref, ctypes.c_void_p)
                )
            except Exception:  # noqa: BLE001
                pass

        # ------------------------------------------------------------------
        def _check_updates(self) -> None:
            rel = latest_release()
            if rel and rel.get("newer"):
                self.after(0, lambda: self._show_update(rel))

        def _recheck_updates(self, _evt=None) -> None:
            self.ver_lbl.configure(text=f"v{__version__} · проверяю…")
            self.after(1500, lambda: self.ver_lbl.configure(text=f"v{__version__}"))
            threading.Thread(target=self._check_updates, daemon=True).start()

        def _show_update(self, rel: dict) -> None:
            self._rel = rel
            if rel.get("exe_url") and can_self_update():
                self._upd_mode = "self"
                self.upd_lbl.configure(text=f"Обновить до {rel['version']}", foreground="#8ad39a")
            else:
                self._upd_mode = "browser"
                self.upd_lbl.configure(text=f"Доступна версия {rel['version']} — скачать",
                                       foreground="#9aa0aa")

        def _open_update(self, _evt=None) -> None:
            if self._updating or not self._rel:
                return
            if self._upd_mode == "browser":
                webbrowser.open(self._rel["url"])
                return
            if not messagebox.askyesno(
                    APP_TITLE,
                    f"Скачать версию {self._rel['version']} и перезапустить приложение?\n\n"
                    "Текущая версия сохранится рядом как ClosetMusic.old.exe "
                    "и будет удалена при следующем запуске."):
                return

            self._updating = True
            self.upd_lbl.configure(text="Загрузка… 0%")

            def work() -> None:
                try:
                    new_exe = download_update(
                        self._rel, progress=lambda f: setattr(self, "_upd_progress", f))
                    self.after(0, lambda: self.upd_lbl.configure(text="Устанавливаю…"))
                    apply_update(new_exe)
                except Exception as exc:  # noqa: BLE001
                    self._updating = False
                    self.after(0, lambda: self.upd_lbl.configure(
                        text="Не удалось обновиться — скачать вручную", foreground="#d98c8c"))
                    self.after(0, lambda: messagebox.showerror(
                        APP_TITLE, f"Обновление не удалось:\n{exc}\n\n"
                                   f"Скачать вручную: {self._rel['url']}"))
                    return
                self.after(0, self._restart_after_update)

            threading.Thread(target=work, daemon=True).start()

        def _restart_after_update(self) -> None:
            _spawn_updated()
            self.upd_lbl.configure(text="Обновлено, перезапуск…")
            self._on_close()

        def _poll_update_ui(self) -> None:
            if self._updating and self._upd_progress > 0:
                self.upd_lbl.configure(text=f"Загрузка… {self._upd_progress * 100:.0f}%")
            self.after(250, self._poll_update_ui)

        # ==============================================================
        # вкладка «Вживую»
        # ==============================================================
        def _build_live_tab(self) -> None:
            root = self.tab_live
            ttk.Label(root, text="Обрабатывать звук в реальном времени",
                      font=("Segoe UI Semibold", 12), background="#1e1e24",
                      foreground="#ffffff").grid(row=0, column=0, columnspan=4, sticky="w",
                                                 padx=16, pady=(14, 4))

            ttk.Label(root, text="Режим:").grid(row=1, column=0, sticky="w", padx=16, pady=4)
            self.live_mode_var = tk.StringVar(value="process")
            mode_frame = ttk.Frame(root)
            mode_frame.grid(row=1, column=1, columnspan=3, sticky="w", padx=8, pady=4)
            ttk.Radiobutton(mode_frame, text="Без драйвера (приложение)",
                            variable=self.live_mode_var, value="process",
                            command=self._on_live_mode).pack(side="left", padx=(0, 12))
            ttk.Radiobutton(mode_frame, text="Виртуальный кабель (VB-Cable)",
                            variable=self.live_mode_var, value="cable",
                            command=self._on_live_mode).pack(side="left")

            self.live_desc = ttk.Label(root, text="", style="Hint.TLabel", justify="left",
                                       wraplength=700)
            self.live_desc.grid(row=2, column=0, columnspan=4, sticky="w", padx=16, pady=(2, 8))

            self.src_lbl = ttk.Label(root, text="Приложение:")
            self.src_lbl.grid(row=3, column=0, sticky="w", padx=16)
            self.src_var = tk.StringVar(value="")
            self.src_box = ttk.Combobox(root, textvariable=self.src_var, state="readonly", width=40)
            self.src_box.grid(row=3, column=1, columnspan=2, sticky="w", padx=(8, 4), pady=6)
            self.refresh_btn = ttk.Button(root, text="↻", width=3, command=self._refresh_live_sources)
            self.refresh_btn.grid(row=3, column=3, sticky="w", padx=(0, 16))

            ttk.Label(root, text="Помещение:").grid(row=4, column=0, sticky="w", padx=16)
            self.live_preset_var = tk.StringVar(
                value="neighbor_wall — " + PRESET_LABELS["neighbor_wall"][0])
            live_preset_box = ttk.Combobox(
                root, textvariable=self.live_preset_var, state="readonly", width=44,
                values=[f"{k} — {PRESET_LABELS[k][0]}" for k in PRESETS])
            live_preset_box.grid(row=4, column=1, columnspan=3, sticky="w", padx=(8, 16), pady=6)
            live_preset_box.bind("<<ComboboxSelected>>", self._on_live_params_changed)

            ttk.Label(root, text="Тише на:").grid(row=5, column=0, sticky="w", padx=16)
            self.live_level = tk.DoubleVar(value=0.0)
            ttk.Scale(root, from_=0, to=18, variable=self.live_level, orient="horizontal",
                      command=self._on_live_params_changed) \
                .grid(row=5, column=1, columnspan=2, sticky="ew", padx=8, pady=6)
            self.live_level_lbl = ttk.Label(root, text="0 дБ", width=8)
            self.live_level_lbl.grid(row=5, column=3, sticky="w", padx=(0, 16))
            self.live_level.trace_add("write", lambda *_: self.live_level_lbl.configure(
                text=f"{self.live_level.get():.0f} дБ"))

            btns = ttk.Frame(root)
            btns.grid(row=6, column=0, columnspan=4, sticky="w", padx=12, pady=14)
            self.live_btn = ttk.Button(btns, text="▶ Включить", style="Accent.TButton",
                                       command=self.toggle_live)
            self.live_btn.pack(side="left", padx=4)

            self.live_status = ttk.Label(root, text="выключено", style="Hint.TLabel")
            self.live_status.grid(row=7, column=0, columnspan=4, sticky="w", padx=16)

            self.live_hint = ttk.Label(root, text="", style="Hint.TLabel", justify="left",
                                       wraplength=700)
            self.live_hint.grid(row=8, column=0, columnspan=4, sticky="w", padx=16, pady=(8, 0))

            self._on_live_mode()
            self.after(500, self._poll_live)

        def _on_live_mode(self) -> None:
            if self.proc_live.running or self.live.running:
                self.proc_live.stop()
                self.live.stop()
                self.live_btn.configure(text="▶ Включить")
                self.live_status.configure(text="выключено")
            if self.live_mode_var.get() == "process":
                self.src_lbl.configure(text="Приложение:")
                self.live_desc.configure(
                    text="Перехват звука выбранного приложения через WASAPI Process Loopback "
                         "без установки драйверов. Включи музыку в плеере и нажми ↻."
                )
            else:
                self.src_lbl.configure(text="Источник:")
                self.live_desc.configure(
                    text="Источник — звук из виртуального кабеля (VB-Cable). "
                         "Направь плеер в «CABLE Input» через Микшер громкости Windows."
                )
            self._refresh_live_sources()

        def _refresh_live_sources(self) -> None:
            self.live_hint.configure(text="")
            self.src_box["values"] = []
            self.src_var.set("")
            if self.live_mode_var.get() == "process":
                try:
                    sessions = list_audio_sessions()
                    self._sessions = sessions
                    vals = [
                        f"{'▶ ' if s.peak > 0.001 else ''}{s.name} (pid {s.pid})"
                        for s in sessions
                    ]
                    cur_pid = None
                    cur = self.src_var.get()
                    if "(pid " in cur:
                        try:
                            cur_pid = int(cur.rsplit("(pid ", 1)[1].rstrip(")"))
                        except ValueError:
                            cur_pid = None
                    self.src_box["values"] = vals
                    if vals:
                        matched = next((v for s, v in zip(sessions, vals) if s.pid == cur_pid), None)
                        self.src_var.set(matched or vals[0])
                    else:
                        self.src_var.set("")
                        self.live_hint.configure(
                            text="Активных аудиосессий не найдено. Запусти музыку в плеере и нажми ↻.")
                except Exception as exc:  # noqa: BLE001
                    self.live_hint.configure(text=f"Не удалось получить список процессов: {exc}")
            else:
                try:
                    names = LiveEngine.loopback_devices()
                    self.src_box["values"] = names
                    picked = False
                    for n in names:
                        if "cable" in n.lower():
                            self.src_var.set(n)
                            picked = True
                            break
                    if not picked and names:
                        self.src_var.set(names[0])
                except Exception:  # noqa: BLE001
                    self.live_hint.configure(text="Не удалось получить список устройств.")

        def _on_live_params_changed(self, _evt=None) -> None:
            preset = self.live_preset_var.get().split(" — ")[0]
            if self.proc_live.running:
                self.proc_live.update_params(preset, self.live_level.get())
            elif self.live.running and self.live.room is not None:
                self.live.room.post_gain = 10.0 ** (self.live_level.get() / 20.0)

        def toggle_live(self) -> None:
            if self.proc_live.running or self.live.running:
                self.proc_live.stop()
                self.live.stop()
                self.live_btn.configure(text="▶ Включить")
                self.live_status.configure(text="выключено")
                self.live_hint.configure(text="")
                return

            preset = self.live_preset_var.get().split(" — ")[0]
            if self.live_mode_var.get() == "process":
                sel = self.src_var.get()
                idx = list(self.src_box["values"]).index(sel) if sel in self.src_box["values"] else -1
                if idx < 0 or idx >= len(self._sessions):
                    messagebox.showinfo(APP_TITLE, "Выбери приложение (если его нет — включи музыку и нажми ↻).")
                    return
                sess = self._sessions[idx]
                ok = self.proc_live.start(sess.pid, sess.name, preset, self.live_level.get())
                if not ok:
                    messagebox.showerror(APP_TITLE, f"Не удалось включить:\n{self.proc_live.error}")
                    return
                self.live_btn.configure(text="■ Выключить")
                self.live_status.configure(
                    text=f"{self.proc_live.process_name} → «{self.proc_live.output_name}» "
                         f"({self.proc_live.isolation_mode})")
            else:
                ok = self.live.start(self.src_var.get(), preset, self.live_level.get())
                if not ok:
                    messagebox.showerror(APP_TITLE, f"Не удалось включить:\n{self.live.error}")
                    return
                self.live_btn.configure(text="■ Выключить")
                self.live_status.configure(
                    text=f"играю из «{self.live.source_name}» → «{self.live.output_name}»")

        def _poll_live(self) -> None:
            if self.proc_live.running:
                lufs = self.proc_live.source_lufs
                self.live_status.configure(
                    text=f"{self.proc_live.process_name} → «{self.proc_live.output_name}»   "
                         f"источник {lufs:5.1f} LUFS   [{self.proc_live.isolation_mode}]")
            elif self.proc_live.error and self.live_btn.cget("text") != "▶ Включить":
                err = self.proc_live.error
                self.proc_live.stop()
                self.live_btn.configure(text="▶ Включить")
                self.live_status.configure(text="остановлено (ошибка перехвата)")
                self.live_hint.configure(text=err)
            elif self.live.running:
                lufs = self.live.source_lufs
                self.live_status.configure(
                    text=f"играю из «{self.live.source_name}» → «{self.live.output_name}»   "
                         f"источник {lufs:5.1f} LUFS")
                if lufs < -60:
                    self.live_hint.configure(
                        text="В кабеле тишина. Проверь, что музыка играет и её вывод "
                             "переключён на «CABLE Input» (Микшер громкости Windows).")
                else:
                    self.live_hint.configure(text="")
            elif self.live_mode_var.get() == "process":
                self._tick = getattr(self, "_tick", 0) + 1
                if self._tick % 4 == 0:
                    self._refresh_live_sources()
            self.after(500, self._poll_live)

        def _on_close(self) -> None:
            self.proc_live.stop()
            self.live.stop()
            self.destroy()

    App().mainloop()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
