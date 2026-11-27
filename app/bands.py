import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from render_room import load_audio, spectrum_stats  # noqa: E402

a, fs = load_audio(Path(sys.argv[1]))
b, _ = load_audio(Path(sys.argv[2]))
sa, sb = spectrum_stats(a, fs), spectrum_stats(b, fs)
print("полоса   до      после")
for k in sa["bands_db"]:
    print(f"{k:>7g}  {sa['bands_db'][k]:>+6.1f}  {sb['bands_db'][k]:>+6.1f}")
print("центроид:", round(sa["centroid_hz"]), "->", round(sb["centroid_hz"]))
