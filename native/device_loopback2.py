"""Перехват всего устройства (WASAPI loopback) — эталон того, что реально звучит."""
import sys

import numpy as np
import pyaudiowpatch as pyaudio

SECONDS = float(sys.argv[1]) if len(sys.argv) > 1 else 2.0
RATE = 44100


def main() -> int:
    p = pyaudio.PyAudio()
    try:
        dev = p.get_default_wasapi_loopback()
    except Exception as exc:  # noqa: BLE001
        print("нет loopback-устройства:", exc)
        return 1
    print("loopback:", dev["name"], dev["defaultSampleRate"], "Гц")

    chunks = []
    stream = p.open(format=pyaudio.paFloat32, channels=dev["maxInputChannels"],
                    rate=int(dev["defaultSampleRate"]), input=True,
                    input_device_index=dev["index"], frames_per_buffer=1024)
    need = int(SECONDS * dev["defaultSampleRate"])
    got = 0
    while got < need:
        data = stream.read(1024, exception_on_overflow=False)
        chunks.append(np.frombuffer(data, dtype=np.float32))
        got += 1024
    stream.stop_stream()
    stream.close()
    p.terminate()

    x = np.concatenate(chunks)
    rms = float(np.sqrt(np.mean(x.astype(np.float64) ** 2)))
    peak = float(np.max(np.abs(x)))
    print(f"device loopback: RMS {20 * np.log10(max(rms, 1e-12)):.1f} dBFS, "
          f"пик {20 * np.log10(max(peak, 1e-12)):.1f} dBFS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
