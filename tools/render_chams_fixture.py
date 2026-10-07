"""Preview production C++ polygons; this is a synthetic fixture, not an Android screenshot."""
import struct
import sys
from PIL import Image, ImageDraw

data = open(sys.argv[1], "rb").read()
magic, count = struct.unpack_from("<II", data)
assert magic == 0x33505345
width, height = 1920, 960
image = Image.new("RGBA", (width, height), (30, 35, 42, 255))
draw = ImageDraw.Draw(image)
for x in range(0, width, 40):
    draw.line((x, 0, x, height), fill=(39, 44, 51))
for y in range(0, height, 40):
    draw.line((0, y, width, y), fill=(39, 44, 51))
all_points = []
for player in range(count):
    offset = 24 + player * 3048 + 20 + 64 * 16
    parts, = struct.unpack_from("<I", data, offset)
    mask = Image.new("L", image.size)
    fill = ImageDraw.Draw(mask)
    edges = []
    for part in range(parts):
        at = offset + 4 + part * 100
        vertices, = struct.unpack_from("<I", data, at)
        points = [(x * width, y * height) for x, y in
                  struct.iter_unpack("<ff", data[at + 4:at + 4 + vertices * 8])]
        all_points.extend(points)
        fill.polygon(points, fill=64)
        edges.append(points + points[:1])
        edges.extend([points[0], points[j]] for j in range(2, vertices - 1))
    layer = Image.new("RGBA", image.size, (235, 245, 250))
    layer.putalpha(mask)
    image = Image.alpha_composite(image, layer)
    lines = Image.new("RGBA", image.size)
    pen = ImageDraw.Draw(lines)
    for edge in edges:
        pen.line(edge, fill=(235, 245, 250, 210), width=1)
    image = Image.alpha_composite(image, lines)
xs, ys = zip(*all_points)
image = image.crop((int(min(xs)) - 25, int(min(ys)) - 25,
                    int(max(xs)) + 25, int(max(ys)) + 25))
image = image.resize((image.width * 2, image.height * 2), Image.Resampling.LANCZOS)
image.convert("RGB").save(sys.argv[2])
