"""Сравнение: перехват процесса vs перехват всего устройства (WASAPI loopback)."""
import sys

import numpy as np
import sounddevice as sd

SECONDS = float(sys.argv[1]) if len(sys.argv) > 1 else 2.0
FS = 44100

dev = sd.query_devices(kind="output")
print("устройство:", dev["name"])

try:
    wasapi = sd.WasapiSettings(loopback=True)
except TypeError:
    wasapi = sd.WasapiSettings()
    wasapi.loopback = True

rec = sd.rec(int(SECONDS * FS), samplerate=FS, channels=2, dtype="float32",
             device=dev["index"], extra_settings=wasapi)
sd.wait()
rms = float(np.sqrt(np.mean(rec.astype(np.float64) ** 2)))
peak = float(np.max(np.abs(rec)))
print(f"device loopback: RMS {20*np.log10(max(rms,1e-12)):.1f} dBFS, пик {20*np.log10(max(peak,1e-12)):.1f} dBFS")
