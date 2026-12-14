"""Eigenes Symbol (512x512 PNG) fuer den PS5-Launcher: ein einfacher
Pixel-Roboter, ohne Grafik aus dem Spiel.

    py -I tools/make_icon.py ausgabe.png
"""
import struct
import sys
import zlib
from pathlib import Path

# 16x16-Raster, je Zeichen eine Farbe ('.' = Hintergrund)
BILD = [
    "................",
    ".......aa.......",
    ".......aa.......",
    "........b.......",
    "...bbbbbbbbbb...",
    "...bwwbbbbwwb...",
    "...bwkbbbbwkb...",
    "...bbbbbbbbbb...",
    "...bbrrrrrrbb...",
    "...bbbbbbbbbb...",
    ".....gggggg.....",
    "..gggyyggyyggg..",
    "..g.gggggggg.g..",
    "..g.gggggggg.g..",
    "....gg....gg....",
    "...ggg....ggg...",
]
FARBEN = {
    ".": (24, 32, 96), "a": (255, 200, 40), "b": (150, 160, 180),
    "w": (255, 255, 255), "k": (20, 20, 20), "r": (220, 40, 40),
    "g": (90, 110, 140), "y": (255, 220, 60),
}


def write_png(path: Path, w, h, rgb: bytes):
    def chunk(tag, payload):
        c = tag + payload
        return struct.pack(">I", len(payload)) + c + struct.pack(">I", zlib.crc32(c) & 0xFFFFFFFF)
    raw = b"".join(b"\0" + rgb[y * w * 3:(y + 1) * w * 3] for y in range(h))
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
                     + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def make_icon(path: Path, size=512):
    zelle = size // 16
    out = bytearray()
    for y in range(size):
        zeile = BILD[y // zelle]
        for x in range(size):
            out += bytes(FARBEN[zeile[x // zelle]])
    write_png(Path(path), size, size, bytes(out))


if __name__ == "__main__":
    make_icon(Path(sys.argv[1]))
