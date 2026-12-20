"""Draw the chamber polygons and every Dying Nightmare's first position from AgentSnapshot captures onto a map of the Underworld.

    python draw_chamber.py <map.png> <captures folder> <output.png>

The map needs a <map.png>.json beside it with units_per_pixel, x0 and y1 (game_x = x0 + px * units_per_pixel, game_y = y1 - py * units_per_pixel).
"""
import json
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

sys.path.insert(0, str(Path(__file__).parent))
from read_snapshots import CHAMBER, NIGHTMARES, NPC_KIND, in_chamber, read

POLYGONS = [
    ("your polygon", [(-2249, 4303), (-3970, 5941), (-1774, 12200), (2699, 12446), (2092, 5843)], (240, 228, 66), 3),
    ("with the north corridor", CHAMBER, (0, 220, 130), 5),
]
VIEW = (-7000, 2800, 6200, 14000)
ZOOM = 2.5
INSIDE = (255, 255, 255)
OUTSIDE = (255, 110, 60)
SPAWN = (724, 6875)


def main():
    map_path, captures, output = Path(sys.argv[1]), Path(sys.argv[2]), Path(sys.argv[3])
    meta = json.loads(Path(str(map_path) + ".json").read_text())
    scale, x0, y1 = meta["units_per_pixel"], meta["x0"], meta["y1"]
    left, bottom, right, top = VIEW
    box = [round((left - x0) / scale), round((y1 - top) / scale), round((right - x0) / scale), round((y1 - bottom) / scale)]
    image = Image.open(map_path).convert("RGB").crop(box)
    image = image.resize((round(image.width * ZOOM), round(image.height * ZOOM)), Image.LANCZOS)
    draw = ImageDraw.Draw(image)
    try:
        font = ImageFont.truetype("arialbd.ttf", 20)
        small = ImageFont.truetype("arial.ttf", 16)
    except OSError:
        font = small = ImageFont.load_default()

    def pixel(x, y):
        return (x - left) / scale * ZOOM, (top - y) / scale * ZOOM

    def text(position, content, color, used_font=small):
        draw.text(position, content, fill=color, font=used_font, stroke_width=3, stroke_fill=(0, 0, 0))

    for grid_x in range(-6000, right, 2000):
        x, _ = pixel(grid_x, 0)
        draw.line([(x, 0), (x, image.height)], fill=(70, 70, 70), width=1)
        text((x + 4, image.height - 24), str(grid_x), (200, 200, 200))
    for grid_y in range(4000, top, 2000):
        _, y = pixel(0, grid_y)
        draw.line([(0, y), (image.width, y)], fill=(70, 70, 70), width=1)
        text((4, y + 2), str(grid_y), (200, 200, 200))

    legend_x = image.width - 300
    for index, (name, points, color, width) in enumerate(POLYGONS):
        corners = [pixel(*point) for point in points]
        draw.line(corners + corners[:1], fill=color, width=width, joint="curve")
        draw.line([(legend_x, 24 + 28 * index), (legend_x + 34, 24 + 28 * index)], fill=color, width=width)
        text((legend_x + 44, 12 + 28 * index), name, color, font)
    for point in CHAMBER:
        x, y = pixel(*point)
        draw.ellipse([x - 5, y - 5, x + 5, y + 5], fill=POLYGONS[-1][2])
        text((x + 8, y - 22), f"({point[0]}, {point[1]})", POLYGONS[-1][2])

    x, y = pixel(*SPAWN)
    draw.rectangle([x - 7, y - 7, x + 7, y + 7], fill=(190, 140, 255), outline=(0, 0, 0))
    text((x + 11, y - 9), "spawn", (190, 140, 255))

    for run, path in enumerate(sorted(captures.glob("*.jsonl")), 1):
        first_add = {}
        for record in read(path):
            if record["type"] == "add":
                first_add.setdefault(record["id"], record)
        for agent_id, add in sorted(first_add.items()):
            if add["agent_type"] ^ NPC_KIND not in NIGHTMARES:
                continue
            x, y = pixel(add["x"], add["y"])
            color = INSIDE if in_chamber(add["x"], add["y"]) else OUTSIDE
            draw.ellipse([x - 8, y - 8, x + 8, y + 8], fill=color, outline=(0, 0, 0), width=2)
            text((x + 11, y - 9), f"run {run}", color)
    for index, (name, color) in enumerate([("nightmare, counted", INSIDE), ("nightmare, not counted", OUTSIDE)], len(POLYGONS)):
        draw.ellipse([legend_x + 9, 16 + 28 * index, legend_x + 25, 32 + 28 * index], fill=color, outline=(0, 0, 0), width=2)
        text((legend_x + 44, 12 + 28 * index), name, color, font)
    image.save(output)
    print(output, image.size)


if __name__ == "__main__":
    main()
