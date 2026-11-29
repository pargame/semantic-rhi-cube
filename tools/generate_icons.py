#!/usr/bin/env python3
"""Generate app icons (PNG / ICO / ICNS) for Semantic RHI Cube.

Usage: python3 tools/generate_icons.py [output_dir]   (default: assets/)
Requires Pillow.
"""
import math
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFilter

SIZE = 1024
SS = 4  # supersampling factor


def lerp(a, b, t):
    return tuple(int(a[i] + (b[i] - a[i]) * t) for i in range(len(a)))


def rounded_background(size):
    bg = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    grad = Image.new("RGBA", (size, size))
    top, bottom = (28, 32, 58, 255), (8, 10, 22, 255)
    gd = ImageDraw.Draw(grad)
    for y in range(size):
        gd.line([(0, y), (size, y)], fill=lerp(top, bottom, y / (size - 1)))

    # Soft radial glow behind the cube
    glow = Image.new("L", (size, size), 0)
    ImageDraw.Draw(glow).ellipse(
        [size * 0.18, size * 0.16, size * 0.82, size * 0.80], fill=150
    )
    glow = glow.filter(ImageFilter.GaussianBlur(size * 0.09))
    glow_color = Image.new("RGBA", (size, size), (90, 120, 255, 255))
    grad = Image.composite(glow_color, grad, glow.point(lambda v: int(v * 0.55)))

    mask = Image.new("L", (size, size), 0)
    margin = int(size * 0.06)
    ImageDraw.Draw(mask).rounded_rectangle(
        [margin, margin, size - margin, size - margin], radius=int(size * 0.19), fill=255
    )
    bg.paste(grad, (0, 0), mask)
    return bg


def project(p, yaw, pitch, scale, cx, cy):
    x, y, z = p
    cy_, sy = math.cos(yaw), math.sin(yaw)
    x, z = x * cy_ + z * sy, -x * sy + z * cy_
    cp, sp = math.cos(pitch), math.sin(pitch)
    y, z = y * cp - z * sp, y * sp + z * cp
    return (cx + x * scale, cy - y * scale), z


def draw_cube(img):
    size = img.size[0]
    d = ImageDraw.Draw(img)
    yaw, pitch = math.radians(-38), math.radians(26)
    scale, cx, cy = size * 0.215, size * 0.5, size * 0.50

    verts = [(x, y, z) for x in (-1, 1) for y in (-1, 1) for z in (-1, 1)]
    proj = [project(v, yaw, pitch, scale, cx, cy)[0] for v in verts]

    def vid(x, y, z):
        return verts.index((x, y, z))

    # Visible faces (viewer at +z after rotation): semantic RGB axes like a debug cube
    faces = [
        ((0, 0, 1), [vid(-1, -1, 1), vid(1, -1, 1), vid(1, 1, 1), vid(-1, 1, 1)], (255, 92, 122)),
        ((1, 0, 0), [vid(1, -1, 1), vid(1, -1, -1), vid(1, 1, -1), vid(1, 1, 1)], (72, 206, 156)),
        ((0, 1, 0), [vid(-1, 1, 1), vid(1, 1, 1), vid(1, 1, -1), vid(-1, 1, -1)], (96, 146, 255)),
    ]

    edge_layer = Image.new("RGBA", img.size, (0, 0, 0, 0))
    ed = ImageDraw.Draw(edge_layer)
    for normal, idx, color in faces:
        if project(normal, yaw, pitch, 1, 0, 0)[1] <= 0:
            continue
        pts = [proj[i] for i in idx]
        d.polygon(pts, fill=color + (255,))
        center = (sum(p[0] for p in pts) / 4, sum(p[1] for p in pts) / 4)
        inner = [(center[0] + (p[0] - center[0]) * 0.58, center[1] + (p[1] - center[1]) * 0.58) for p in pts]
        d.polygon(inner, fill=lerp(color, (255, 255, 255), 0.22) + (255,))
        ed.line(pts + [pts[0]], fill=(238, 244, 255, 255), width=int(size * 0.012), joint="curve")
    blurred = edge_layer.filter(ImageFilter.GaussianBlur(size * 0.008))
    img.alpha_composite(blurred)
    img.alpha_composite(edge_layer)

    # Orbit ring hinting at rotation
    ring = Image.new("RGBA", img.size, (0, 0, 0, 0))
    rd = ImageDraw.Draw(ring)
    rw = int(size * 0.014)
    box = [size * 0.14, size * 0.66, size * 0.86, size * 0.86]
    rd.arc(box, start=10, end=170, fill=(140, 170, 255, 230), width=rw)
    # arrow head at arc end (angle 10 deg, right side)
    ax = cx + (box[2] - box[0]) / 2 * math.cos(math.radians(10))
    ay = (box[1] + box[3]) / 2 + (box[3] - box[1]) / 2 * math.sin(math.radians(10))
    a = size * 0.035
    rd.polygon([(ax + a * 0.2, ay - a * 1.1), (ax + a * 0.9, ay + a * 0.4), (ax - a * 0.8, ay + a * 0.2)],
               fill=(140, 170, 255, 230))
    img.alpha_composite(ring)


def main():
    out = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parent.parent / "assets"
    out.mkdir(parents=True, exist_ok=True)

    big = SIZE * SS
    canvas = rounded_background(big)
    draw_cube(canvas)
    icon = canvas.resize((SIZE, SIZE), Image.LANCZOS)

    icon.save(out / "icon.png")
    icon.resize((256, 256), Image.LANCZOS).save(out / "icon-256.png")
    icon.save(out / "icon.ico", sizes=[(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)])
    icon.save(out / "icon.icns")
    print(f"Icons written to {out}")


if __name__ == "__main__":
    main()
