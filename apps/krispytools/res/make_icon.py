"""Draws res/app.ico, the Krispy Tools hub's icon, in BatteryHub's style: four white rounded squares (the suite's
apps) on the same dark slate tile with a pale border, one of them outlined (the hub itself). Needs Python 3 and Pillow.
Each size is drawn 8x larger and scaled down for smooth edges; Pillow stores every size as PNG, which keeps it small.
"""
import os
from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
SIZES = [16, 20, 24, 32, 40, 48, 64, 256]
SUPER = 8
PLATE, BORDER, WHITE = (36, 45, 60, 255), (143, 157, 180, 255), (255, 255, 255, 255)


def draw(size):
    n = size * SUPER
    img = Image.new("RGBA", (n, n), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    m = round(n * 0.032)  # BatteryHub's tile (apps/batteryhub/res/make_icon.py)
    d.rounded_rectangle((m, m, n - m - 1, n - m - 1), radius=round(n * 0.21), fill=PLATE, outline=BORDER,
                        width=max(1, round(n * 0.045)))
    u = n / 32.0
    for i, (x, y) in enumerate(((6.4, 6.4), (17.0, 6.4), (6.4, 17.0), (17.0, 17.0))):
        box = [x * u, y * u, (x + 8.6) * u, (y + 8.6) * u]
        if i == 3:
            d.rounded_rectangle(box, radius=2.6 * u, outline=WHITE, width=round(2.2 * u))
        else:
            d.rounded_rectangle(box, radius=2.6 * u, fill=WHITE)
    return img.resize((size, size), Image.LANCZOS)


def main():
    frames = [draw(s) for s in SIZES]
    frames[-1].save(os.path.join(HERE, "app.ico"), format="ICO", sizes=[(s, s) for s in SIZES], append_images=frames[:-1])
    print("wrote app.ico")


if __name__ == "__main__":
    main()
