"""Encode the three Metro WAD16 startup textures as native PSP T8 pages."""

from argparse import ArgumentParser
from io import BytesIO
from pathlib import Path
from struct import Struct, unpack_from

from PIL import Image


HEADER = Struct("<4sII")
ENTRY = Struct("<IIIII")
PAGE_COUNT = 3
BLOCK_WIDTH = 16
BLOCK_HEIGHT = 8


def texture_spans(wad: bytes) -> list[tuple[int, int]]:
    if wad[:4] != b"FORM" or unpack_from("<I", wad, 4)[0] != len(wad) - 8:
        raise ValueError("Expected a complete GameMaker FORM")
    chunk = 8
    wad16 = False
    while chunk + 8 <= len(wad):
        name, length = unpack_from("<4sI", wad, chunk)
        start = chunk + 8
        end = start + length
        if end > len(wad):
            raise ValueError("Truncated GameMaker chunk")
        if name == b"GEN8":
            wad16 = length >= 2 and wad[start + 1] == 16
        if name == b"TXTR":
            count = unpack_from("<I", wad, start)[0]
            if not wad16 or count <= PAGE_COUNT or start + 4 + count * 4 > end:
                raise ValueError("Expected Metro WAD16 texture table")
            pointers = unpack_from(f"<{PAGE_COUNT + 1}I", wad, start + 4)
            if any(p < start + 4 + count * 4 or p + 8 > end for p in pointers):
                raise ValueError("Invalid texture table pointers")
            offsets = [unpack_from("<I", wad, p + 4)[0] for p in pointers]
            spans = list(zip(offsets, offsets[1:]))
            if any(lo < max(pointers) + 8 or not lo < hi <= end for lo, hi in spans):
                raise ValueError("Invalid startup texture offsets")
            return spans
        chunk = end
    raise ValueError("Missing TXTR chunk")


def encode_page(png: bytes) -> tuple[int, int, bytes, int]:
    with Image.open(BytesIO(png), formats=["PNG"]) as source:
        w, h = source.size
        if not (16 <= w <= 512 and 8 <= h <= 512 and w & (w - 1) == 0 and h & (h - 1) == 0):
            raise ValueError(f"Invalid swizzled T8 dimensions {w}x{h}")
        rgba = source.convert("RGBA").tobytes()
    palette: dict[bytes, int] = {}
    indices = bytearray(w * h)
    for i in range(w * h):
        pixel = rgba[i * 4:i * 4 + 4]
        index = palette.setdefault(pixel, len(palette))
        if index >= 256:
            raise ValueError("Startup texture exceeds a lossless 256-entry palette")
        indices[i] = index
    clut = b"".join(palette).ljust(1024, b"\0")
    swizzled = bytearray()
    for by in range(0, h, BLOCK_HEIGHT):
        for bx in range(0, w, BLOCK_WIDTH):
            for y in range(by, by + BLOCK_HEIGHT):
                start = y * w + bx
                swizzled.extend(indices[start:start + BLOCK_WIDTH])

    # Decode by address so the check does not reuse the encoder's loop order.
    for y in range(h):
        for x in range(w):
            address = ((y // 8) * (w // 16) + x // 16) * 128 + (y % 8) * 16 + x % 16
            entry = swizzled[address] * 4
            pixel = rgba[(y * w + x) * 4:(y * w + x + 1) * 4]
            recovered = clut[entry:entry + 4]
            if recovered != pixel:
                raise ValueError(f"T8 round trip changed pixel {x},{y}")
    return w, h, clut + swizzled, len(palette)


def pack(wad_path: Path, output: Path) -> None:
    wad = wad_path.read_bytes()
    metadata = bytearray()
    payload = bytearray()
    start = HEADER.size + PAGE_COUNT * ENTRY.size
    for page, (lo, hi) in enumerate(texture_spans(wad)):
        w, h, encoded, colors = encode_page(wad[lo:hi])
        metadata.extend(ENTRY.pack(w, h, lo, hi - lo, start + len(payload)))
        payload.extend(encoded)
        print(f"page={page} {w}x{h} colors={colors} rgba_bytes={w*h*4} t8_bytes={len(encoded)}")
    output.write_bytes(HEADER.pack(b"MT81", PAGE_COUNT, len(wad)) + metadata + payload)


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("wad", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    pack(args.wad, args.output)
