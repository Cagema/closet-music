"""Записать сырой звук из кабеля в WAV (для сравнения с обработанным)."""
import sys
from pathlib import Path

import numpy as np
import pyaudiowpatch as pyaudio
import soundfile as sf

sec = float(sys.argv[1]) if len(sys.argv) > 1 else 10.0
out = Path(sys.argv[2]) if len(sys.argv) > 2 else Path("demo/raw.wav")

p = pyaudio.PyAudio()
dev = [d for d in p.get_loopback_device_info_generator() if "CABLE Input" in d["name"]][0]
rate = int(dev["defaultSampleRate"])
st = p.open(format=pyaudio.paFloat32, channels=2, rate=rate, input=True,
            input_device_index=dev["index"], frames_per_buffer=1024)
chunks = []
for _ in range(int(rate / 1024 * sec)):
    chunks.append(np.frombuffer(st.read(1024, exception_on_overflow=False), dtype=np.float32))
st.stop_stream()
st.close()
p.terminate()
x = np.concatenate(chunks).reshape(-1, 2)
sf.write(str(out), x, rate, subtype="PCM_24")
print(f"{out}: {len(x) / rate:.1f} с, RMS {20 * np.log10(np.sqrt(np.mean(x.astype(np.float64) ** 2)) + 1e-12):.1f} dBFS")
