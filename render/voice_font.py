#!/usr/bin/env python3
"""Генерирует растровый шрифт для воркера: worker/src/font.js.

Воркер рисует экран с распознанной фразой сам (без Pillow), поэтому ему нужен готовый
набор глифов: латиница, кириллица (включая кыргызские Ө Ү Ң), цифры и знаки.
Запуск: python render/voice_font.py worker/src/font.js
"""
import base64
import json
import os
import sys

from PIL import Image, ImageDraw

sys.path.insert(0, os.path.dirname(__file__))
from render import font  # noqa: E402

CHARS = (
    "".join(chr(c) for c in range(32, 127))
    + "АБВГДЕЁЖЗИЙКЛМНОПРСТУФХЦЧШЩЪЫЬЭЮЯабвгдеёжзийклмнопрстуфхцчшщъыьэюя"
    + "ӨөҮүҢң«»—–…№°·•’“”€₽"
)

# имя: (начертание, кегль)
FACES = {"title": ("x", 34), "body": ("m", 30), "small": ("m", 20)}


def build_face(weight, size):
    f = font(weight, size)
    ascent, descent = f.getmetrics()
    h = ascent + descent
    glyphs = {}
    data = bytearray()
    for ch in CHARS:
        w = max(1, round(f.getlength(ch)))
        img = Image.new("L", (w, h), 255)
        ImageDraw.Draw(img).text((0, 0), ch, font=f, fill=0)
        bits = img.point(lambda p: 0 if p < 128 else 255).convert("1")
        raw = bytes(255 - b for b in bits.tobytes())  # 1 = чёрный, как на экране
        glyphs[ch] = [w, len(data)]
        data += raw
    return {"h": h, "glyphs": glyphs, "data": base64.b64encode(bytes(data)).decode()}


if __name__ == "__main__":
    out = sys.argv[1] if len(sys.argv) > 1 else "font.js"
    faces = {name: build_face(*spec) for name, spec in FACES.items()}
    with open(out, "w", encoding="utf-8") as fh:
        fh.write("// Сгенерировано render/voice_font.py — не редактировать вручную\n")
        fh.write("export const FONTS = " + json.dumps(faces, ensure_ascii=False) + ";\n")
    print("wrote", out, os.path.getsize(out), "bytes")
