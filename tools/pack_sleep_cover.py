#!/usr/bin/env python3
"""Pack a 684x1040 8-bit binary PGM rendering of default_sleep_cover.svg into the firmware asset."""
import sys
import zlib
from pathlib import Path

ASSET = Path(__file__).resolve().parents[1] / "firmware/components/reader_app/assets/default_sleep_cover.zlib"
WIDTH, HEIGHT = 684, 1040


def main():
    if len(sys.argv) != 2:
        raise SystemExit("usage: pack_sleep_cover.py RENDERED.pgm")
    magic, width, height, maximum, pixels = Path(sys.argv[1]).read_bytes().split(maxsplit=4)
    if (magic, int(width), int(height), int(maximum), len(pixels)) != (b"P5", WIDTH, HEIGHT, 255, WIDTH * HEIGHT):
        raise SystemExit(f"expected a {WIDTH}x{HEIGHT} 8-bit binary PGM")
    levels = [(value + 8) // 17 for value in pixels]
    packed = bytes(left | right << 4 for left, right in zip(levels[::2], levels[1::2]))
    ASSET.write_bytes(zlib.compress(packed, 9))


if __name__ == "__main__":
    main()
