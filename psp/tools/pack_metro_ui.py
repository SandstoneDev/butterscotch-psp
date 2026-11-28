"""Bake the original Metro HUD glyphs into a single PSP T8 texture."""

from argparse import ArgumentParser
from pathlib import Path
from struct import pack
from xml.etree import ElementTree

from PIL import Image


def pack_ui(fonts: Path, output: Path) -> None:
    atlas = Image.new("L", (256, 256))
    metrics = bytearray()
    for name, top in (("fntScore", 0), ("fntDate", 128)):
        alpha = Image.open(fonts / f"{name}.png").convert("RGBA").getchannel("A")
        if alpha.width > 256 or alpha.height > 128:
            raise ValueError(f"{name} exceeds its atlas allocation")
        atlas.paste(alpha, (0, top))
        root = ElementTree.parse(fonts / f"{name}.font.gmx")
        glyphs = {int(g.attrib["character"]): g.attrib for g in root.findall("./glyphs/glyph")}
        for char in range(32, 127):
            g = glyphs[char]
            x, y, w, h, shift, offset = (int(g[key]) for key in ("x", "y", "w", "h", "shift", "offset"))
            if x < 0 or y < 0 or x + w > alpha.width or y + h > alpha.height:
                raise ValueError(f"{name} glyph {char} exceeds its page")
            metrics += pack("<BBBBBb", x, top + y, w, h, shift, offset)
    output.write_bytes(b"MUI1" + metrics + atlas.tobytes())


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("fonts", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    pack_ui(args.fonts, args.output)
