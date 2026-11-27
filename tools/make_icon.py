"""Генерация иконки приложения (assets/icon.ico)."""
from __future__ import annotations

from pathlib import Path

from PIL import Image, ImageDraw

SIZE = 256


def draw(size: int) -> Image.Image:
    s = size
    img = Image.new("RGBA", (s, s), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)

    # фон — скруглённый квадрат
    pad = int(s * 0.02)
    d.rounded_rectangle([pad, pad, s - pad, s - pad], radius=int(s * 0.22),
                        fill=(22, 22, 28, 255), outline=(52, 52, 64, 255),
                        width=max(2, int(s * 0.012)))

    # дверной проём (светлая полоса) — «стена»
    wall_x = int(s * 0.62)
    d.rectangle([wall_x, int(s * 0.14), wall_x + int(s * 0.05), int(s * 0.86)],
                fill=(70, 70, 84, 255))
    # щель под дверью
    d.rectangle([wall_x, int(s * 0.80), wall_x + int(s * 0.05), int(s * 0.86)],
                fill=(150, 150, 170, 255))

    # динамик слева
    cx, cy = int(s * 0.22), int(s * 0.5)
    bw, bh = int(s * 0.06), int(s * 0.13)
    d.rounded_rectangle([cx - bw, cy - bh, cx, cy + bh], radius=int(s * 0.015),
                        fill=(255, 209, 102, 255))
    d.polygon([(cx, cy - bh), (cx + int(s * 0.11), cy - int(s * 0.22)),
               (cx + int(s * 0.11), cy + int(s * 0.22)), (cx, cy + bh)],
              fill=(255, 209, 102, 255))

    # волны справа от стены — приглушённые, тусклые
    for i, r in enumerate((0.10, 0.155, 0.21)):
        alpha = 210 - i * 55
        box = [int(s * 0.30) - int(s * r), int(s * 0.5) - int(s * r),
               int(s * 0.30) + int(s * r), int(s * 0.5) + int(s * r)]
        d.arc(box, start=-52, end=52, fill=(140, 140, 160, alpha),
              width=max(3, int(s * 0.028)))

    return img


def main() -> int:
    out = Path(__file__).parent.parent / "assets" / "icon.ico"
    out.parent.mkdir(parents=True, exist_ok=True)
    big = draw(SIZE)
    big.save(out, format="ICO",
             sizes=[(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)])
    big.save(out.with_suffix(".png"))
    print(f"готово: {out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
